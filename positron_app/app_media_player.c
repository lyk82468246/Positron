/*
 * app_media_player.c - Built-in native media player for positron.exe.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 *
 * Architecture & Zero-Flicker Contract:
 *   - Standalone mode (--play) runs in an independent lightweight process
 *     with its own single-instance mutex (PositronMediaPlayerStandaloneMutex),
 *     completely decoupled from PositronBrowserWindow so browser + player
 *     coexist in separate WM6 32 MB virtual address slots.
 *   - Fullscreen-by-default on WM6 via dynamic SHFullScreen (app_shell_compat),
 *     overlaying the aygshell softkey bar + slim top/bottom bars without ever
 *     shrinking or resizing the video geometry.
 *   - Auto-hides overlay controls and softkey bar after 3 seconds of idle video
 *     playback; tap anywhere or press a hardware key/softkey to restore overlay.
 *   - When overlay is hidden: fills outer letterbox strips only when dirty and
 *     presents the RGB565 frame via cached RAM stretch + single 1:1 BitBlt.
 *   - When overlay is visible: composites video frame + slim top/bottom bars
 *     into one offscreen compatible bitmap (buf_compose) and presents with a
 *     single atomic BitBlt (zero overlay flash, zero scan artifacts).
 */
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "app_media_player.h"
#include "app_media_loader.h"
#include "app_media_source.h"
#include "app_shell_compat.h"
#include "app_i18n.h"
#include "app_url_router.h"
#include "app_settings_store.h"
#include "resource.h"
#include "../positron_http/positron_http.h"

#define APP_MEDIA_CHILD_CLASS      L"PositronMediaPlayerView"
#define APP_MEDIA_STANDALONE_CLASS L"PositronMediaPlayerStandaloneWindow"
#define APP_MEDIA_STANDALONE_MUTEX L"PositronMediaPlayerStandaloneMutex"

#define APP_MEDIA_WM_FRAME         (WM_APP + 60)
#define APP_MEDIA_WM_STATE         (WM_APP + 61)
#define APP_MEDIA_COPYDATA_OPEN    0x504D5031UL /* 'PMP1' */
#define APP_BROWSER_COPYDATA_VISIT 0x504F5333UL /* 'POS3' */

#define APP_MEDIA_TIMER_UI         41
#define APP_MEDIA_TIMER_AUTOHIDE   42
#define APP_MEDIA_AUTOHIDE_MS      3000U

#ifndef DT_END_ELLIPSIS
#define DT_END_ELLIPSIS 0x00008000
#endif
#ifndef VK_TSOFT1
#define VK_TSOFT1 0x70
#endif
#ifndef VK_TSOFT2
#define VK_TSOFT2 0x71
#endif
#ifndef VK_TBACK
#define VK_TBACK VK_ESCAPE
#endif
#ifndef WM_HIBERNATE
#define WM_HIBERNATE 0x03FF
#endif

enum {
    APP_MEDIA_STATE_LOADING = 0,
    APP_MEDIA_STATE_PLAYING = 1,
    APP_MEDIA_STATE_PAUSED  = 2,
    APP_MEDIA_STATE_ENDED   = 3,
    APP_MEDIA_STATE_ERROR   = 4
};

enum {
    APP_MEDIA_BTN_NONE       = 0,
    APP_MEDIA_BTN_CLOSE      = 1,
    APP_MEDIA_BTN_FULLSCREEN = 2,
    APP_MEDIA_BTN_PLAY       = 3,
    APP_MEDIA_BTN_MUTE       = 4
};

typedef struct AppRgb565Dib {
    HBITMAP bitmap;
    unsigned short *pixels;
    int width;
    int height;
    int stride_pixels;
} AppRgb565Dib;

typedef struct AppOffscreenBuf {
    HBITMAP bitmap;
    int width;
    int height;
} AppOffscreenBuf;

struct AppMediaPlayer {
    HINSTANCE instance;
    HWND parent;
    HWND hwnd;
    HWND menu_bar;
    int menu_bar_is_ce5;
    int menu_bar_h;
    int is_standalone;
    int is_fullscreen;
    int is_zh;
    const AppMediaApi *api;
    AppMediaCloseCallback on_close;
    void *on_close_user_data;

    char source_utf8[PHTTP_URL_MAX];
    WCHAR title_w[256];
    WCHAR cache_dir[MAX_PATH];
    int is_local;

    CRITICAL_SECTION lock;
    HANDLE wake_event;
    HANDLE worker;
    AppMediaSource *source;

    /* Shared state (guarded by lock) */
    int state;
    int stop_requested;
    int window_active;
    int paused;
    int muted;
    int volume; /* 0..PMEDIA_VOLUME_MAX */
    int cmd_pause_toggle;
    int cmd_mute_toggle;
    int cmd_volume_set;
    int cmd_volume_value;
    int cmd_seek_pending;
    pm_position cmd_seek_us;

    pm_stream_info info;
    int has_info;
    pm_position current_pos_us;
    char error_text[256];

    /* Triple-buffered RGB565 DIBSections so UI GDI painting never blocks worker */
    AppRgb565Dib dib[3];
    int front_slot;
    int paint_slot;
    int has_video_frame;
    int frame_posted;

    /* UI-thread DPI, fonts, cached DCs & offscreen backbuffers */
    int dpi;
    HFONT font_title;
    HFONT font_ui;
    HFONT font_small;
    HDC video_mem_dc;
    HDC ui_mem_dc;
    AppRgb565Dib scaled_dib;
    AppOffscreenBuf buf_compose;

    /* Layout rects (UI thread only) */
    RECT rc_client;
    RECT rc_video;
    RECT rc_video_dst;
    int last_video_w;
    int last_video_h;
    int video_bg_dirty;

    RECT rc_ov_top;
    RECT rc_ov_bot;
    RECT rc_btn_close;
    RECT rc_btn_fs;
    RECT rc_btn_play;
    RECT rc_btn_mute;
    RECT rc_time_cur;
    RECT rc_time_dur;
    RECT rc_seek_hit;
    RECT rc_seek_track;

    /* Overlay & interaction state */
    int overlay_visible;
    int in_menu_loop;
    int dragging_seek;
    pm_position drag_preview_us;
    int pressed_btn;
    unsigned int ui_anim_tick;
    int last_softkey_playing;
    int last_softkey_muted;
    int last_softkey_fs;
#ifndef _WIN32_WCE
    RECT saved_win_rect;
    DWORD saved_win_style;
    HMENU saved_win_menu;
#endif
};

static int g_child_class_registered = 0;
static int g_standalone_class_registered = 0;

static int app_dpi_scale(int dpi, int dp)
{
    int v;
    v = (dp * dpi + 48) / 96;
    return (v < 1 && dp > 0) ? 1 : v;
}

static int app_source_is_local(const char *s)
{
    if (s == NULL || s[0] == '\0') {
        return 0;
    }
    if (_strnicmp(s, "http://", 7) == 0 || _strnicmp(s, "https://", 8) == 0) {
        return 0;
    }
    return 1;
}

static void app_offscreen_free(AppOffscreenBuf *b)
{
    if (b->bitmap != NULL) {
        DeleteObject(b->bitmap);
        b->bitmap = NULL;
    }
    b->width = 0;
    b->height = 0;
}

static int app_offscreen_ensure(AppOffscreenBuf *b, HDC ref_dc, int w, int h)
{
    HBITMAP bmp;

    if (w <= 0 || h <= 0) {
        return 0;
    }
    if (b->bitmap != NULL && b->width == w && b->height == h) {
        return 1;
    }
    app_offscreen_free(b);
    bmp = CreateCompatibleBitmap(ref_dc, w, h);
    if (bmp == NULL) {
        return 0;
    }
    b->bitmap = bmp;
    b->width = w;
    b->height = h;
    return 1;
}

static HFONT app_create_ui_font(int pixel_h, int bold)
{
    LOGFONTW lf;

    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -pixel_h;
    lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf.lfQuality = DEFAULT_QUALITY;
    lf.lfPitchAndFamily = DEFAULT_PITCH | FF_SWISS;
    return CreateFontIndirectW(&lf);
}

static void app_dib_free(AppRgb565Dib *d);

static void app_media_free_gdi(AppMediaPlayer *p)
{
    app_dib_free(&p->scaled_dib);
    app_offscreen_free(&p->buf_compose);
    if (p->video_mem_dc != NULL) {
        DeleteDC(p->video_mem_dc);
        p->video_mem_dc = NULL;
    }
    if (p->ui_mem_dc != NULL) {
        DeleteDC(p->ui_mem_dc);
        p->ui_mem_dc = NULL;
    }
    if (p->font_title != NULL) {
        DeleteObject(p->font_title);
        p->font_title = NULL;
    }
    if (p->font_ui != NULL) {
        DeleteObject(p->font_ui);
        p->font_ui = NULL;
    }
    if (p->font_small != NULL) {
        DeleteObject(p->font_small);
        p->font_small = NULL;
    }
}

static void app_media_ensure_fonts(AppMediaPlayer *p, HDC dc)
{
    int dpi;

    dpi = GetDeviceCaps(dc, LOGPIXELSY);
    if (dpi < 96) { dpi = 96; }
    if (dpi > 288) { dpi = 288; }
    if (p->dpi == dpi && p->font_title != NULL &&
            p->font_ui != NULL && p->font_small != NULL) {
        return;
    }
    p->dpi = dpi;
    if (p->font_title != NULL) { DeleteObject(p->font_title); }
    if (p->font_ui != NULL) { DeleteObject(p->font_ui); }
    if (p->font_small != NULL) { DeleteObject(p->font_small); }
    p->font_title = app_create_ui_font(app_dpi_scale(dpi, 12), 1);
    p->font_ui    = app_create_ui_font(app_dpi_scale(dpi, 10), 0);
    p->font_small = app_create_ui_font(app_dpi_scale(dpi, 9), 1);
}

static void app_dib_free(AppRgb565Dib *d)
{
    if (d->bitmap != NULL) {
        DeleteObject(d->bitmap);
        d->bitmap = NULL;
    }
    d->pixels = NULL;
    d->width = 0;
    d->height = 0;
    d->stride_pixels = 0;
}

static int app_dib_ensure(AppRgb565Dib *d, int width, int height)
{
    struct {
        BITMAPINFOHEADER hdr;
        DWORD masks[3];
    } bmi;
    void *bits;
    HBITMAP bmp;
    int stride;

    if (width <= 0 || height <= 0 || width > 1024 || height > 1024) {
        return 0;
    }
    stride = (width + 1) & ~1; /* 4-byte row alignment for 16-bit GDI DIBs */
    if (d->bitmap != NULL && d->width == width && d->height == height &&
            d->stride_pixels == stride) {
        return 1;
    }
    app_dib_free(d);
    memset(&bmi, 0, sizeof(bmi));
    bmi.hdr.biSize = sizeof(BITMAPINFOHEADER);
    bmi.hdr.biWidth = stride;
    bmi.hdr.biHeight = -height; /* top-down */
    bmi.hdr.biPlanes = 1;
    bmi.hdr.biBitCount = 16;
    bmi.hdr.biCompression = BI_BITFIELDS;
    bmi.masks[0] = 0x0000F800UL;
    bmi.masks[1] = 0x000007E0UL;
    bmi.masks[2] = 0x0000001FUL;
    bits = NULL;
    bmp = CreateDIBSection(NULL, (const BITMAPINFO *)&bmi, DIB_RGB_COLORS,
            &bits, NULL, 0);
    if (bmp == NULL || bits == NULL) {
        if (bmp != NULL) { DeleteObject(bmp); }
        return 0;
    }
    d->bitmap = bmp;
    d->pixels = (unsigned short *)bits;
    d->width = width;
    d->height = height;
    d->stride_pixels = stride;
    return 1;
}

/* Direct RGB565 DIB-to-DIB scaler (replaces slow WinCE GDI StretchBlt).
 * Dedicated 2x fast path (e.g. 320x240 -> 640x480) writes 32-bit pixel pairs
 * and doubles rows via memcpy (~1.5 ms vs 50+ ms in GDI StretchBlt on ARM11). */
static void app_scale_rgb565_dib(const AppRgb565Dib *src, AppRgb565Dib *dst)
{
    int sw;
    int sh;
    int dw;
    int dh;
    int y;

    sw = src->width;
    sh = src->height;
    dw = dst->width;
    dh = dst->height;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 ||
            src->pixels == NULL || dst->pixels == NULL) {
        return;
    }

    if (dw == sw * 2 && dh == sh * 2) {
        size_t row_bytes = (size_t)dw * sizeof(unsigned short);
        for (y = 0; y < sh; ++y) {
            const unsigned short *sp = src->pixels + y * src->stride_pixels;
            unsigned short *dp0 = dst->pixels + (y * 2) * dst->stride_pixels;
            unsigned short *dp1 = dp0 + dst->stride_pixels;
            unsigned int *dp32 = (unsigned int *)dp0;
            int x;
            for (x = 0; x + 4 <= sw; x += 4) {
                unsigned int p0 = sp[x];
                unsigned int p1 = sp[x + 1];
                unsigned int p2 = sp[x + 2];
                unsigned int p3 = sp[x + 3];
                dp32[x]     = p0 | (p0 << 16);
                dp32[x + 1] = p1 | (p1 << 16);
                dp32[x + 2] = p2 | (p2 << 16);
                dp32[x + 3] = p3 | (p3 << 16);
            }
            for (; x < sw; ++x) {
                unsigned int p0 = sp[x];
                dp32[x] = p0 | (p0 << 16);
            }
            memcpy(dp1, dp0, row_bytes);
        }
        return;
    }

    {
        unsigned int step_x = ((unsigned int)sw << 16) / (unsigned int)dw;
        unsigned int step_y = ((unsigned int)sh << 16) / (unsigned int)dh;
        unsigned int acc_y = 0;
        int prev_sy = -1;
        unsigned short *prev_row = NULL;
        size_t row_bytes = (size_t)dw * sizeof(unsigned short);

        for (y = 0; y < dh; ++y) {
            int sy = (int)(acc_y >> 16);
            unsigned short *dp = dst->pixels + y * dst->stride_pixels;
            acc_y += step_y;
            if (sy >= sh) { sy = sh - 1; }
            if (sy == prev_sy && prev_row != NULL) {
                memcpy(dp, prev_row, row_bytes);
            } else {
                const unsigned short *sp = src->pixels + sy * src->stride_pixels;
                unsigned int acc_x = 0;
                int x;
                for (x = 0; x + 4 <= dw; x += 4) {
                    dp[x]     = sp[acc_x >> 16]; acc_x += step_x;
                    dp[x + 1] = sp[acc_x >> 16]; acc_x += step_x;
                    dp[x + 2] = sp[acc_x >> 16]; acc_x += step_x;
                    dp[x + 3] = sp[acc_x >> 16]; acc_x += step_x;
                }
                for (; x < dw; ++x) {
                    dp[x] = sp[acc_x >> 16];
                    acc_x += step_x;
                }
                prev_sy = sy;
                prev_row = dp;
            }
        }
    }
}

static void app_player_record_local_visit(const char *url_or_path)
{
    char file_url[PHTTP_URL_MAX];
    char title_utf8[256];
    char payload[PHTTP_URL_MAX + 260];
    const char *slash;
    const char *end;
    size_t tlen;
    HWND browser;
    FILETIME utc;
    SYSTEMTIME st;
    ULARGE_INTEGER stamp;
    int forwarded;

    if (url_or_path == NULL || !app_source_is_local(url_or_path)) {
        return;
    }
    if (AppUrlRouter_NormalizeFileUrl(url_or_path, file_url,
            (int)sizeof(file_url)) != 0) {
        return;
    }
    end = file_url;
    while (*end != '\0' && *end != '?' && *end != '#') {
        end++;
    }
    slash = end;
    while (slash > file_url && slash[-1] != '/' && slash[-1] != '\\') {
        slash--;
    }
    tlen = (size_t)(end - slash);
    if (tlen >= sizeof(title_utf8)) {
        tlen = sizeof(title_utf8) - 1;
    }
    memcpy(title_utf8, slash, tlen);
    title_utf8[tlen] = '\0';

    forwarded = 0;
    browser = FindWindowW(L"PositronBrowserWindow", NULL);
    if (browser != NULL) {
        COPYDATASTRUCT cds;
        DWORD_PTR sent;
        int n;

        n = _snprintf(payload, sizeof(payload) - 1, "%s\n%s",
                file_url, title_utf8);
        if (n > 0 && n < (int)sizeof(payload)) {
            payload[n] = '\0';
            cds.dwData = APP_BROWSER_COPYDATA_VISIT;
            cds.cbData = (DWORD)(n + 1);
            cds.lpData = payload;
            sent = 0;
            if (SendMessageTimeout(browser, WM_COPYDATA, 0, (LPARAM)&cds,
                    SMTO_NORMAL, 1000, &sent) != 0 && sent != 0) {
                forwarded = 1;
            }
        }
    }
    if (!forwarded) {
        GetSystemTime(&st);
        if (SystemTimeToFileTime(&st, &utc)) {
            stamp.LowPart = utc.dwLowDateTime;
            stamp.HighPart = utc.dwHighDateTime;
            (void)AppSettingsStore_RecordVisitDirect(file_url, title_utf8,
                    ((__int64)stamp.QuadPart / 10000000 - (__int64)11644473600));
        }
    }
}

static void app_extract_title_w(const char *utf8, WCHAR *out, int cap)
{
    const char *slash;
    const char *end;
    char tmp[256];
    size_t len;

    if (utf8 == NULL || out == NULL || cap <= 1) {
        return;
    }
    end = utf8;
    while (*end != '\0' && *end != '?' && *end != '#') {
        end++;
    }
    slash = end;
    while (slash > utf8 && slash[-1] != '/' && slash[-1] != '\\') {
        slash--;
    }
    len = (size_t)(end - slash);
    if (len == 0) {
        slash = utf8;
        len = strlen(utf8);
    }
    if (len >= sizeof(tmp)) {
        len = sizeof(tmp) - 1;
    }
    memcpy(tmp, slash, len);
    tmp[len] = '\0';
    if (MultiByteToWideChar(CP_UTF8, 0, tmp, -1, out, cap) == 0) {
        out[0] = L'\0';
    }
    out[cap - 1] = L'\0';
}

/* ------------------------------------------------------------------------- */
/* Media worker thread                                                       */
/* ------------------------------------------------------------------------- */

static int app_media_video_cb(void *context, const pm_video_frame *frame)
{
    AppMediaPlayer *p;
    int back;
    int i;
    int post;

    p = (AppMediaPlayer *)context;
    if (p == NULL || frame == NULL || p->stop_requested) {
        return PMEDIA_CALLBACK_STOP;
    }

    /* Pick a slot not currently published as front or pinned by UI paint. */
    EnterCriticalSection(&p->lock);
    back = 0;
    for (i = 0; i < 3; ++i) {
        if (i != p->front_slot && i != p->paint_slot) {
            back = i;
            break;
        }
    }
    LeaveCriticalSection(&p->lock);

    /* Convert YUV420 -> RGB565 completely outside p->lock (zero UI contention!). */
    if (!app_dib_ensure(&p->dib[back], frame->width, frame->height)) {
        return PMEDIA_OK;
    }
    if (p->api->pm_convert_video_rgb565(frame, p->dib[back].pixels,
            p->dib[back].stride_pixels) != PMEDIA_OK) {
        return PMEDIA_OK;
    }

    EnterCriticalSection(&p->lock);
    p->front_slot = back;
    p->has_video_frame = 1;
    if (frame->pts_us >= 0 && !p->cmd_seek_pending) {
        p->current_pos_us = frame->pts_us;
    }
    post = !p->frame_posted;
    if (post) {
        p->frame_posted = 1;
    }
    LeaveCriticalSection(&p->lock);

    if (post && p->hwnd != NULL) {
        PostMessageW(p->hwnd, APP_MEDIA_WM_FRAME, 0, 0);
    }
    return PMEDIA_OK;
}

static int app_media_audio_cb(void *context, const pm_audio_block *block)
{
    AppMediaPlayer *p;

    p = (AppMediaPlayer *)context;
    if (p == NULL || p->stop_requested) {
        return PMEDIA_CALLBACK_STOP;
    }
    if (block != NULL && block->pts_us >= 0) {
        EnterCriticalSection(&p->lock);
        if (!p->info.has_video && !p->cmd_seek_pending) {
            p->current_pos_us = block->pts_us;
        }
        LeaveCriticalSection(&p->lock);
    }
    return PMEDIA_OK;
}

static void app_media_notify_state(AppMediaPlayer *p)
{
    if (p != NULL && p->hwnd != NULL) {
        PostMessageW(p->hwnd, APP_MEDIA_WM_STATE, 0, 0);
    }
}

static DWORD WINAPI app_media_worker_proc(LPVOID param)
{
    AppMediaPlayer *p;
    AppMediaSource *src;
    pm_source_callbacks src_cb;
    pm_open_options opts;
    pm_output_callbacks out_cb;
    pm_session session;
    pm_stream_info sinfo;
    pm_sync_stats stats;
    pm_position clk_us;
    WCHAR wide_path[MAX_PATH];
    DWORD base_tick;
    DWORD paused_accum_ms;
    DWORD pause_started_tick;
    int rc;
    int using_waveout;
    int wait_ms;
    int work_burst;

    p = (AppMediaPlayer *)param;
    src = NULL;
    session = NULL;
    using_waveout = 0;
    work_burst = 0;

    if (p->is_local) {
        char local_utf8[PHTTP_URL_MAX];
        const char *path_utf8;
        if (AppUrlRouter_FileUrlToLocalPath(p->source_utf8, local_utf8,
                (int)sizeof(local_utf8)) == 0) {
            path_utf8 = local_utf8;
        } else {
            path_utf8 = p->source_utf8;
            if (_strnicmp(path_utf8, "file:///", 8) == 0) {
                path_utf8 += 8;
            } else if (_strnicmp(path_utf8, "file://", 7) == 0) {
                path_utf8 += 7;
            }
        }
        if (MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wide_path, MAX_PATH) == 0) {
            EnterCriticalSection(&p->lock);
            p->state = APP_MEDIA_STATE_ERROR;
            strcpy(p->error_text, "Invalid local file path.");
            LeaveCriticalSection(&p->lock);
            app_media_notify_state(p);
            return 0;
        }
        src = AppMediaSource_OpenFile(wide_path);
    } else {
        src = AppMediaSource_OpenHttp(p->source_utf8,
                p->cache_dir[0] != L'\0' ? p->cache_dir : NULL, 30000UL);
    }

    EnterCriticalSection(&p->lock);
    p->source = src;
    if (p->stop_requested || src == NULL) {
        if (!p->stop_requested) {
            p->state = APP_MEDIA_STATE_ERROR;
            strcpy(p->error_text, p->is_local ?
                    "Unable to open local media file." :
                    "Unable to open network media stream.");
        }
        LeaveCriticalSection(&p->lock);
        app_media_notify_state(p);
        goto cleanup;
    }
    LeaveCriticalSection(&p->lock);

    if (AppMediaSource_GetCallbacks(src, &src_cb) != 0) {
        rc = PMEDIA_ERROR_IO;
        goto open_fail;
    }

    memset(&out_cb, 0, sizeof(out_cb));
    out_cb.size = sizeof(out_cb);
    out_cb.context = p;
    out_cb.video = app_media_video_cb;
    out_cb.audio = app_media_audio_cb;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT | PMEDIA_OPEN_SYNC_AV;

    rc = p->api->pm_open(&src_cb, &opts, &out_cb, &session);
    if (rc == PMEDIA_OK && session != NULL) {
        using_waveout = 1;
    } else {
        opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_SYNC_AV;
        rc = p->api->pm_open(&src_cb, &opts, &out_cb, &session);
    }
    if (rc != PMEDIA_OK || session == NULL) {
open_fail:
        EnterCriticalSection(&p->lock);
        if (!p->stop_requested) {
            p->state = APP_MEDIA_STATE_ERROR;
            _snprintf(p->error_text, sizeof(p->error_text) - 1,
                    "Unsupported or unreadable media (err=%d).", rc);
            p->error_text[sizeof(p->error_text) - 1] = '\0';
        }
        LeaveCriticalSection(&p->lock);
        app_media_notify_state(p);
        goto cleanup;
    }

    memset(&sinfo, 0, sizeof(sinfo));
    sinfo.size = sizeof(sinfo);
    if (p->api->pm_get_stream_info(session, &sinfo) == PMEDIA_OK) {
        EnterCriticalSection(&p->lock);
        p->info = sinfo;
        p->has_info = 1;
        p->state = APP_MEDIA_STATE_PLAYING;
        LeaveCriticalSection(&p->lock);
    } else {
        EnterCriticalSection(&p->lock);
        p->state = APP_MEDIA_STATE_PLAYING;
        LeaveCriticalSection(&p->lock);
    }
    app_media_notify_state(p);

    base_tick = GetTickCount();
    paused_accum_ms = 0;
    pause_started_tick = 0;

    for (;;) {
        int do_stop;
        int do_pause_toggle;
        int do_mute_toggle;
        int do_vol;
        int vol_val;
        int do_seek;
        pm_position seek_us;
        int is_paused;
        int cur_state;
        int win_active;

        EnterCriticalSection(&p->lock);
        do_stop = p->stop_requested;
        do_pause_toggle = p->cmd_pause_toggle; p->cmd_pause_toggle = 0;
        do_mute_toggle = p->cmd_mute_toggle; p->cmd_mute_toggle = 0;
        do_vol = p->cmd_volume_set; vol_val = p->cmd_volume_value; p->cmd_volume_set = 0;
        do_seek = p->cmd_seek_pending; seek_us = p->cmd_seek_us; p->cmd_seek_pending = 0;
        is_paused = p->paused;
        cur_state = p->state;
        win_active = p->window_active;
        LeaveCriticalSection(&p->lock);

        if (do_stop) {
            break;
        }

        if (do_mute_toggle) {
            int new_muted;
            EnterCriticalSection(&p->lock);
            p->muted = !p->muted;
            new_muted = p->muted;
            LeaveCriticalSection(&p->lock);
            p->api->pm_set_muted(session, new_muted);
            app_media_notify_state(p);
        }

        if (do_vol) {
            if (vol_val < 0) { vol_val = 0; }
            if (vol_val > PMEDIA_VOLUME_MAX) { vol_val = PMEDIA_VOLUME_MAX; }
            EnterCriticalSection(&p->lock);
            p->volume = vol_val;
            if (vol_val > 0 && p->muted) {
                p->muted = 0;
                p->api->pm_set_muted(session, 0);
            }
            LeaveCriticalSection(&p->lock);
            p->api->pm_set_volume(session, vol_val);
            app_media_notify_state(p);
        }

        if (do_seek) {
            if (seek_us < 0) { seek_us = 0; }
            if (p->api->pm_seek(session, seek_us) == PMEDIA_OK) {
                base_tick = GetTickCount();
                paused_accum_ms = 0;
                EnterCriticalSection(&p->lock);
                p->current_pos_us = seek_us;
                if (p->state == APP_MEDIA_STATE_ENDED) {
                    p->state = p->paused ? APP_MEDIA_STATE_PAUSED : APP_MEDIA_STATE_PLAYING;
                }
                LeaveCriticalSection(&p->lock);
                app_media_notify_state(p);
            }
        }

        if (do_pause_toggle) {
            if (cur_state == APP_MEDIA_STATE_ENDED) {
                if (p->api->pm_seek(session, 0) == PMEDIA_OK) {
                    p->api->pm_resume(session);
                    base_tick = GetTickCount();
                    paused_accum_ms = 0;
                    EnterCriticalSection(&p->lock);
                    p->paused = 0;
                    p->current_pos_us = 0;
                    p->state = APP_MEDIA_STATE_PLAYING;
                    LeaveCriticalSection(&p->lock);
                    app_media_notify_state(p);
                }
            } else if (!is_paused) {
                p->api->pm_pause(session);
                pause_started_tick = GetTickCount();
                EnterCriticalSection(&p->lock);
                p->paused = 1;
                p->state = APP_MEDIA_STATE_PAUSED;
                LeaveCriticalSection(&p->lock);
                app_media_notify_state(p);
            } else {
                p->api->pm_resume(session);
                if (pause_started_tick != 0) {
                    paused_accum_ms += (DWORD)(GetTickCount() - pause_started_tick);
                    pause_started_tick = 0;
                }
                EnterCriticalSection(&p->lock);
                p->paused = 0;
                p->state = APP_MEDIA_STATE_PLAYING;
                LeaveCriticalSection(&p->lock);
                app_media_notify_state(p);
            }
            continue;
        }

        EnterCriticalSection(&p->lock);
        is_paused = p->paused;
        cur_state = p->state;
        LeaveCriticalSection(&p->lock);

        if (is_paused || cur_state == APP_MEDIA_STATE_ENDED ||
                cur_state == APP_MEDIA_STATE_ERROR) {
            AppMediaPower_KeepAwake(0);
            WaitForSingleObject(p->wake_event, 200);
            continue;
        }

        AppMediaPower_KeepAwake(win_active && p->has_info && p->info.has_video);

        clk_us = (pm_position)((DWORD)(GetTickCount() - base_tick) - paused_accum_ms) * 1000i64;
        rc = p->api->pm_pump(session, clk_us, 0);

        if (using_waveout) {
            pm_position hw_us;
            hw_us = 0;
            if (p->api->pm_get_playback_clock_us(session, &hw_us) == PMEDIA_OK && hw_us >= 0) {
                EnterCriticalSection(&p->lock);
                if (!p->cmd_seek_pending) {
                    p->current_pos_us = hw_us;
                }
                LeaveCriticalSection(&p->lock);
            }
        }

        if (rc == PMEDIA_EOF) {
            AppMediaPower_KeepAwake(0);
            EnterCriticalSection(&p->lock);
            p->state = APP_MEDIA_STATE_ENDED;
            if (p->has_info && p->info.duration_us > 0) {
                p->current_pos_us = p->info.duration_us;
            }
            LeaveCriticalSection(&p->lock);
            app_media_notify_state(p);
            continue;
        }

        if (rc < 0) {
            const char *err;
            AppMediaPower_KeepAwake(0);
            err = p->api->pm_last_error(session);
            EnterCriticalSection(&p->lock);
            if (!p->stop_requested) {
                p->state = APP_MEDIA_STATE_ERROR;
                _snprintf(p->error_text, sizeof(p->error_text) - 1, "%s",
                        (err != NULL && err[0] != '\0') ? err : "Playback error.");
                p->error_text[sizeof(p->error_text) - 1] = '\0';
            }
            LeaveCriticalSection(&p->lock);
            app_media_notify_state(p);
            continue;
        }

        /* NEVER sleep a full OS tick on PMEDIA_OK (Sleep(1) costs 10-15ms on
         * WinCE!). Use cooperative Sleep(0) yield so UI/touch/waveapi stay
         * responsive with zero timer-tick tax. */
        if (rc == PMEDIA_WOULD_BLOCK) {
            work_burst = 0;
            wait_ms = 5;
            memset(&stats, 0, sizeof(stats));
            stats.size = sizeof(stats);
            if (p->api->pm_get_sync_stats(session, &stats) == PMEDIA_OK &&
                    stats.suggested_wait_ms > 0) {
                wait_ms = stats.suggested_wait_ms;
                if (wait_ms > 12) { wait_ms = 12; }
            }
            WaitForSingleObject(p->wake_event, (DWORD)wait_ms);
        } else {
            work_burst++;
            if (work_burst >= 6) {
                work_burst = 0;
                Sleep(0);
            }
        }
    }

cleanup:
    AppMediaPower_KeepAwake(0);
    if (session != NULL) {
        p->api->pm_stop(session);
        p->api->pm_close(session);
    }
    EnterCriticalSection(&p->lock);
    p->source = NULL;
    LeaveCriticalSection(&p->lock);
    if (src != NULL) {
        AppMediaSource_Close(src);
    }
    return 0;
}

static void app_player_stop_worker(AppMediaPlayer *p)
{
    if (p == NULL) {
        return;
    }
    EnterCriticalSection(&p->lock);
    p->stop_requested = 1;
    if (p->source != NULL) {
        AppMediaSource_Cancel(p->source);
    }
    SetEvent(p->wake_event);
    LeaveCriticalSection(&p->lock);

    if (p->worker != NULL) {
        WaitForSingleObject(p->worker, 10000);
        CloseHandle(p->worker);
        p->worker = NULL;
    }
}

/* ------------------------------------------------------------------------- */
/* Softkey menu bar, fullscreen & overlay auto-hide management               */
/* ------------------------------------------------------------------------- */

static void app_player_reset_autohide(AppMediaPlayer *p)
{
    if (p == NULL || p->hwnd == NULL) {
        return;
    }
    KillTimer(p->hwnd, APP_MEDIA_TIMER_AUTOHIDE);
    if (p->overlay_visible && p->has_video_frame &&
            !p->in_menu_loop && !p->dragging_seek) {
        int playing;
        EnterCriticalSection(&p->lock);
        playing = (p->state == APP_MEDIA_STATE_PLAYING) ? 1 : 0;
        LeaveCriticalSection(&p->lock);
        if (playing) {
            SetTimer(p->hwnd, APP_MEDIA_TIMER_AUTOHIDE, APP_MEDIA_AUTOHIDE_MS, NULL);
        }
    }
}

static void app_player_sync_softkeys(AppMediaPlayer *p)
{
    int playing;
    int muted;
    int fs;
    WCHAR play_lbl[32];
    WCHAR fs_lbl[32];
    WCHAR mute_lbl[32];

    if (p == NULL || !p->is_standalone || p->hwnd == NULL) {
        return;
    }
    EnterCriticalSection(&p->lock);
    playing = (p->state == APP_MEDIA_STATE_PLAYING) ? 1 : 0;
    muted = p->muted ? 1 : 0;
    LeaveCriticalSection(&p->lock);
    fs = p->is_fullscreen ? 1 : 0;

    if (playing == p->last_softkey_playing &&
            muted == p->last_softkey_muted &&
            fs == p->last_softkey_fs) {
        return;
    }
    p->last_softkey_playing = playing;
    p->last_softkey_muted = muted;
    p->last_softkey_fs = fs;

    if (p->is_zh) {
        wcscpy(play_lbl, playing ? L"\x6682\x505c" : L"\x64ad\x653e");
        wcscpy(fs_lbl,   fs ? L"\x9000\x51fa\x5168\x5c4f" : L"\x5168\x5c4f");
        wcscpy(mute_lbl, muted ? L"\x53d6\x6d88\x9759\x97f3" : L"\x9759\x97f3");
    } else {
        wcscpy(play_lbl, playing ? L"Pause" : L"Play");
        wcscpy(fs_lbl,   fs ? L"Exit Fullscreen" : L"Fullscreen");
        wcscpy(mute_lbl, muted ? L"Unmute" : L"Mute");
    }

#ifdef _WIN32_WCE
    if (p->menu_bar != NULL && !p->menu_bar_is_ce5) {
        TBBUTTONINFO tbi;
        HMENU sub;
        MENUITEMINFOW mii;

        memset(&tbi, 0, sizeof(tbi));
        tbi.cbSize = sizeof(tbi);
        tbi.dwMask = TBIF_TEXT;
        tbi.pszText = play_lbl;
        SendMessage(p->menu_bar, TB_SETBUTTONINFO,
                APP_CMD_PLAYER_PLAY_PAUSE, (LPARAM)&tbi);

        sub = (HMENU)SendMessage(p->menu_bar, SHCMBM_GETSUBMENU, 0,
                APP_CMD_PLAYER_MENU);
        if (sub != NULL) {
            memset(&mii, 0, sizeof(mii));
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_TYPE;
            mii.fType = MFT_STRING;
            mii.dwTypeData = fs_lbl;
            SetMenuItemInfoW(sub, APP_CMD_PLAYER_FULLSCREEN, FALSE, &mii);
            mii.dwTypeData = mute_lbl;
            SetMenuItemInfoW(sub, APP_CMD_PLAYER_MUTE, FALSE, &mii);
        }
    } else if (p->menu_bar != NULL && p->menu_bar_is_ce5) {
        HMENU root;
        HMENU sub;
        MENUITEMINFOW mii;

        root = CommandBar_GetMenu(p->menu_bar, 0);
        sub = (root != NULL) ? GetSubMenu(root, 0) : NULL;
        if (sub != NULL) {
            memset(&mii, 0, sizeof(mii));
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_TYPE;
            mii.fType = MFT_STRING;
            mii.dwTypeData = fs_lbl;
            SetMenuItemInfoW(sub, APP_CMD_PLAYER_FULLSCREEN, FALSE, &mii);
            mii.dwTypeData = mute_lbl;
            SetMenuItemInfoW(sub, APP_CMD_PLAYER_MUTE, FALSE, &mii);
            CommandBar_DrawMenuBar(p->menu_bar, 0);
        }
    }
#else
    {
        HMENU root;
        HMENU sub;
        root = GetMenu(p->hwnd);
        sub = (root != NULL) ? GetSubMenu(root, 0) : NULL;
        if (sub != NULL) {
            ModifyMenuW(sub, APP_CMD_PLAYER_FULLSCREEN,
                    MF_BYCOMMAND | MF_STRING, APP_CMD_PLAYER_FULLSCREEN, fs_lbl);
            ModifyMenuW(sub, APP_CMD_PLAYER_MUTE,
                    MF_BYCOMMAND | MF_STRING, APP_CMD_PLAYER_MUTE, mute_lbl);
        }
    }
#endif
}

static void app_media_compute_layout(AppMediaPlayer *p);

static void app_player_apply_shell_visibility(AppMediaPlayer *p, int reposition_window)
{
    int show_mb;

    if (p == NULL || !p->is_standalone || p->hwnd == NULL) {
        return;
    }
    show_mb = (p->overlay_visible || !p->has_video_frame || !p->is_fullscreen) ? 1 : 0;

#ifdef _WIN32_WCE
    {
        int sx;
        int sy;

        sx = GetSystemMetrics(SM_CXSCREEN);
        sy = GetSystemMetrics(SM_CYSCREEN);
        if (p->is_fullscreen) {
            AppShell_FullScreen(p->hwnd,
                    SHFS_HIDETASKBAR | SHFS_HIDESIPBUTTON | SHFS_HIDESTARTICON);
            if (reposition_window) {
                /* Full physical screen; never shrink video when overlay pops up! */
                SetWindowPos(p->hwnd, HWND_TOP, 0, 0, sx, sy, SWP_SHOWWINDOW);
            }
            if (p->menu_bar != NULL && !p->menu_bar_is_ce5) {
                if (show_mb) {
                    int mb_h = p->menu_bar_h > 0 ? p->menu_bar_h : app_dpi_scale(p->dpi > 0 ? p->dpi : 96, 26);
                    SetWindowPos(p->menu_bar, HWND_TOP, 0, sy - mb_h, sx, mb_h,
                            SWP_NOACTIVATE | SWP_SHOWWINDOW);
                } else {
                    ShowWindow(p->menu_bar, SW_HIDE);
                }
            } else if (p->menu_bar != NULL && p->menu_bar_is_ce5) {
                ShowWindow(p->menu_bar, show_mb ? SW_SHOW : SW_HIDE);
            }
        } else {
            RECT wa;
            int mb_h;

            AppShell_FullScreen(p->hwnd,
                    SHFS_SHOWTASKBAR | SHFS_SHOWSTARTICON | SHFS_HIDESIPBUTTON);
            memset(&wa, 0, sizeof(wa));
            if (!SystemParametersInfo(SPI_GETWORKAREA, 0, &wa, 0) ||
                    wa.right <= wa.left || wa.bottom <= wa.top) {
                wa.left = 0; wa.top = 0; wa.right = sx; wa.bottom = sy;
            }
            mb_h = (p->menu_bar != NULL && !p->menu_bar_is_ce5) ? p->menu_bar_h : 0;
            if (reposition_window) {
                SetWindowPos(p->hwnd, HWND_TOP, wa.left, wa.top,
                        wa.right - wa.left, (wa.bottom - wa.top) - mb_h,
                        SWP_SHOWWINDOW);
            }
            if (p->menu_bar != NULL && !p->menu_bar_is_ce5) {
                SetWindowPos(p->menu_bar, HWND_TOP, 0, sy - mb_h, sx, mb_h,
                        SWP_NOACTIVATE | SWP_SHOWWINDOW);
            } else if (p->menu_bar != NULL && p->menu_bar_is_ce5) {
                ShowWindow(p->menu_bar, SW_SHOW);
            }
        }
    }
#else
    if (reposition_window) {
        if (p->is_fullscreen) {
            int sx;
            int sy;
            if (p->saved_win_style == 0) {
                GetWindowRect(p->hwnd, &p->saved_win_rect);
                p->saved_win_style = (DWORD)GetWindowLong(p->hwnd, GWL_STYLE);
                p->saved_win_menu = GetMenu(p->hwnd);
            }
            SetMenu(p->hwnd, NULL);
            SetWindowLong(p->hwnd, GWL_STYLE,
                    WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
            sx = GetSystemMetrics(SM_CXSCREEN);
            sy = GetSystemMetrics(SM_CYSCREEN);
            SetWindowPos(p->hwnd, HWND_TOP, 0, 0, sx, sy,
                    SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        } else if (p->saved_win_style != 0) {
            SetWindowLong(p->hwnd, GWL_STYLE, (LONG)p->saved_win_style);
            if (p->saved_win_menu != NULL) {
                SetMenu(p->hwnd, p->saved_win_menu);
            }
            SetWindowPos(p->hwnd, HWND_NOTOPMOST,
                    p->saved_win_rect.left, p->saved_win_rect.top,
                    p->saved_win_rect.right - p->saved_win_rect.left,
                    p->saved_win_rect.bottom - p->saved_win_rect.top,
                    SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            p->saved_win_style = 0;
        }
    }
    (void)show_mb;
#endif
    app_media_compute_layout(p);
    p->video_bg_dirty = 1;
    InvalidateRect(p->hwnd, NULL, FALSE);
}

static void app_player_set_overlay_visible(AppMediaPlayer *p, int visible)
{
    int want;

    if (p == NULL || p->hwnd == NULL) {
        return;
    }
    want = visible ? 1 : 0;
    if (!want && !p->has_video_frame) {
        want = 1; /* Keep controls visible for audio-only / loading / error */
    }
    if (p->overlay_visible == want) {
        if (want) {
            app_player_reset_autohide(p);
        }
        return;
    }
    p->overlay_visible = want;
    if (p->is_standalone) {
        app_player_apply_shell_visibility(p, 0);
    } else {
        p->video_bg_dirty = 1;
        InvalidateRect(p->hwnd, NULL, FALSE);
    }
    app_player_reset_autohide(p);
}

static void app_player_toggle_fullscreen(AppMediaPlayer *p)
{
    if (p == NULL || !p->is_standalone) {
        return;
    }
    p->is_fullscreen = !p->is_fullscreen;
    p->overlay_visible = 1;
    app_player_sync_softkeys(p);
    app_player_apply_shell_visibility(p, 1);
    app_player_reset_autohide(p);
}

static void app_player_show_media_info(AppMediaPlayer *p)
{
    pm_stream_info info;
    int has_info;
    WCHAR msg[512];
    int dur_s;

    if (p == NULL || p->hwnd == NULL) {
        return;
    }
    EnterCriticalSection(&p->lock);
    has_info = p->has_info;
    info = p->info;
    LeaveCriticalSection(&p->lock);

    if (!has_info) {
        wcscpy(msg, p->is_zh ? L"\x6b63\x5728\x52a0\x8f7d\x5a92\x4f53\x4fe1\x606f..." :
                L"Loading media info...");
    } else {
        dur_s = (info.duration_us > 0) ? (int)(info.duration_us / 1000000i64) : 0;
        if (p->is_zh) {
            _snwprintf(msg, 511,
                    L"\x6587\x4ef6: %s\n\x89c6\x9891: %s (%dx%d)\n\x97f3\x9891: %s (%d Hz, %d ch)\n\x65f6\x957f: %02d:%02d",
                    p->title_w,
                    info.has_video ? L"\x6709" : L"\x65e0",
                    info.width, info.height,
                    info.has_audio ? L"\x6709" : L"\x65e0",
                    info.sample_rate, info.channels,
                    dur_s / 60, dur_s % 60);
        } else {
            _snwprintf(msg, 511,
                    L"File: %s\nVideo: %s (%dx%d)\nAudio: %s (%d Hz, %d ch)\nDuration: %02d:%02d",
                    p->title_w,
                    info.has_video ? L"Yes" : L"No",
                    info.width, info.height,
                    info.has_audio ? L"Yes" : L"No",
                    info.sample_rate, info.channels,
                    dur_s / 60, dur_s % 60);
        }
        msg[511] = L'\0';
    }
    p->in_menu_loop = 1;
    MessageBoxW(p->hwnd, msg, p->is_zh ? L"\x5a92\x4f53\x4fe1\x606f" : L"Media Info",
            MB_OK | MB_ICONINFORMATION);
    p->in_menu_loop = 0;
    app_player_reset_autohide(p);
}

/* ------------------------------------------------------------------------- */
/* Layout & vector GDI primitives                                            */
/* ------------------------------------------------------------------------- */

static void app_media_update_video_dst(AppMediaPlayer *p, int src_w, int src_h)
{
    int vw;
    int vh;
    int dst_w;
    int dst_h;
    int dst_x;
    int dst_y;

    vw = p->rc_video.right - p->rc_video.left;
    vh = p->rc_video.bottom - p->rc_video.top;
    if (vw <= 0 || vh <= 0 || src_w <= 0 || src_h <= 0) {
        SetRectEmpty(&p->rc_video_dst);
        return;
    }
    if (src_w * vh >= src_h * vw) {
        dst_w = vw;
        dst_h = (src_h * vw) / src_w;
    } else {
        dst_h = vh;
        dst_w = (src_w * vh) / src_h;
    }
    if (dst_w < 1) { dst_w = 1; }
    if (dst_h < 1) { dst_h = 1; }
    dst_x = p->rc_video.left + (vw - dst_w) / 2;
    dst_y = p->rc_video.top + (vh - dst_h) / 2;
    p->rc_video_dst.left = dst_x;
    p->rc_video_dst.top = dst_y;
    p->rc_video_dst.right = dst_x + dst_w;
    p->rc_video_dst.bottom = dst_y + dst_h;
    p->last_video_w = src_w;
    p->last_video_h = src_h;
}

static void app_media_compute_layout(AppMediaPlayer *p)
{
    HDC dc;
    int dpi;
    int w;
    int h;
    int pad;
    int top_h;
    int bot_h;
    int bot_margin;
    int btn_sz;
    int time_w;
    int track_h;
    int cy;

    if (p == NULL || p->hwnd == NULL) {
        return;
    }
    dc = GetDC(p->hwnd);
    if (dc != NULL) {
        app_media_ensure_fonts(p, dc);
        ReleaseDC(p->hwnd, dc);
    }
    dpi = p->dpi > 0 ? p->dpi : 96;

    GetClientRect(p->hwnd, &p->rc_client);
    w = p->rc_client.right - p->rc_client.left;
    h = p->rc_client.bottom - p->rc_client.top;
    pad = app_dpi_scale(dpi, 6);

    /* Video ALWAYS gets the full client area (overlay floats on top, never squeezes!). */
    p->rc_video = p->rc_client;

    /* Slim overlay heights */
    top_h = app_dpi_scale(dpi, 22);
    bot_h = app_dpi_scale(dpi, 32);
    if (top_h + bot_h > h / 2) {
        top_h = app_dpi_scale(dpi, 18);
        bot_h = app_dpi_scale(dpi, 26);
    }

    /* When in fullscreen on WM6 with aygshell softkey bar overlaid at bottom,
     * place the slim scrubber strip directly above the softkey bar! */
    bot_margin = 0;
#ifdef _WIN32_WCE
    if (p->is_standalone && p->is_fullscreen &&
            p->menu_bar != NULL && !p->menu_bar_is_ce5) {
        bot_margin = p->menu_bar_h > 0 ? p->menu_bar_h : app_dpi_scale(dpi, 26);
    }
#endif

    /* Top overlay strip */
    p->rc_ov_top.left = 0;
    p->rc_ov_top.top = 0;
    p->rc_ov_top.right = w;
    p->rc_ov_top.bottom = top_h;
#ifdef _WIN32_WCE
    if (p->is_standalone && p->menu_bar != NULL && p->menu_bar_is_ce5) {
        int cb_h = p->menu_bar_h > 0 ? p->menu_bar_h : app_dpi_scale(dpi, 24);
        p->rc_ov_top.top = cb_h;
        p->rc_ov_top.bottom = cb_h + top_h;
    }
#endif

    btn_sz = top_h - app_dpi_scale(dpi, 4);
    if (btn_sz < 14) { btn_sz = 14; }
    p->rc_btn_close.right = w - pad;
    p->rc_btn_close.left = p->rc_btn_close.right - btn_sz;
    p->rc_btn_close.top = p->rc_ov_top.top + (top_h - btn_sz) / 2;
    p->rc_btn_close.bottom = p->rc_btn_close.top + btn_sz;

    if (p->is_standalone) {
        p->rc_btn_fs.right = p->rc_btn_close.left - app_dpi_scale(dpi, 5);
        p->rc_btn_fs.left = p->rc_btn_fs.right - btn_sz;
        p->rc_btn_fs.top = p->rc_btn_close.top;
        p->rc_btn_fs.bottom = p->rc_btn_close.bottom;
    } else {
        SetRectEmpty(&p->rc_btn_fs);
    }

    /* Single-row slim bottom overlay bar:
     * [Play] [00:04] [=======o-------] [00:12] [Mute] */
    p->rc_ov_bot.left = 0;
    p->rc_ov_bot.right = w;
    p->rc_ov_bot.bottom = h - bot_margin;
    if (p->rc_ov_bot.bottom < bot_h) { p->rc_ov_bot.bottom = h; }
    p->rc_ov_bot.top = p->rc_ov_bot.bottom - bot_h;

    btn_sz = bot_h - app_dpi_scale(dpi, 6);
    if (btn_sz < 18) { btn_sz = 18; }
    cy = (p->rc_ov_bot.top + p->rc_ov_bot.bottom) / 2;

    p->rc_btn_play.left = pad;
    p->rc_btn_play.right = p->rc_btn_play.left + btn_sz;
    p->rc_btn_play.top = cy - btn_sz / 2;
    p->rc_btn_play.bottom = p->rc_btn_play.top + btn_sz;

    p->rc_btn_mute.right = w - pad;
    p->rc_btn_mute.left = p->rc_btn_mute.right - btn_sz;
    p->rc_btn_mute.top = p->rc_btn_play.top;
    p->rc_btn_mute.bottom = p->rc_btn_play.bottom;

    time_w = app_dpi_scale(dpi, 34);
    p->rc_time_cur.left = p->rc_btn_play.right + app_dpi_scale(dpi, 5);
    p->rc_time_cur.right = p->rc_time_cur.left + time_w;
    p->rc_time_cur.top = p->rc_ov_bot.top;
    p->rc_time_cur.bottom = p->rc_ov_bot.bottom;

    p->rc_time_dur.right = p->rc_btn_mute.left - app_dpi_scale(dpi, 5);
    p->rc_time_dur.left = p->rc_time_dur.right - time_w;
    p->rc_time_dur.top = p->rc_ov_bot.top;
    p->rc_time_dur.bottom = p->rc_ov_bot.bottom;

    p->rc_seek_hit.left = p->rc_time_cur.right + app_dpi_scale(dpi, 4);
    p->rc_seek_hit.right = p->rc_time_dur.left - app_dpi_scale(dpi, 4);
    if (p->rc_seek_hit.right < p->rc_seek_hit.left) {
        p->rc_seek_hit.right = p->rc_seek_hit.left;
    }
    p->rc_seek_hit.top = p->rc_ov_bot.top - app_dpi_scale(dpi, 6);
    if (p->rc_seek_hit.top < p->rc_ov_top.bottom) {
        p->rc_seek_hit.top = p->rc_ov_bot.top;
    }
    p->rc_seek_hit.bottom = p->rc_ov_bot.bottom;

    track_h = app_dpi_scale(dpi, 4);
    if (track_h < 3) { track_h = 3; }
    p->rc_seek_track.left = p->rc_seek_hit.left;
    p->rc_seek_track.right = p->rc_seek_hit.right;
    p->rc_seek_track.top = cy - track_h / 2;
    p->rc_seek_track.bottom = p->rc_seek_track.top + track_h;

    if (p->last_video_w > 0 && p->last_video_h > 0) {
        app_media_update_video_dst(p, p->last_video_w, p->last_video_h);
    }
    p->video_bg_dirty = 1;
}

static void app_format_time_w(pm_position us, WCHAR *out, int cap)
{
    int secs;
    int mins;

    if (us < 0) { us = 0; }
    secs = (int)(us / 1000000i64);
    mins = secs / 60;
    secs = secs % 60;
    _snwprintf(out, cap - 1, L"%02d:%02d", mins, secs);
    out[cap - 1] = L'\0';
}

static void app_fill_round_rect(HDC dc, const RECT *rc, int rad,
                                COLORREF fill, COLORREF border)
{
    HBRUSH br;
    HPEN pen;
    HGDIOBJ old_br;
    HGDIOBJ old_pen;

    br = CreateSolidBrush(fill);
    pen = CreatePen(PS_SOLID, 1, border);
    old_br = SelectObject(dc, br);
    old_pen = SelectObject(dc, pen);
    RoundRect(dc, rc->left, rc->top, rc->right, rc->bottom, rad, rad);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);
}

static void app_draw_line_seg(HDC dc, int x0, int y0, int x1, int y1,
                              int width, COLORREF color)
{
    POINT pts[2];
    HPEN pen;
    HGDIOBJ old_pen;

    pts[0].x = x0; pts[0].y = y0;
    pts[1].x = x1; pts[1].y = y1;
    pen = CreatePen(PS_SOLID, width, color);
    old_pen = SelectObject(dc, pen);
    Polyline(dc, pts, 2);
    SelectObject(dc, old_pen);
    DeleteObject(pen);
}

static void app_draw_play_icon(HDC dc, const RECT *rc, COLORREF color)
{
    POINT tri[3];
    HBRUSH br;
    HPEN pen;
    HGDIOBJ old_br;
    HGDIOBJ old_pen;
    int cx;
    int cy;
    int r;

    cx = (rc->left + rc->right) / 2;
    cy = (rc->top + rc->bottom) / 2;
    r = ((rc->right - rc->left) * 28) / 100;
    if (r < 4) { r = 4; }
    tri[0].x = cx - (r * 6) / 10 + 1;
    tri[0].y = cy - r;
    tri[1].x = cx - (r * 6) / 10 + 1;
    tri[1].y = cy + r;
    tri[2].x = cx + r + 1;
    tri[2].y = cy;

    br = CreateSolidBrush(color);
    pen = CreatePen(PS_SOLID, 1, color);
    old_br = SelectObject(dc, br);
    old_pen = SelectObject(dc, pen);
    Polygon(dc, tri, 3);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);
}

static void app_draw_pause_icon(HDC dc, const RECT *rc, COLORREF color)
{
    HBRUSH br;
    RECT b1;
    RECT b2;
    int cx;
    int cy;
    int h;
    int bw;
    int gap;

    cx = (rc->left + rc->right) / 2;
    cy = (rc->top + rc->bottom) / 2;
    h = ((rc->bottom - rc->top) * 44) / 100;
    if (h < 8) { h = 8; }
    bw = h / 3;
    if (bw < 2) { bw = 2; }
    gap = bw;

    b1.left = cx - gap / 2 - bw;
    b1.right = cx - gap / 2;
    b1.top = cy - h / 2;
    b1.bottom = b1.top + h;

    b2.left = cx + gap / 2 + (gap & 1);
    b2.right = b2.left + bw;
    b2.top = b1.top;
    b2.bottom = b1.bottom;

    br = CreateSolidBrush(color);
    FillRect(dc, &b1, br);
    FillRect(dc, &b2, br);
    DeleteObject(br);
}

static void app_draw_speaker_icon(HDC dc, const RECT *rc, int muted, int dpi)
{
    POINT body[6];
    HBRUSH br;
    HPEN pen;
    HGDIOBJ old_br;
    HGDIOBJ old_pen;
    COLORREF fg;
    int cx;
    int cy;
    int s;
    int lw;

    cx = (rc->left + rc->right) / 2;
    cy = (rc->top + rc->bottom) / 2;
    s = ((rc->right - rc->left) * 26) / 100;
    if (s < 4) { s = 4; }
    lw = app_dpi_scale(dpi, 1);
    if (lw < 1) { lw = 1; }
    fg = muted ? RGB(150, 158, 170) : RGB(226, 234, 244);

    body[0].x = cx - s;          body[0].y = cy - s / 2;
    body[1].x = cx - s / 3;      body[1].y = cy - s / 2;
    body[2].x = cx + s / 4;      body[2].y = cy - s;
    body[3].x = cx + s / 4;      body[3].y = cy + s;
    body[4].x = cx - s / 3;      body[4].y = cy + s / 2;
    body[5].x = cx - s;          body[5].y = cy + s / 2;

    br = CreateSolidBrush(fg);
    pen = CreatePen(PS_SOLID, 1, fg);
    old_br = SelectObject(dc, br);
    old_pen = SelectObject(dc, pen);
    Polygon(dc, body, 6);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);

    if (muted) {
        int x1 = cx + s / 2;
        int x2 = cx + s + lw;
        int y1 = cy - s / 2;
        int y2 = cy + s / 2;
        app_draw_line_seg(dc, x1, y1, x2, y2, lw + 1, RGB(235, 92, 92));
        app_draw_line_seg(dc, x2, y1, x1, y2, lw + 1, RGB(235, 92, 92));
    } else {
        int w1 = cx + s / 2 + lw;
        int w2 = cx + s + lw;
        app_draw_line_seg(dc, w1, cy - s / 2, w1, cy + s / 2, lw, RGB(92, 176, 255));
        app_draw_line_seg(dc, w2, cy - (s * 4) / 5, w2, cy + (s * 4) / 5, lw, RGB(92, 176, 255));
    }
}

static void app_draw_close_icon(HDC dc, const RECT *rc, int pressed, int dpi)
{
    int pad;
    int lw;
    int rad;

    rad = app_dpi_scale(dpi, 4);
    app_fill_round_rect(dc, rc, rad,
            pressed ? RGB(196, 58, 62) : RGB(42, 48, 58),
            pressed ? RGB(230, 96, 98) : RGB(66, 74, 88));
    pad = ((rc->right - rc->left) * 28) / 100;
    if (pad < 3) { pad = 3; }
    lw = app_dpi_scale(dpi, 1);
    if (lw < 1) { lw = 1; }
    app_draw_line_seg(dc, rc->left + pad, rc->top + pad,
            rc->right - pad - 1, rc->bottom - pad - 1,
            lw + 1, RGB(236, 240, 246));
    app_draw_line_seg(dc, rc->right - pad - 1, rc->top + pad,
            rc->left + pad, rc->bottom - pad - 1,
            lw + 1, RGB(236, 240, 246));
}

static void app_draw_fs_icon(HDC dc, const RECT *rc, int is_fs, int pressed, int dpi)
{
    int pad;
    int len;
    int lw;
    int rad;
    COLORREF c;
    int x0;
    int y0;
    int x1;
    int y1;

    rad = app_dpi_scale(dpi, 4);
    app_fill_round_rect(dc, rc, rad,
            pressed ? RGB(54, 114, 210) : RGB(42, 48, 58),
            pressed ? RGB(104, 166, 248) : RGB(66, 74, 88));
    pad = ((rc->right - rc->left) * 24) / 100;
    if (pad < 3) { pad = 3; }
    len = ((rc->right - rc->left) * 22) / 100;
    if (len < 3) { len = 3; }
    lw = app_dpi_scale(dpi, 1);
    if (lw < 1) { lw = 1; }
    c = RGB(226, 234, 246);
    x0 = rc->left + pad;
    y0 = rc->top + pad;
    x1 = rc->right - pad - 1;
    y1 = rc->bottom - pad - 1;
    if (!is_fs) {
        /* Expand corners */
        app_draw_line_seg(dc, x0, y0, x0 + len, y0, lw, c);
        app_draw_line_seg(dc, x0, y0, x0, y0 + len, lw, c);
        app_draw_line_seg(dc, x1, y0, x1 - len, y0, lw, c);
        app_draw_line_seg(dc, x1, y0, x1, y0 + len, lw, c);
        app_draw_line_seg(dc, x0, y1, x0 + len, y1, lw, c);
        app_draw_line_seg(dc, x0, y1, x0, y1 - len, lw, c);
        app_draw_line_seg(dc, x1, y1, x1 - len, y1, lw, c);
        app_draw_line_seg(dc, x1, y1, x1, y1 - len, lw, c);
    } else {
        /* Collapse inner box */
        int m = pad / 2 + 1;
        app_draw_line_seg(dc, x0 + m, y0 + m, x1 - m, y0 + m, lw, c);
        app_draw_line_seg(dc, x0 + m, y1 - m, x1 - m, y1 - m, lw, c);
        app_draw_line_seg(dc, x0 + m, y0 + m, x0 + m, y1 - m, lw, c);
        app_draw_line_seg(dc, x1 - m, y0 + m, x1 - m, y1 - m, lw, c);
    }
}

/* ------------------------------------------------------------------------- */
/* Overlay & Audio-stage drawing into an offscreen DC                        */
/* ------------------------------------------------------------------------- */

static void app_draw_top_overlay(AppMediaPlayer *p, HDC dc,
                                 int has_info, const pm_stream_info *info)
{
    HBRUSH bg_br;
    HGDIOBJ old_font;
    RECT badge_rc;
    RECT title_rc;
    RECT meta_rc;
    WCHAR meta_w[48];
    int dpi;
    int pad;
    int badge_w;
    int meta_w_px;
    int right_limit;

    dpi = p->dpi > 0 ? p->dpi : 96;
    bg_br = CreateSolidBrush(RGB(14, 18, 25));
    FillRect(dc, &p->rc_ov_top, bg_br);
    DeleteObject(bg_br);
    app_draw_line_seg(dc, p->rc_ov_top.left, p->rc_ov_top.bottom - 1,
            p->rc_ov_top.right, p->rc_ov_top.bottom - 1, 1, RGB(40, 48, 62));

    pad = app_dpi_scale(dpi, 6);
    badge_w = app_dpi_scale(dpi, 36);
    badge_rc.left = p->rc_ov_top.left + pad;
    badge_rc.right = badge_rc.left + badge_w;
    badge_rc.top = p->rc_ov_top.top + app_dpi_scale(dpi, 4);
    badge_rc.bottom = p->rc_ov_top.bottom - app_dpi_scale(dpi, 4);
    if (badge_rc.bottom > badge_rc.top + 8) {
        int is_vid = (has_info && info->has_video) ? 1 : 0;
        app_fill_round_rect(dc, &badge_rc, app_dpi_scale(dpi, 4),
                is_vid ? RGB(34, 96, 178) : RGB(36, 126, 90),
                is_vid ? RGB(64, 134, 220) : RGB(62, 166, 124));
        old_font = SelectObject(dc, p->font_small);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(240, 246, 255));
        DrawTextW(dc, is_vid ? L"VIDEO" : L"AUDIO", -1, &badge_rc,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old_font);
    }

    app_draw_close_icon(dc, &p->rc_btn_close,
            p->pressed_btn == APP_MEDIA_BTN_CLOSE, dpi);
    right_limit = p->rc_btn_close.left - pad;
    if (!IsRectEmpty(&p->rc_btn_fs)) {
        app_draw_fs_icon(dc, &p->rc_btn_fs, p->is_fullscreen,
                p->pressed_btn == APP_MEDIA_BTN_FULLSCREEN, dpi);
        right_limit = p->rc_btn_fs.left - pad;
    }

    meta_w[0] = L'\0';
    meta_w_px = 0;
    if (has_info && (p->rc_ov_top.right - p->rc_ov_top.left) >= app_dpi_scale(dpi, 220)) {
        if (info->has_video && info->width > 0 && info->height > 0) {
            _snwprintf(meta_w, 47, L"%dx%d", info->width, info->height);
        } else if (info->sample_rate > 0) {
            _snwprintf(meta_w, 47, L"%dkHz", (info->sample_rate + 500) / 1000);
        }
        meta_w[47] = L'\0';
        if (meta_w[0] != L'\0') {
            meta_w_px = app_dpi_scale(dpi, 54);
            meta_rc.right = right_limit;
            meta_rc.left = meta_rc.right - meta_w_px;
            meta_rc.top = p->rc_ov_top.top;
            meta_rc.bottom = p->rc_ov_top.bottom - 1;
            old_font = SelectObject(dc, p->font_ui);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(144, 158, 178));
            DrawTextW(dc, meta_w, -1, &meta_rc,
                    DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, old_font);
            right_limit = meta_rc.left - pad;
        }
    }

    title_rc.left = badge_rc.right + pad;
    title_rc.right = right_limit;
    title_rc.top = p->rc_ov_top.top;
    title_rc.bottom = p->rc_ov_top.bottom - 1;
    if (title_rc.right > title_rc.left + 12) {
        old_font = SelectObject(dc, p->font_title);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(238, 243, 250));
        DrawTextW(dc, p->title_w, -1, &title_rc,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old_font);
    }
}

static void app_draw_bottom_overlay(AppMediaPlayer *p, HDC dc,
                                    int state, int muted,
                                    int has_info, const pm_stream_info *info,
                                    pm_position pos_us)
{
    HBRUSH bg_br;
    HGDIOBJ old_font;
    WCHAR cur_w[24];
    WCHAR dur_w[24];
    int dpi;
    int track_w;
    int fill_w;
    int rad;

    dpi = p->dpi > 0 ? p->dpi : 96;
    bg_br = CreateSolidBrush(RGB(14, 18, 25));
    FillRect(dc, &p->rc_ov_bot, bg_br);
    DeleteObject(bg_br);
    app_draw_line_seg(dc, p->rc_ov_bot.left, p->rc_ov_bot.top,
            p->rc_ov_bot.right, p->rc_ov_bot.top, 1, RGB(40, 48, 62));

    /* Circular Play/Pause button */
    {
        HBRUSH pbr;
        HPEN ppen;
        HGDIOBJ obr;
        HGDIOBJ open;
        COLORREF pfill;
        pfill = (p->pressed_btn == APP_MEDIA_BTN_PLAY) ? RGB(36, 108, 212) :
                RGB(50, 138, 250);
        pbr = CreateSolidBrush(pfill);
        ppen = CreatePen(PS_SOLID, 1, RGB(104, 174, 255));
        obr = SelectObject(dc, pbr);
        open = SelectObject(dc, ppen);
        Ellipse(dc, p->rc_btn_play.left, p->rc_btn_play.top,
                p->rc_btn_play.right, p->rc_btn_play.bottom);
        SelectObject(dc, obr);
        SelectObject(dc, open);
        DeleteObject(pbr);
        DeleteObject(ppen);
        if (state == APP_MEDIA_STATE_PLAYING) {
            app_draw_pause_icon(dc, &p->rc_btn_play, RGB(250, 252, 255));
        } else {
            app_draw_play_icon(dc, &p->rc_btn_play, RGB(250, 252, 255));
        }
    }

    /* Mute button */
    app_fill_round_rect(dc, &p->rc_btn_mute, app_dpi_scale(dpi, 6),
            p->pressed_btn == APP_MEDIA_BTN_MUTE ? RGB(54, 66, 84) : RGB(30, 36, 46),
            muted ? RGB(178, 72, 76) : RGB(54, 64, 80));
    app_draw_speaker_icon(dc, &p->rc_btn_mute, muted, dpi);

    /* Time labels */
    if (p->dragging_seek) {
        pos_us = p->drag_preview_us;
    }
    app_format_time_w(pos_us, cur_w, 24);
    if (has_info && info->duration_us > 0) {
        app_format_time_w(info->duration_us, dur_w, 24);
    } else {
        wcscpy(dur_w, L"--:--");
    }
    old_font = SelectObject(dc, p->font_ui);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(224, 232, 244));
    DrawTextW(dc, cur_w, -1, &p->rc_time_cur, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SetTextColor(dc, RGB(144, 156, 174));
    DrawTextW(dc, dur_w, -1, &p->rc_time_dur, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old_font);

    /* Seek track + accent fill + scrubber thumb */
    track_w = p->rc_seek_track.right - p->rc_seek_track.left;
    if (track_w > 12) {
        int knob_r;
        int kx;
        int ky;
        HBRUSH kbr;
        HPEN kpen;
        HGDIOBJ obr;
        HGDIOBJ open;

        rad = p->rc_seek_track.bottom - p->rc_seek_track.top;
        app_fill_round_rect(dc, &p->rc_seek_track, rad,
                RGB(50, 58, 72), RGB(50, 58, 72));
        fill_w = 0;
        if (has_info && info->duration_us > 0 && pos_us > 0) {
            pm_position scaled;
            scaled = (pos_us * (pm_position)track_w) / info->duration_us;
            if (scaled < 0) { scaled = 0; }
            if (scaled > track_w) { scaled = track_w; }
            fill_w = (int)scaled;
        }
        if (fill_w > 0) {
            RECT r_fill;
            r_fill = p->rc_seek_track;
            r_fill.right = r_fill.left + fill_w;
            app_fill_round_rect(dc, &r_fill, rad,
                    RGB(58, 148, 255), RGB(58, 148, 255));
        }
        knob_r = app_dpi_scale(dpi, p->dragging_seek ? 6 : 5);
        kx = p->rc_seek_track.left + fill_w;
        ky = (p->rc_seek_track.top + p->rc_seek_track.bottom) / 2;
        kbr = CreateSolidBrush(RGB(245, 249, 255));
        kpen = CreatePen(PS_SOLID, app_dpi_scale(dpi, 1) + 1, RGB(58, 148, 255));
        obr = SelectObject(dc, kbr);
        open = SelectObject(dc, kpen);
        Ellipse(dc, kx - knob_r, ky - knob_r, kx + knob_r + 1, ky + knob_r + 1);
        SelectObject(dc, obr);
        SelectObject(dc, open);
        DeleteObject(kbr);
        DeleteObject(kpen);
    }
}

static void app_draw_audio_stage_content(AppMediaPlayer *p, HDC dc,
                                         int state, int has_info,
                                         const pm_stream_info *info,
                                         const char *err_copy)
{
    HBRUSH bg_br;
    HGDIOBJ old_font;
    RECT stage_rc;
    RECT card_rc;
    RECT disc_rc;
    RECT text_rc;
    WCHAR sub_w[160];
    int sw;
    int sh;
    int dpi;
    int card_w;
    int card_h;
    int disc_sz;

    dpi = p->dpi > 0 ? p->dpi : 96;
    bg_br = CreateSolidBrush(RGB(11, 14, 19));
    FillRect(dc, &p->rc_client, bg_br);
    DeleteObject(bg_br);

    stage_rc.left = p->rc_client.left;
    stage_rc.right = p->rc_client.right;
    stage_rc.top = p->rc_ov_top.bottom;
    stage_rc.bottom = p->rc_ov_bot.top;
    sw = stage_rc.right - stage_rc.left;
    sh = stage_rc.bottom - stage_rc.top;
    if (sw <= 20 || sh <= 20) {
        return;
    }

    card_w = sw - app_dpi_scale(dpi, 28);
    if (card_w > app_dpi_scale(dpi, 300)) { card_w = app_dpi_scale(dpi, 300); }
    if (card_w < app_dpi_scale(dpi, 120)) { card_w = sw - app_dpi_scale(dpi, 8); }
    card_h = sh - app_dpi_scale(dpi, 20);
    if (card_h > app_dpi_scale(dpi, 136)) { card_h = app_dpi_scale(dpi, 136); }
    if (card_h < app_dpi_scale(dpi, 68)) { card_h = sh - app_dpi_scale(dpi, 6); }

    card_rc.left = stage_rc.left + (sw - card_w) / 2;
    card_rc.right = card_rc.left + card_w;
    card_rc.top = stage_rc.top + (sh - card_h) / 2;
    card_rc.bottom = card_rc.top + card_h;
    app_fill_round_rect(dc, &card_rc, app_dpi_scale(dpi, 10),
            RGB(22, 27, 36), RGB(44, 54, 70));

    disc_sz = app_dpi_scale(dpi, 38);
    if (disc_sz > card_h / 2) { disc_sz = card_h / 2; }
    disc_rc.left = (card_rc.left + card_rc.right - disc_sz) / 2;
    disc_rc.right = disc_rc.left + disc_sz;
    disc_rc.top = card_rc.top + app_dpi_scale(dpi, 12);
    disc_rc.bottom = disc_rc.top + disc_sz;

    {
        HBRUSH dbr;
        HPEN dpen;
        HGDIOBJ obr;
        HGDIOBJ open;
        int i;
        int bar_count;
        int bar_w;
        int bar_gap;
        int eq_x;
        int eq_base;
        int max_bh;

        dbr = CreateSolidBrush(state == APP_MEDIA_STATE_ERROR ?
                RGB(88, 30, 34) : RGB(30, 62, 108));
        dpen = CreatePen(PS_SOLID, 1, state == APP_MEDIA_STATE_ERROR ?
                RGB(220, 90, 90) : RGB(72, 146, 238));
        obr = SelectObject(dc, dbr);
        open = SelectObject(dc, dpen);
        Ellipse(dc, disc_rc.left, disc_rc.top, disc_rc.right, disc_rc.bottom);
        SelectObject(dc, obr);
        SelectObject(dc, open);
        DeleteObject(dbr);
        DeleteObject(dpen);

        if (state == APP_MEDIA_STATE_PLAYING) {
            static const int eq_pat[4][5] = {
                { 45, 85, 60, 95, 50 },
                { 75, 50, 95, 60, 80 },
                { 55, 95, 70, 45, 90 },
                { 85, 65, 50, 90, 60 }
            };
            bar_count = 5;
            bar_w = app_dpi_scale(dpi, 3);
            bar_gap = app_dpi_scale(dpi, 2);
            eq_x = (disc_rc.left + disc_rc.right -
                    (bar_count * bar_w + (bar_count - 1) * bar_gap)) / 2;
            max_bh = (disc_sz * 54) / 100;
            eq_base = disc_rc.bottom - (disc_sz - max_bh) / 2;
            dbr = CreateSolidBrush(RGB(128, 204, 255));
            for (i = 0; i < bar_count; ++i) {
                RECT eb;
                int bh = (max_bh * eq_pat[p->ui_anim_tick & 3U][i]) / 100;
                if (bh < 3) { bh = 3; }
                eb.left = eq_x + i * (bar_w + bar_gap);
                eb.right = eb.left + bar_w;
                eb.bottom = eq_base;
                eb.top = eq_base - bh;
                FillRect(dc, &eb, dbr);
            }
            DeleteObject(dbr);
        } else if (state == APP_MEDIA_STATE_PAUSED || state == APP_MEDIA_STATE_ENDED) {
            app_draw_play_icon(dc, &disc_rc, RGB(230, 240, 255));
        }
    }

    text_rc.left = card_rc.left + app_dpi_scale(dpi, 10);
    text_rc.right = card_rc.right - app_dpi_scale(dpi, 10);
    text_rc.top = disc_rc.bottom + app_dpi_scale(dpi, 8);
    text_rc.bottom = text_rc.top + app_dpi_scale(dpi, 20);
    old_font = SelectObject(dc, p->font_title);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(240, 244, 250));
    DrawTextW(dc, p->title_w, -1, &text_rc,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old_font);

    text_rc.top = text_rc.bottom + app_dpi_scale(dpi, 2);
    text_rc.bottom = card_rc.bottom - app_dpi_scale(dpi, 6);
    old_font = SelectObject(dc, p->font_ui);
    if (state == APP_MEDIA_STATE_ERROR) {
        WCHAR err_w[256];
        SetTextColor(dc, RGB(255, 134, 126));
        if (MultiByteToWideChar(CP_UTF8, 0, err_copy, -1, err_w, 256) == 0) {
            wcscpy(err_w, L"Media playback error");
        }
        DrawTextW(dc, err_w, -1, &text_rc, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    } else if (state == APP_MEDIA_STATE_LOADING) {
        SetTextColor(dc, RGB(164, 178, 198));
        DrawTextW(dc, p->is_zh ? L"\x6b63\x5728\x52a0\x8f7d..." : L"Loading media...",
                -1, &text_rc, DT_CENTER | DT_TOP | DT_SINGLELINE);
    } else if (has_info) {
        SetTextColor(dc, RGB(144, 176, 214));
        _snwprintf(sub_w, 159, L"%s  |  %d Hz  |  %s",
                state == APP_MEDIA_STATE_PAUSED ? L"Paused" :
                state == APP_MEDIA_STATE_ENDED ? L"Ended" : L"Playing",
                info->sample_rate,
                info->channels >= 2 ? L"Stereo" : L"Mono");
        sub_w[159] = L'\0';
        DrawTextW(dc, sub_w, -1, &text_rc, DT_CENTER | DT_TOP | DT_SINGLELINE);
    }
    SelectObject(dc, old_font);
}

static void app_fill_letterbox_borders(HDC dc, const RECT *outer,
                                       const RECT *inner, HBRUSH br)
{
    RECT strip;

    if (inner->top > outer->top) {
        strip.left = outer->left; strip.top = outer->top;
        strip.right = outer->right; strip.bottom = inner->top;
        FillRect(dc, &strip, br);
    }
    if (inner->bottom < outer->bottom) {
        strip.left = outer->left; strip.top = inner->bottom;
        strip.right = outer->right; strip.bottom = outer->bottom;
        FillRect(dc, &strip, br);
    }
    if (inner->left > outer->left) {
        strip.left = outer->left; strip.top = inner->top;
        strip.right = inner->left; strip.bottom = inner->bottom;
        FillRect(dc, &strip, br);
    }
    if (inner->right < outer->right) {
        strip.left = inner->right; strip.top = inner->top;
        strip.right = outer->right; strip.bottom = inner->bottom;
        FillRect(dc, &strip, br);
    }
}

/* ------------------------------------------------------------------------- */
/* Zero-flicker paint pipeline (fast direct path + offscreen overlay compose)*/
/* ------------------------------------------------------------------------- */

static void app_media_paint(AppMediaPlayer *p, HDC dc, const RECT *rc_paint)
{
    int state;
    int muted;
    int has_video;
    int has_info;
    pm_stream_info info;
    pm_position pos_us;
    char err_copy[256];
    int cw;
    int ch;
    int draw_overlay;

    int slot;

    app_media_ensure_fonts(p, dc);
    cw = p->rc_client.right - p->rc_client.left;
    ch = p->rc_client.bottom - p->rc_client.top;
    if (cw <= 0 || ch <= 0) {
        return;
    }

    EnterCriticalSection(&p->lock);
    state = p->state;
    muted = p->muted;
    has_video = p->has_video_frame;
    has_info = p->has_info;
    info = p->info;
    pos_us = p->current_pos_us;
    strcpy(err_copy, p->error_text);
    slot = (has_video && p->dib[p->front_slot].bitmap != NULL) ? p->front_slot : -1;
    p->paint_slot = slot;
    p->frame_posted = 0;
    LeaveCriticalSection(&p->lock);

    draw_overlay = (p->overlay_visible || slot < 0) ? 1 : 0;

    /* Fast bottom-bar-only repaint (used while scrubbing & on UI timer ticks):
     * skips video rescaling and full-screen compositing completely (< 1 ms!). */
    if (draw_overlay && p->ui_mem_dc != NULL &&
            rc_paint->top >= p->rc_ov_bot.top &&
            rc_paint->bottom <= p->rc_ov_bot.bottom &&
            rc_paint->left >= p->rc_ov_bot.left &&
            rc_paint->right <= p->rc_ov_bot.right &&
            app_offscreen_ensure(&p->buf_compose, dc, cw, ch)) {
        HGDIOBJ old_cmp;
        int bw = p->rc_ov_bot.right - p->rc_ov_bot.left;
        int bh = p->rc_ov_bot.bottom - p->rc_ov_bot.top;
        old_cmp = SelectObject(p->ui_mem_dc, p->buf_compose.bitmap);
        app_draw_bottom_overlay(p, p->ui_mem_dc, state, muted,
                has_info, &info, pos_us);
        BitBlt(dc, p->rc_ov_bot.left, p->rc_ov_bot.top, bw, bh,
                p->ui_mem_dc, p->rc_ov_bot.left, p->rc_ov_bot.top, SRCCOPY);
        SelectObject(p->ui_mem_dc, old_cmp);
        if (slot >= 0) {
            EnterCriticalSection(&p->lock);
            p->paint_slot = -1;
            LeaveCriticalSection(&p->lock);
        }
        return;
    }

    if (slot >= 0) {
        AppRgb565Dib *d;
        int geom_changed;

        d = &p->dib[slot];
        geom_changed = (d->width != p->last_video_w || d->height != p->last_video_h ||
                IsRectEmpty(&p->rc_video_dst));
        if (geom_changed) {
            app_media_update_video_dst(p, d->width, d->height);
            p->video_bg_dirty = 1;
        }
        if (p->video_mem_dc == NULL) {
            p->video_mem_dc = CreateCompatibleDC(dc);
        }
        if (p->ui_mem_dc == NULL) {
            p->ui_mem_dc = CreateCompatibleDC(dc);
        }

        if (!draw_overlay) {
            /* Fast immersed fullscreen path: no overlay, zero black-wipe! */
            HGDIOBJ old_vid;
            int dst_w;
            int dst_h;

            if (p->video_bg_dirty ||
                    rc_paint->left < p->rc_video_dst.left ||
                    rc_paint->top < p->rc_video_dst.top ||
                    rc_paint->right > p->rc_video_dst.right ||
                    rc_paint->bottom > p->rc_video_dst.bottom) {
                HBRUSH cine_br = CreateSolidBrush(RGB(0, 0, 0));
                app_fill_letterbox_borders(dc, &p->rc_video, &p->rc_video_dst, cine_br);
                DeleteObject(cine_br);
                p->video_bg_dirty = 0;
            }
            if (p->video_mem_dc != NULL && !IsRectEmpty(&p->rc_video_dst)) {
                dst_w = p->rc_video_dst.right - p->rc_video_dst.left;
                dst_h = p->rc_video_dst.bottom - p->rc_video_dst.top;
                if (dst_w == d->width && dst_h == d->height) {
                    old_vid = SelectObject(p->video_mem_dc, d->bitmap);
                    BitBlt(dc, p->rc_video_dst.left, p->rc_video_dst.top,
                            dst_w, dst_h, p->video_mem_dc, 0, 0, SRCCOPY);
                    SelectObject(p->video_mem_dc, old_vid);
                } else if (app_dib_ensure(&p->scaled_dib, dst_w, dst_h)) {
                    app_scale_rgb565_dib(d, &p->scaled_dib);
                    old_vid = SelectObject(p->video_mem_dc, p->scaled_dib.bitmap);
                    BitBlt(dc, p->rc_video_dst.left, p->rc_video_dst.top,
                            dst_w, dst_h, p->video_mem_dc, 0, 0, SRCCOPY);
                    SelectObject(p->video_mem_dc, old_vid);
                } else {
                    old_vid = SelectObject(p->video_mem_dc, d->bitmap);
                    StretchBlt(dc, p->rc_video_dst.left, p->rc_video_dst.top,
                            dst_w, dst_h, p->video_mem_dc,
                            0, 0, d->width, d->height, SRCCOPY);
                    SelectObject(p->video_mem_dc, old_vid);
                }
            }
        } else if (p->video_mem_dc != NULL && p->ui_mem_dc != NULL &&
                app_offscreen_ensure(&p->buf_compose, dc, cw, ch)) {
            /* Single-buffer offscreen composition: fast RGB565 scale + overlays -> 1 BitBlt! */
            HGDIOBJ old_cmp;
            HGDIOBJ old_vid;
            HBRUSH cine_br;
            int dst_w;
            int dst_h;

            old_cmp = SelectObject(p->ui_mem_dc, p->buf_compose.bitmap);
            cine_br = CreateSolidBrush(RGB(0, 0, 0));
            app_fill_letterbox_borders(p->ui_mem_dc, &p->rc_video,
                    &p->rc_video_dst, cine_br);
            DeleteObject(cine_br);

            if (!IsRectEmpty(&p->rc_video_dst)) {
                dst_w = p->rc_video_dst.right - p->rc_video_dst.left;
                dst_h = p->rc_video_dst.bottom - p->rc_video_dst.top;
                if (dst_w == d->width && dst_h == d->height) {
                    old_vid = SelectObject(p->video_mem_dc, d->bitmap);
                    BitBlt(p->ui_mem_dc, p->rc_video_dst.left, p->rc_video_dst.top,
                            dst_w, dst_h, p->video_mem_dc, 0, 0, SRCCOPY);
                    SelectObject(p->video_mem_dc, old_vid);
                } else if (app_dib_ensure(&p->scaled_dib, dst_w, dst_h)) {
                    app_scale_rgb565_dib(d, &p->scaled_dib);
                    old_vid = SelectObject(p->video_mem_dc, p->scaled_dib.bitmap);
                    BitBlt(p->ui_mem_dc, p->rc_video_dst.left, p->rc_video_dst.top,
                            dst_w, dst_h, p->video_mem_dc, 0, 0, SRCCOPY);
                    SelectObject(p->video_mem_dc, old_vid);
                } else {
                    old_vid = SelectObject(p->video_mem_dc, d->bitmap);
                    StretchBlt(p->ui_mem_dc, p->rc_video_dst.left, p->rc_video_dst.top,
                            dst_w, dst_h, p->video_mem_dc,
                            0, 0, d->width, d->height, SRCCOPY);
                    SelectObject(p->video_mem_dc, old_vid);
                }
            }
            app_draw_top_overlay(p, p->ui_mem_dc, has_info, &info);
            app_draw_bottom_overlay(p, p->ui_mem_dc, state, muted,
                    has_info, &info, pos_us);

            BitBlt(dc, 0, 0, cw, ch, p->ui_mem_dc, 0, 0, SRCCOPY);
            SelectObject(p->ui_mem_dc, old_cmp);
            p->video_bg_dirty = 0;
        }
        EnterCriticalSection(&p->lock);
        p->paint_slot = -1;
        LeaveCriticalSection(&p->lock);
        return;
    }

    /* Audio-only / loading / error stage -> single offscreen BitBlt */
    if (p->ui_mem_dc == NULL) {
        p->ui_mem_dc = CreateCompatibleDC(dc);
    }
    if (p->ui_mem_dc != NULL && app_offscreen_ensure(&p->buf_compose, dc, cw, ch)) {
        HGDIOBJ old_cmp;
        old_cmp = SelectObject(p->ui_mem_dc, p->buf_compose.bitmap);
        app_draw_audio_stage_content(p, p->ui_mem_dc, state, has_info, &info, err_copy);
        app_draw_top_overlay(p, p->ui_mem_dc, has_info, &info);
        app_draw_bottom_overlay(p, p->ui_mem_dc, state, muted,
                has_info, &info, pos_us);
        BitBlt(dc, 0, 0, cw, ch, p->ui_mem_dc, 0, 0, SRCCOPY);
        SelectObject(p->ui_mem_dc, old_cmp);
    }
}

/* ------------------------------------------------------------------------- */
/* Playback control helpers & source switching                               */
/* ------------------------------------------------------------------------- */

static void app_media_update_drag_preview(AppMediaPlayer *p, int x)
{
    int track_w;
    int rel_x;
    pm_position dur;
    pm_position next_us;

    track_w = p->rc_seek_track.right - p->rc_seek_track.left;
    if (track_w <= 0) {
        return;
    }
    rel_x = x - p->rc_seek_track.left;
    if (rel_x < 0) { rel_x = 0; }
    if (rel_x > track_w) { rel_x = track_w; }

    EnterCriticalSection(&p->lock);
    dur = p->has_info ? p->info.duration_us : 0;
    LeaveCriticalSection(&p->lock);
    if (dur > 0) {
        next_us = (dur * (pm_position)rel_x) / (pm_position)track_w;
    } else {
        next_us = 0;
    }
    if (next_us != p->drag_preview_us) {
        p->drag_preview_us = next_us;
        InvalidateRect(p->hwnd, &p->rc_ov_bot, FALSE);
        UpdateWindow(p->hwnd);
    }
}

static void app_media_commit_seek_us(AppMediaPlayer *p, pm_position target_us)
{
    EnterCriticalSection(&p->lock);
    if (p->has_info && p->info.duration_us > 0) {
        if (target_us < 0) { target_us = 0; }
        if (target_us > p->info.duration_us) { target_us = p->info.duration_us; }
        p->current_pos_us = target_us;
        p->cmd_seek_us = target_us;
        p->cmd_seek_pending = 1;
        SetEvent(p->wake_event);
    }
    LeaveCriticalSection(&p->lock);
    InvalidateRect(p->hwnd, &p->rc_ov_bot, FALSE);
}

static void app_media_seek_relative(AppMediaPlayer *p, pm_position delta_us)
{
    pm_position target;
    pm_position dur;

    EnterCriticalSection(&p->lock);
    dur = p->has_info ? p->info.duration_us : 0;
    target = p->current_pos_us + delta_us;
    if (target < 0) { target = 0; }
    if (dur > 0 && target > dur) { target = dur; }
    p->cmd_seek_us = target;
    p->cmd_seek_pending = 1;
    SetEvent(p->wake_event);
    LeaveCriticalSection(&p->lock);
}

static void app_media_toggle_pause(AppMediaPlayer *p)
{
    EnterCriticalSection(&p->lock);
    p->cmd_pause_toggle = 1;
    SetEvent(p->wake_event);
    LeaveCriticalSection(&p->lock);
}

static void app_media_toggle_mute(AppMediaPlayer *p)
{
    EnterCriticalSection(&p->lock);
    p->cmd_mute_toggle = 1;
    SetEvent(p->wake_event);
    LeaveCriticalSection(&p->lock);
}

static void app_media_adjust_volume(AppMediaPlayer *p, int delta)
{
    EnterCriticalSection(&p->lock);
    p->cmd_volume_value = p->volume + delta;
    if (p->cmd_volume_value < 0) { p->cmd_volume_value = 0; }
    if (p->cmd_volume_value > PMEDIA_VOLUME_MAX) {
        p->cmd_volume_value = PMEDIA_VOLUME_MAX;
    }
    p->cmd_volume_set = 1;
    SetEvent(p->wake_event);
    LeaveCriticalSection(&p->lock);
}

static void app_player_request_close(AppMediaPlayer *p)
{
    if (p == NULL) {
        return;
    }
    if (p->is_standalone) {
        PostMessageW(p->hwnd, WM_CLOSE, 0, 0);
    } else if (p->on_close != NULL) {
        p->on_close(p->on_close_user_data);
    }
}

static int app_player_switch_source(AppMediaPlayer *p, const char *url_or_path)
{
    if (p == NULL || url_or_path == NULL || url_or_path[0] == '\0' ||
            strlen(url_or_path) >= PHTTP_URL_MAX) {
        return 0;
    }
    app_player_stop_worker(p);

    EnterCriticalSection(&p->lock);
    p->stop_requested = 0;
    p->paused = 0;
    p->cmd_pause_toggle = 0;
    p->cmd_mute_toggle = 0;
    p->cmd_volume_set = 0;
    p->cmd_seek_pending = 0;
    p->has_info = 0;
    memset(&p->info, 0, sizeof(p->info));
    p->current_pos_us = 0;
    p->error_text[0] = '\0';
    p->has_video_frame = 0;
    p->frame_posted = 0;
    p->state = APP_MEDIA_STATE_LOADING;
    strcpy(p->source_utf8, url_or_path);
    p->is_local = app_source_is_local(url_or_path);
    app_extract_title_w(url_or_path, p->title_w, 256);
    LeaveCriticalSection(&p->lock);

    p->last_video_w = 0;
    p->last_video_h = 0;
    SetRectEmpty(&p->rc_video_dst);
    p->video_bg_dirty = 1;
    p->overlay_visible = 1;
    if (p->is_standalone && p->hwnd != NULL) {
        SetWindowTextW(p->hwnd, p->title_w[0] != L'\0' ? p->title_w : L"Positron Media");
        app_player_apply_shell_visibility(p, 0);
    }
    p->worker = CreateThread(NULL, 0, app_media_worker_proc, p, 0, NULL);
    if (p->is_standalone && p->is_local) {
        app_player_record_local_visit(url_or_path);
    }
    InvalidateRect(p->hwnd, NULL, FALSE);
    return p->worker != NULL ? 1 : 0;
}

/* ------------------------------------------------------------------------- */
/* Window procedure (shared cleanly by standalone top-level & embedded child)*/
/* ------------------------------------------------------------------------- */

static LRESULT CALLBACK app_media_player_wndproc(HWND hwnd, UINT msg,
                                                 WPARAM wparam, LPARAM lparam)
{
    AppMediaPlayer *p;

    if (msg == WM_CREATE) {
        CREATESTRUCTW *cs;
        cs = (CREATESTRUCTW *)lparam;
        SetWindowLong(hwnd, GWL_USERDATA, (LONG)cs->lpCreateParams);
        return 0;
    }
    p = (AppMediaPlayer *)GetWindowLong(hwnd, GWL_USERDATA);
    if (p == NULL) {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    switch (msg) {
    case WM_SIZE:
        app_media_compute_layout(p);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_SETTINGCHANGE:
        if (p->is_standalone) {
            app_player_apply_shell_visibility(p, 1);
        }
        return 0;
    case WM_ACTIVATE:
        if (p->is_standalone) {
            int active = (LOWORD(wparam) != WA_INACTIVE) ? 1 : 0;
            AppMediaPlayer_HandleActivate(p, active);
            if (active) {
                app_player_apply_shell_visibility(p, 0);
            }
        }
        return 0;
    case WM_HIBERNATE:
        AppMediaPlayer_HandleHibernate(p);
        return 0;
    case WM_ENTERMENULOOP:
        p->in_menu_loop = 1;
        KillTimer(hwnd, APP_MEDIA_TIMER_AUTOHIDE);
        return 0;
    case WM_EXITMENULOOP:
        p->in_menu_loop = 0;
        app_player_reset_autohide(p);
        return 0;
    case WM_COPYDATA:
        if (p->is_standalone && lparam != 0) {
            const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *)lparam;
            if (cds->dwData == APP_MEDIA_COPYDATA_OPEN &&
                    cds->lpData != NULL && cds->cbData > 1 &&
                    cds->cbData <= PHTTP_URL_MAX) {
                char buf[PHTTP_URL_MAX];
                size_t n = cds->cbData - 1;
                if (n >= sizeof(buf)) { n = sizeof(buf) - 1; }
                memcpy(buf, cds->lpData, n);
                buf[n] = '\0';
                app_player_switch_source(p, buf);
                SetForegroundWindow(hwnd);
                return 1;
            }
        }
        return 0;
    case WM_HOTKEY:
        if (p->is_standalone && HIWORD(lparam) == VK_TBACK) {
            app_player_request_close(p);
            return 0;
        }
        break;
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case APP_CMD_PLAYER_PLAY_PAUSE:
            app_media_toggle_pause(p);
            app_player_reset_autohide(p);
            return 0;
        case APP_CMD_PLAYER_FULLSCREEN:
            app_player_toggle_fullscreen(p);
            return 0;
        case APP_CMD_PLAYER_MUTE:
            app_media_toggle_mute(p);
            app_player_reset_autohide(p);
            return 0;
        case APP_CMD_PLAYER_RW:
            app_media_seek_relative(p, -10000000i64);
            app_player_reset_autohide(p);
            return 0;
        case APP_CMD_PLAYER_FF:
            app_media_seek_relative(p, 10000000i64);
            app_player_reset_autohide(p);
            return 0;
        case APP_CMD_PLAYER_INFO:
            app_player_show_media_info(p);
            return 0;
        case APP_CMD_PLAYER_CLOSE:
            app_player_request_close(p);
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc;
            dc = BeginPaint(hwnd, &ps);
            app_media_paint(p, dc, &ps.rcPaint);
            EndPaint(hwnd, &ps);
        }
        return 0;
    case APP_MEDIA_WM_FRAME:
        /* When first video frame arrives, arm the 3-second auto-hide timer! */
        if (p->overlay_visible && p->has_video_frame &&
                !p->in_menu_loop && !p->dragging_seek) {
            /* Only start timer once if not already armed: handled cleanly on state too */
            if (p->last_video_w == 0) {
                app_player_reset_autohide(p);
            }
        }
        if (!p->overlay_visible && !IsRectEmpty(&p->rc_video_dst) && !p->video_bg_dirty) {
            InvalidateRect(hwnd, &p->rc_video_dst, FALSE);
        } else {
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case APP_MEDIA_WM_STATE:
        app_player_sync_softkeys(p);
        {
            int st;
            EnterCriticalSection(&p->lock);
            st = p->state;
            LeaveCriticalSection(&p->lock);
            if (st == APP_MEDIA_STATE_PAUSED || st == APP_MEDIA_STATE_ENDED ||
                    st == APP_MEDIA_STATE_ERROR) {
                app_player_set_overlay_visible(p, 1);
            } else if (st == APP_MEDIA_STATE_PLAYING && p->has_video_frame) {
                app_player_reset_autohide(p);
            }
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_TIMER:
        if (wparam == APP_MEDIA_TIMER_UI) {
            p->ui_anim_tick++;
            if (!p->has_video_frame) {
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (p->overlay_visible && !p->dragging_seek) {
                InvalidateRect(hwnd, &p->rc_ov_bot, FALSE);
            }
            return 0;
        }
        if (wparam == APP_MEDIA_TIMER_AUTOHIDE) {
            KillTimer(hwnd, APP_MEDIA_TIMER_AUTOHIDE);
            if (p->has_video_frame && !p->in_menu_loop && !p->dragging_seek) {
                int playing;
                EnterCriticalSection(&p->lock);
                playing = (p->state == APP_MEDIA_STATE_PLAYING) ? 1 : 0;
                LeaveCriticalSection(&p->lock);
                if (playing) {
                    app_player_set_overlay_visible(p, 0);
                }
            }
            return 0;
        }
        return 0;
    case WM_LBUTTONDBLCLK:
        {
            POINT pt;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            if (p->is_standalone &&
                    (!p->overlay_visible ||
                     (!PtInRect(&p->rc_ov_top, pt) && !PtInRect(&p->rc_ov_bot, pt)))) {
                app_player_toggle_fullscreen(p);
                return 0;
            }
        }
        return 0;
    case WM_LBUTTONDOWN:
        {
            POINT pt;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            SetFocus(hwnd);
            if (p->overlay_visible || !p->has_video_frame) {
                if (PtInRect(&p->rc_btn_close, pt)) {
                    p->pressed_btn = APP_MEDIA_BTN_CLOSE;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (!IsRectEmpty(&p->rc_btn_fs) && PtInRect(&p->rc_btn_fs, pt)) {
                    p->pressed_btn = APP_MEDIA_BTN_FULLSCREEN;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (PtInRect(&p->rc_btn_play, pt)) {
                    p->pressed_btn = APP_MEDIA_BTN_PLAY;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (PtInRect(&p->rc_btn_mute, pt)) {
                    p->pressed_btn = APP_MEDIA_BTN_MUTE;
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (PtInRect(&p->rc_seek_hit, pt)) {
                    p->dragging_seek = 1;
                    KillTimer(hwnd, APP_MEDIA_TIMER_AUTOHIDE);
                    SetCapture(hwnd);
                    app_media_update_drag_preview(p, pt.x);
                    return 0;
                }
                /* Tapping inside top/bottom bar chrome keeps overlay alive */
                if (PtInRect(&p->rc_ov_top, pt) || PtInRect(&p->rc_ov_bot, pt)) {
                    app_player_reset_autohide(p);
                    return 0;
                }
                /* Tapping open video hides overlay immediately if playing */
                if (p->has_video_frame) {
                    app_player_set_overlay_visible(p, 0);
                    return 0;
                }
                /* Audio-only tap on stage toggles pause */
                app_media_toggle_pause(p);
                return 0;
            }
            /* Overlay currently hidden: tap anywhere to restore overlay! */
            app_player_set_overlay_visible(p, 1);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (p->dragging_seek) {
            p->dragging_seek = 0;
            InvalidateRect(hwnd, &p->rc_ov_bot, FALSE);
            app_player_reset_autohide(p);
        }
        if (p->pressed_btn != APP_MEDIA_BTN_NONE) {
            p->pressed_btn = APP_MEDIA_BTN_NONE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (p->dragging_seek) {
            if (wparam & MK_LBUTTON) {
                app_media_update_drag_preview(p, (short)LOWORD(lparam));
            }
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (p->dragging_seek) {
            p->dragging_seek = 0;
            ReleaseCapture();
            /* Do NOT overwrite drag_preview_us with lift-off coordinates:
             * WM6 resistive touchscreens can emit jitter on pen-up! */
            app_media_commit_seek_us(p, p->drag_preview_us);
            app_player_reset_autohide(p);
            return 0;
        }
        if (p->pressed_btn != APP_MEDIA_BTN_NONE) {
            POINT pt;
            int btn;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            btn = p->pressed_btn;
            p->pressed_btn = APP_MEDIA_BTN_NONE;
            ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            if (btn == APP_MEDIA_BTN_CLOSE && PtInRect(&p->rc_btn_close, pt)) {
                app_player_request_close(p);
            } else if (btn == APP_MEDIA_BTN_FULLSCREEN &&
                    !IsRectEmpty(&p->rc_btn_fs) && PtInRect(&p->rc_btn_fs, pt)) {
                app_player_toggle_fullscreen(p);
            } else if (btn == APP_MEDIA_BTN_PLAY && PtInRect(&p->rc_btn_play, pt)) {
                app_media_toggle_pause(p);
                app_player_reset_autohide(p);
            } else if (btn == APP_MEDIA_BTN_MUTE && PtInRect(&p->rc_btn_mute, pt)) {
                app_media_toggle_mute(p);
                app_player_reset_autohide(p);
            }
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE || wparam == VK_TBACK) {
            app_player_request_close(p);
            return 0;
        }
        if (wparam == VK_TSOFT1) {
            app_media_toggle_pause(p);
            app_player_set_overlay_visible(p, 1);
            return 0;
        }
        if (wparam == VK_TSOFT2) {
            app_player_set_overlay_visible(p, 1);
            return 0;
        }
        if (wparam == VK_SPACE || wparam == VK_RETURN) {
            app_media_toggle_pause(p);
            app_player_set_overlay_visible(p, 1);
            return 0;
        }
        if (wparam == 'F' || wparam == 'f') {
            if (p->is_standalone) {
                app_player_toggle_fullscreen(p);
            }
            return 0;
        }
        if (wparam == 'M' || wparam == 'm') {
            app_media_toggle_mute(p);
            app_player_set_overlay_visible(p, 1);
            return 0;
        }
        if (wparam == VK_LEFT || wparam == VK_RIGHT) {
            app_media_seek_relative(p,
                    wparam == VK_RIGHT ? 10000000i64 : -10000000i64);
            app_player_set_overlay_visible(p, 1);
            return 0;
        }
        if (wparam == VK_UP || wparam == VK_DOWN) {
            app_media_adjust_volume(p, wparam == VK_UP ? 6554 : -6554);
            app_player_set_overlay_visible(p, 1);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (p->is_standalone) {
            HWND browser;
            KillTimer(hwnd, APP_MEDIA_TIMER_UI);
            KillTimer(hwnd, APP_MEDIA_TIMER_AUTOHIDE);
            AppShell_FullScreen(hwnd, SHFS_SHOWTASKBAR | SHFS_SHOWSTARTICON);
            if (p->menu_bar != NULL && IsWindow(p->menu_bar)) {
                DestroyWindow(p->menu_bar);
                p->menu_bar = NULL;
            }
            DestroyWindow(hwnd);
            browser = FindWindowW(L"PositronBrowserWindow", NULL);
            if (browser != NULL && IsWindow(browser)) {
                ShowWindow(browser, SW_SHOW);
#ifdef _WIN32_WCE
                SetForegroundWindow((HWND)((ULONG_PTR)browser | 0x01UL));
#else
                SetForegroundWindow(browser);
#endif
            }
            return 0;
        }
        break;
    case WM_DESTROY:
        if (p->is_standalone) {
            PostQuitMessage(0);
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/* ------------------------------------------------------------------------- */
/* Standalone top-level player entry (independent lightweight process)       */
/* ------------------------------------------------------------------------- */

static void app_player_create_standalone_menubar(AppMediaPlayer *p)
{
    HINSTANCE res_inst;
    UINT bar_id;
    UINT menu_id;

    res_inst = (p->instance != NULL) ? p->instance : GetModuleHandle(NULL);
    bar_id = p->is_zh ? IDR_PLAYER_MENUBAR_ZH : IDR_PLAYER_MENUBAR_EN;
    menu_id = p->is_zh ? IDR_PLAYER_MENU_ZH : IDR_PLAYER_MENU_EN;
    p->menu_bar = NULL;
    p->menu_bar_is_ce5 = 0;
    p->menu_bar_h = 0;

#ifdef _WIN32_WCE
    if (AppShell_IsAygShellAvailable()) {
        SHMENUBARINFO mbi;
        RECT rc_mb;

        memset(&mbi, 0, sizeof(mbi));
        mbi.cbSize = sizeof(mbi);
        mbi.hwndParent = p->hwnd;
        mbi.nToolBarId = bar_id;
        mbi.hInstRes = res_inst;
        if (AppShell_CreateMenuBar(&mbi) && mbi.hwndMB != NULL) {
            p->menu_bar = mbi.hwndMB;
            AppShell_OverrideBackKey(p->menu_bar);
            memset(&rc_mb, 0, sizeof(rc_mb));
            GetWindowRect(p->menu_bar, &rc_mb);
            p->menu_bar_h = rc_mb.bottom - rc_mb.top;
            if (p->menu_bar_h <= 0) {
                p->menu_bar_h = app_dpi_scale(p->dpi > 0 ? p->dpi : 96, 26);
            }
            return;
        }
    }
    {
        HWND cmdbar;
        cmdbar = CommandBar_Create(res_inst, p->hwnd, 1);
        if (cmdbar != NULL) {
            if (CommandBar_InsertMenubar(cmdbar, res_inst, menu_id, 0)) {
                CommandBar_AddAdornments(cmdbar, 0, 0);
                p->menu_bar = cmdbar;
                p->menu_bar_is_ce5 = 1;
                p->menu_bar_h = CommandBar_Height(cmdbar);
            } else {
                CommandBar_Destroy(cmdbar);
            }
        }
    }
#else
    {
        HMENU hm;
        (void)bar_id;
        hm = LoadMenuW(res_inst, MAKEINTRESOURCEW(menu_id));
        if (hm != NULL) {
            SetMenu(p->hwnd, hm);
        }
    }
#endif
}

int AppMediaPlayer_RunStandalone(HINSTANCE instance,
                                 const char *url_or_path,
                                 int show_command)
{
    HANDLE mutex;
    const AppMediaApi *api;
    AppMediaPlayer *p;
    WNDCLASSW wc;
    MSG msg;
    WCHAR temp_dir[MAX_PATH];
    DWORD n;
    int sx;
    int sy;

    if (url_or_path == NULL || url_or_path[0] == '\0' ||
            strlen(url_or_path) >= PHTTP_URL_MAX) {
        return 2;
    }

    /* Separate single-instance mutex from PositronBrowserWindow so browser
     * and standalone player coexist in independent WM6 32 MB slots! */
    mutex = CreateMutexW(NULL, FALSE, APP_MEDIA_STANDALONE_MUTEX);
    if (mutex != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing;
        existing = FindWindowW(APP_MEDIA_STANDALONE_CLASS, NULL);
        if (existing != NULL) {
            COPYDATASTRUCT cds;
            DWORD_PTR sent;
            cds.dwData = APP_MEDIA_COPYDATA_OPEN;
            cds.cbData = (DWORD)(strlen(url_or_path) + 1);
            cds.lpData = (PVOID)url_or_path;
            sent = 0;
            SendMessageTimeout(existing, WM_COPYDATA, 0, (LPARAM)&cds,
                    SMTO_NORMAL, 2000, &sent);
            SetForegroundWindow(existing);
            CloseHandle(mutex);
            return 0;
        }
    }

    api = AppMediaLoader_Acquire();
    if (api == NULL) {
        MessageBoxW(NULL,
                AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN ?
                L"\x672a\x627e\x5230\x517c\x5bb9\x7684 positron_media.dll\xff0c\x65e0\x6cd5\x64ad\x653e\x5a92\x4f53\x3002" :
                L"Compatible positron_media.dll was not found.",
                L"Positron Media", MB_OK | MB_ICONERROR);
        if (mutex != NULL) { CloseHandle(mutex); }
        return 1;
    }

    if (!g_standalone_class_registered) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = app_media_player_wndproc;
        wc.hInstance = instance;
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.lpszClassName = APP_MEDIA_STANDALONE_CLASS;
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        if (RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_standalone_class_registered = 1;
        }
    }

    p = (AppMediaPlayer *)calloc(1, sizeof(*p));
    if (p == NULL) {
        AppMediaLoader_Release();
        if (mutex != NULL) { CloseHandle(mutex); }
        return 1;
    }
    p->instance = instance;
    p->api = api;
    p->is_standalone = 1;
#ifdef _WIN32_WCE
    p->is_fullscreen = 1; /* Immersive fullscreen by default on WM6 */
#else
    p->is_fullscreen = 0; /* Resizable window by default on Win32 desktop */
#endif
    p->is_zh = (AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN) ? 1 : 0;
    p->is_local = app_source_is_local(url_or_path);
    p->window_active = 1;
    p->volume = PMEDIA_VOLUME_MAX;
    p->state = APP_MEDIA_STATE_LOADING;
    p->paint_slot = -1;
    p->video_bg_dirty = 1;
    p->overlay_visible = 1;
    p->last_softkey_playing = -1;
    p->last_softkey_muted = -1;
    p->last_softkey_fs = -1;
    strcpy(p->source_utf8, url_or_path);
    app_extract_title_w(url_or_path, p->title_w, 256);

    if (!p->is_local) {
        n = GetTempPathW(MAX_PATH, temp_dir);
        if (n > 0 && n < MAX_PATH) {
            while (n > 1 && temp_dir[n - 1] == L'\\') {
                temp_dir[--n] = L'\0';
            }
            wcsncpy(p->cache_dir, temp_dir, MAX_PATH - 1);
            p->cache_dir[MAX_PATH - 1] = L'\0';
        }
    }

    InitializeCriticalSection(&p->lock);
    p->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (p->wake_event == NULL) {
        DeleteCriticalSection(&p->lock);
        free(p);
        AppMediaLoader_Release();
        if (mutex != NULL) { CloseHandle(mutex); }
        return 1;
    }

    sx = GetSystemMetrics(SM_CXSCREEN);
    sy = GetSystemMetrics(SM_CYSCREEN);
#ifdef _WIN32_WCE
    p->hwnd = CreateWindowExW(0, APP_MEDIA_STANDALONE_CLASS,
            p->title_w[0] != L'\0' ? p->title_w : L"Positron Media",
            WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
            0, 0, sx, sy,
            NULL, NULL, instance, p);
#else
    (void)sx; (void)sy;
    p->hwnd = CreateWindowExW(0, APP_MEDIA_STANDALONE_CLASS,
            p->title_w[0] != L'\0' ? p->title_w : L"Positron Media",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
            CW_USEDEFAULT, CW_USEDEFAULT, 640, 420,
            NULL, NULL, instance, p);
#endif
    if (p->hwnd == NULL) {
        CloseHandle(p->wake_event);
        DeleteCriticalSection(&p->lock);
        free(p);
        AppMediaLoader_Release();
        if (mutex != NULL) { CloseHandle(mutex); }
        return 1;
    }

    app_media_compute_layout(p);
    app_player_create_standalone_menubar(p);
    ShowWindow(p->hwnd, show_command != 0 ? show_command : SW_SHOW);
    SetForegroundWindow(p->hwnd);
    app_player_apply_shell_visibility(p, 1);
    app_player_sync_softkeys(p);
    UpdateWindow(p->hwnd);
    SetTimer(p->hwnd, APP_MEDIA_TIMER_UI, 250, NULL);

    p->worker = CreateThread(NULL, 0, app_media_worker_proc, p, 0, NULL);
    if (p->is_local) {
        app_player_record_local_visit(url_or_path);
    }
    if (p->worker != NULL) {
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    /* Clean shutdown */
    app_player_stop_worker(p);
    if (p->hwnd != NULL && IsWindow(p->hwnd)) {
        KillTimer(p->hwnd, APP_MEDIA_TIMER_UI);
        KillTimer(p->hwnd, APP_MEDIA_TIMER_AUTOHIDE);
        AppShell_FullScreen(p->hwnd, SHFS_SHOWTASKBAR | SHFS_SHOWSTARTICON);
        DestroyWindow(p->hwnd);
    }
    p->hwnd = NULL;
    if (p->menu_bar != NULL && IsWindow(p->menu_bar)) {
        DestroyWindow(p->menu_bar);
        p->menu_bar = NULL;
    }
    app_media_free_gdi(p);
    app_dib_free(&p->dib[0]);
    app_dib_free(&p->dib[1]);
    app_dib_free(&p->dib[2]);
    CloseHandle(p->wake_event);
    DeleteCriticalSection(&p->lock);
    free(p);
    AppMediaLoader_Release();
    AppShell_Shutdown();
    if (mutex != NULL) {
        CloseHandle(mutex);
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Embedded child view (for inline page slots in app_page_media.c)           */
/* ------------------------------------------------------------------------- */

AppMediaPlayer *AppMediaPlayer_Open(HINSTANCE instance,
                                    HWND parent_hwnd,
                                    const RECT *rect,
                                    const char *url_or_path,
                                    int is_local,
                                    const WCHAR *cache_dir,
                                    AppMediaCloseCallback on_close,
                                    void *on_close_user_data)
{
    const AppMediaApi *api;
    AppMediaPlayer *p;
    WNDCLASSW wc;

    if (parent_hwnd == NULL || rect == NULL ||
            url_or_path == NULL || url_or_path[0] == '\0' ||
            strlen(url_or_path) >= PHTTP_URL_MAX) {
        return NULL;
    }
    api = AppMediaLoader_Acquire();
    if (api == NULL) {
        return NULL;
    }

    if (!g_child_class_registered) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = app_media_player_wndproc;
        wc.hInstance = instance;
        wc.lpszClassName = APP_MEDIA_CHILD_CLASS;
        wc.style = CS_HREDRAW | CS_VREDRAW;
        if (RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_child_class_registered = 1;
        }
    }

    p = (AppMediaPlayer *)calloc(1, sizeof(*p));
    if (p == NULL) {
        AppMediaLoader_Release();
        return NULL;
    }
    p->instance = instance;
    p->parent = parent_hwnd;
    p->api = api;
    p->on_close = on_close;
    p->on_close_user_data = on_close_user_data;
    p->is_standalone = 0;
    p->is_fullscreen = 0;
    p->is_zh = (AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN) ? 1 : 0;
    p->is_local = is_local ? 1 : 0;
    p->window_active = 1;
    p->volume = PMEDIA_VOLUME_MAX;
    p->state = APP_MEDIA_STATE_LOADING;
    p->paint_slot = -1;
    p->video_bg_dirty = 1;
    p->overlay_visible = 1;
    strcpy(p->source_utf8, url_or_path);
    app_extract_title_w(url_or_path, p->title_w, 256);
    if (cache_dir != NULL && cache_dir[0] != L'\0') {
        wcsncpy(p->cache_dir, cache_dir, MAX_PATH - 1);
        p->cache_dir[MAX_PATH - 1] = L'\0';
    }
    InitializeCriticalSection(&p->lock);
    p->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (p->wake_event == NULL) {
        DeleteCriticalSection(&p->lock);
        free(p);
        AppMediaLoader_Release();
        return NULL;
    }

    p->hwnd = CreateWindowExW(0, APP_MEDIA_CHILD_CLASS, L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP,
            rect->left, rect->top,
            rect->right - rect->left, rect->bottom - rect->top,
            parent_hwnd, NULL, instance, p);
    if (p->hwnd == NULL) {
        CloseHandle(p->wake_event);
        DeleteCriticalSection(&p->lock);
        free(p);
        AppMediaLoader_Release();
        return NULL;
    }

    app_media_compute_layout(p);
    SetWindowPos(p->hwnd, HWND_TOP, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetTimer(p->hwnd, APP_MEDIA_TIMER_UI, 250, NULL);

    p->worker = CreateThread(NULL, 0, app_media_worker_proc, p, 0, NULL);
    if (p->worker == NULL) {
        AppMediaPlayer_Close(p);
        return NULL;
    }
    return p;
}

void AppMediaPlayer_SetBounds(AppMediaPlayer *player, const RECT *rect)
{
    if (player == NULL || player->hwnd == NULL || rect == NULL) {
        return;
    }
    MoveWindow(player->hwnd, rect->left, rect->top,
            rect->right - rect->left, rect->bottom - rect->top, TRUE);
    app_media_compute_layout(player);
}

int AppMediaPlayer_IsVisible(const AppMediaPlayer *player)
{
    return (player != NULL && player->hwnd != NULL && IsWindowVisible(player->hwnd)) ? 1 : 0;
}

HWND AppMediaPlayer_Hwnd(const AppMediaPlayer *player)
{
    return player != NULL ? player->hwnd : NULL;
}

void AppMediaPlayer_Pause(AppMediaPlayer *player)
{
    if (player == NULL) {
        return;
    }
    EnterCriticalSection(&player->lock);
    if (!player->paused && player->state == APP_MEDIA_STATE_PLAYING) {
        player->cmd_pause_toggle = 1;
        SetEvent(player->wake_event);
    }
    LeaveCriticalSection(&player->lock);
}

void AppMediaPlayer_HandleHibernate(AppMediaPlayer *player)
{
    if (player == NULL) {
        AppMediaLoader_UnloadIfIdle();
        return;
    }
    AppMediaPlayer_Pause(player);
}

void AppMediaPlayer_HandleActivate(AppMediaPlayer *player, int active)
{
    if (player == NULL) {
        return;
    }
    EnterCriticalSection(&player->lock);
    player->window_active = active ? 1 : 0;
    LeaveCriticalSection(&player->lock);
    if (!active) {
        AppMediaPower_KeepAwake(0);
    }
}

void AppMediaPlayer_Close(AppMediaPlayer *player)
{
    if (player == NULL) {
        return;
    }
    app_player_stop_worker(player);
    if (player->hwnd != NULL) {
        KillTimer(player->hwnd, APP_MEDIA_TIMER_UI);
        KillTimer(player->hwnd, APP_MEDIA_TIMER_AUTOHIDE);
        DestroyWindow(player->hwnd);
        player->hwnd = NULL;
    }
    app_media_free_gdi(player);
    app_dib_free(&player->dib[0]);
    app_dib_free(&player->dib[1]);
    app_dib_free(&player->dib[2]);
    CloseHandle(player->wake_event);
    DeleteCriticalSection(&player->lock);
    free(player);
    AppMediaLoader_Release();
}
