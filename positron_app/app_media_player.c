/*
 * app_media_player.c - Built-in native media player view for positron.exe.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "app_media_player.h"
#include "app_media_loader.h"
#include "app_media_source.h"
#include "../positron_http/positron_http.h"

#define APP_MEDIA_CLASS_NAME L"PositronMediaPlayerView"
#define APP_MEDIA_WM_FRAME   (WM_APP + 60)
#define APP_MEDIA_WM_STATE   (WM_APP + 61)
#define APP_MEDIA_TIMER_UI   41

enum {
    APP_MEDIA_STATE_LOADING = 0,
    APP_MEDIA_STATE_PLAYING = 1,
    APP_MEDIA_STATE_PAUSED  = 2,
    APP_MEDIA_STATE_ENDED   = 3,
    APP_MEDIA_STATE_ERROR   = 4
};

typedef struct AppRgb565Dib {
    HBITMAP bitmap;
    unsigned short *pixels;
    int width;
    int height;
    int stride_pixels;
} AppRgb565Dib;

struct AppMediaPlayer {
    HINSTANCE instance;
    HWND parent;
    HWND hwnd;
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

    /* Double-buffered RGB565 DIBSections (guarded by lock during swap/paint) */
    AppRgb565Dib dib[2];
    int front_slot;
    int has_video_frame;
    int frame_posted;

    /* Cached UI control rects (UI thread only) */
    RECT rc_video;
    RECT rc_bar;
    RECT rc_btn_play;
    RECT rc_seek;
    RECT rc_btn_mute;
    RECT rc_btn_close;
    int dragging_seek;
};

static int g_media_class_registered = 0;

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

    if (width <= 0 || height <= 0 || width > 640 || height > 480) {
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

static int app_media_video_cb(void *context, const pm_video_frame *frame)
{
    AppMediaPlayer *p;
    int back;
    int post;

    p = (AppMediaPlayer *)context;
    if (p == NULL || frame == NULL || p->stop_requested) {
        return PMEDIA_CALLBACK_STOP;
    }

    EnterCriticalSection(&p->lock);
    back = 1 - p->front_slot;
    if (app_dib_ensure(&p->dib[back], frame->width, frame->height)) {
        if (p->api->pm_convert_video_rgb565(frame, p->dib[back].pixels,
                p->dib[back].stride_pixels) == PMEDIA_OK) {
            p->front_slot = back;
            p->has_video_frame = 1;
            if (frame->pts_us >= 0) {
                p->current_pos_us = frame->pts_us;
            }
            post = !p->frame_posted;
            if (post) {
                p->frame_posted = 1;
            }
        } else {
            post = 0;
        }
    } else {
        post = 0;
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
        if (!p->info.has_video) {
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

    p = (AppMediaPlayer *)param;
    src = NULL;
    session = NULL;
    using_waveout = 0;

    if (p->is_local) {
        const char *path_utf8;
        path_utf8 = p->source_utf8;
        if (strncmp(path_utf8, "file:///", 8) == 0) {
            path_utf8 += 8;
        } else if (strncmp(path_utf8, "file://", 7) == 0) {
            path_utf8 += 7;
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
        /* Fallback without WaveOut (e.g. video-only or no audio device). */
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
                /* Replay from 0 on Play after EOF. */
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

        /* P3A anti-sleep while actively playing video in foreground. */
        AppMediaPower_KeepAwake(win_active && p->has_info && p->info.has_video);

        clk_us = (pm_position)((DWORD)(GetTickCount() - base_tick) - paused_accum_ms) * 1000i64;
        rc = p->api->pm_pump(session, clk_us, 0);

        if (using_waveout) {
            pm_position hw_us;
            hw_us = 0;
            if (p->api->pm_get_playback_clock_us(session, &hw_us) == PMEDIA_OK && hw_us >= 0) {
                EnterCriticalSection(&p->lock);
                p->current_pos_us = hw_us;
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

        wait_ms = 0;
        memset(&stats, 0, sizeof(stats));
        stats.size = sizeof(stats);
        if (p->api->pm_get_sync_stats(session, &stats) == PMEDIA_OK &&
                stats.suggested_wait_ms > 0) {
            wait_ms = stats.suggested_wait_ms;
            if (wait_ms > 25) { wait_ms = 25; }
        } else if (rc == PMEDIA_WOULD_BLOCK) {
            wait_ms = 12;
        }
        if (wait_ms > 0) {
            WaitForSingleObject(p->wake_event, (DWORD)wait_ms);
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

static void app_media_compute_layout(AppMediaPlayer *p)
{
    RECT rc;
    int w;
    int h;
    int bar_h;
    int btn_w;
    int pad;

    if (p == NULL || p->hwnd == NULL) {
        return;
    }
    GetClientRect(p->hwnd, &rc);
    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
    bar_h = h >= 320 ? 44 : 36;
    if (bar_h > h / 2) { bar_h = h / 2; }
    pad = 4;
    btn_w = w >= 320 ? 52 : 40;

    p->rc_video.left = 0;
    p->rc_video.top = 0;
    p->rc_video.right = w;
    p->rc_video.bottom = h - bar_h;

    p->rc_bar.left = 0;
    p->rc_bar.top = h - bar_h;
    p->rc_bar.right = w;
    p->rc_bar.bottom = h;

    p->rc_btn_play.left = pad;
    p->rc_btn_play.top = p->rc_bar.top + pad;
    p->rc_btn_play.right = p->rc_btn_play.left + btn_w;
    p->rc_btn_play.bottom = p->rc_bar.bottom - pad;

    p->rc_btn_close.right = w - pad;
    p->rc_btn_close.left = p->rc_btn_close.right - btn_w;
    p->rc_btn_close.top = p->rc_bar.top + pad;
    p->rc_btn_close.bottom = p->rc_bar.bottom - pad;

    p->rc_btn_mute.right = p->rc_btn_close.left - pad;
    p->rc_btn_mute.left = p->rc_btn_mute.right - btn_w;
    p->rc_btn_mute.top = p->rc_bar.top + pad;
    p->rc_btn_mute.bottom = p->rc_bar.bottom - pad;

    p->rc_seek.left = p->rc_btn_play.right + pad * 2;
    p->rc_seek.right = p->rc_btn_mute.left - pad * 2;
    if (p->rc_seek.right < p->rc_seek.left) {
        p->rc_seek.right = p->rc_seek.left;
    }
    p->rc_seek.top = p->rc_bar.top + pad;
    p->rc_seek.bottom = p->rc_bar.bottom - pad;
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

static void app_draw_button(HDC dc, const RECT *rc, const WCHAR *label,
                            int active)
{
    HBRUSH br;
    HPEN pen;
    HGDIOBJ old_pen;
    HGDIOBJ old_br;

    br = CreateSolidBrush(active ? RGB(56, 118, 210) : RGB(58, 62, 70));
    pen = CreatePen(PS_SOLID, 1, RGB(110, 118, 130));
    old_br = SelectObject(dc, br);
    old_pen = SelectObject(dc, pen);
    Rectangle(dc, rc->left, rc->top, rc->right, rc->bottom);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(242, 245, 250));
    DrawTextW(dc, label, -1, (RECT *)rc,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void app_media_paint(AppMediaPlayer *p, HDC dc)
{
    HBRUSH black_br;
    HBRUSH bar_br;
    HBRUSH track_br;
    HBRUSH fill_br;
    RECT track_rc;
    RECT fill_rc;
    RECT time_rc;
    WCHAR cur_w[24];
    WCHAR dur_w[24];
    WCHAR label_w[96];
    int state;
    int muted;
    int has_video;
    int has_info;
    pm_stream_info info;
    pm_position pos_us;
    char err_copy[256];
    HFONT font;
    HGDIOBJ old_font;

    black_br = CreateSolidBrush(RGB(14, 16, 20));
    bar_br = CreateSolidBrush(RGB(30, 34, 40));
    font = (HFONT)GetStockObject(SYSTEM_FONT);
    old_font = SelectObject(dc, font);

    EnterCriticalSection(&p->lock);
    state = p->state;
    muted = p->muted;
    has_video = p->has_video_frame;
    has_info = p->has_info;
    info = p->info;
    pos_us = p->current_pos_us;
    strcpy(err_copy, p->error_text);

    FillRect(dc, &p->rc_video, black_br);
    if (has_video && p->dib[p->front_slot].bitmap != NULL) {
        AppRgb565Dib *d;
        HDC mem_dc;
        HGDIOBJ old_bmp;
        int vw;
        int vh;
        int dst_w;
        int dst_h;
        int dst_x;
        int dst_y;

        d = &p->dib[p->front_slot];
        vw = p->rc_video.right - p->rc_video.left;
        vh = p->rc_video.bottom - p->rc_video.top;
        if (vw > 0 && vh > 0 && d->width > 0 && d->height > 0) {
            if (d->width * vh >= d->height * vw) {
                dst_w = vw;
                dst_h = (d->height * vw) / d->width;
            } else {
                dst_h = vh;
                dst_w = (d->width * vh) / d->height;
            }
            dst_x = p->rc_video.left + (vw - dst_w) / 2;
            dst_y = p->rc_video.top + (vh - dst_h) / 2;
            mem_dc = CreateCompatibleDC(dc);
            if (mem_dc != NULL) {
                old_bmp = SelectObject(mem_dc, d->bitmap);
                if (dst_w == d->width && dst_h == d->height) {
                    BitBlt(dc, dst_x, dst_y, dst_w, dst_h, mem_dc, 0, 0, SRCCOPY);
                } else {
                    StretchBlt(dc, dst_x, dst_y, dst_w, dst_h, mem_dc,
                            0, 0, d->width, d->height, SRCCOPY);
                }
                SelectObject(mem_dc, old_bmp);
                DeleteDC(mem_dc);
            }
        }
    }
    p->frame_posted = 0;
    LeaveCriticalSection(&p->lock);

    if (!has_video) {
        RECT text_rc;
        WCHAR sub_w[256];
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(236, 240, 246));
        text_rc = p->rc_video;
        text_rc.top += 16;
        text_rc.left += 12;
        text_rc.right -= 12;
        DrawTextW(dc, p->title_w, -1, &text_rc,
                DT_CENTER | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        text_rc.top += 28;
        if (state == APP_MEDIA_STATE_ERROR) {
            WCHAR err_w[256];
            SetTextColor(dc, RGB(255, 130, 120));
            if (MultiByteToWideChar(CP_UTF8, 0, err_copy, -1, err_w, 256) == 0) {
                wcscpy(err_w, L"Media playback error");
            }
            DrawTextW(dc, err_w, -1, &text_rc, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        } else if (state == APP_MEDIA_STATE_LOADING) {
            SetTextColor(dc, RGB(170, 182, 198));
            DrawTextW(dc, L"Loading media...", -1, &text_rc,
                    DT_CENTER | DT_TOP | DT_SINGLELINE);
        } else if (has_info) {
            SetTextColor(dc, RGB(170, 192, 220));
            _snwprintf(sub_w, 255, L"%s  |  %d Hz %d ch",
                    state == APP_MEDIA_STATE_PAUSED ? L"Paused" :
                    state == APP_MEDIA_STATE_ENDED ? L"Ended" : L"Playing",
                    info.sample_rate, info.channels);
            sub_w[255] = L'\0';
            DrawTextW(dc, sub_w, -1, &text_rc, DT_CENTER | DT_TOP | DT_SINGLELINE);
        }
    }

    /* Bottom control bar */
    FillRect(dc, &p->rc_bar, bar_br);
    app_draw_button(dc, &p->rc_btn_play,
            state == APP_MEDIA_STATE_PLAYING ? L"||" : L">",
            state == APP_MEDIA_STATE_PLAYING);
    app_draw_button(dc, &p->rc_btn_mute, muted ? L"Mute" : L"Vol", muted);
    app_draw_button(dc, &p->rc_btn_close, L"X", 0);

    if (p->rc_seek.right - p->rc_seek.left > 24) {
        int mid_y;
        int track_w;
        int fill_w;

        mid_y = (p->rc_seek.top + p->rc_seek.bottom) / 2 - 4;
        track_rc.left = p->rc_seek.left;
        track_rc.right = p->rc_seek.right;
        track_rc.top = mid_y - 3;
        track_rc.bottom = mid_y + 4;
        track_br = CreateSolidBrush(RGB(68, 74, 84));
        FillRect(dc, &track_rc, track_br);
        DeleteObject(track_br);

        track_w = track_rc.right - track_rc.left;
        fill_w = 0;
        if (has_info && info.duration_us > 0 && pos_us > 0) {
            pm_position scaled;
            scaled = (pos_us * (pm_position)track_w) / info.duration_us;
            if (scaled < 0) { scaled = 0; }
            if (scaled > track_w) { scaled = track_w; }
            fill_w = (int)scaled;
        }
        if (fill_w > 0) {
            fill_rc = track_rc;
            fill_rc.right = fill_rc.left + fill_w;
            fill_br = CreateSolidBrush(RGB(74, 154, 248));
            FillRect(dc, &fill_rc, fill_br);
            DeleteObject(fill_br);
        }

        app_format_time_w(pos_us, cur_w, 24);
        if (has_info && info.duration_us > 0) {
            app_format_time_w(info.duration_us, dur_w, 24);
            _snwprintf(label_w, 95, L"%s / %s", cur_w, dur_w);
        } else {
            _snwprintf(label_w, 95, L"%s", cur_w);
        }
        label_w[95] = L'\0';
        time_rc = p->rc_seek;
        time_rc.top = track_rc.bottom + 1;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(205, 212, 222));
        DrawTextW(dc, label_w, -1, &time_rc,
                DT_CENTER | DT_TOP | DT_SINGLELINE);
    }

    SelectObject(dc, old_font);
    DeleteObject(black_br);
    DeleteObject(bar_br);
}

static void app_media_seek_from_x(AppMediaPlayer *p, int x)
{
    int track_w;
    int rel_x;
    pm_position dur;

    track_w = p->rc_seek.right - p->rc_seek.left;
    if (track_w <= 0) {
        return;
    }
    rel_x = x - p->rc_seek.left;
    if (rel_x < 0) { rel_x = 0; }
    if (rel_x > track_w) { rel_x = track_w; }

    EnterCriticalSection(&p->lock);
    dur = p->has_info ? p->info.duration_us : 0;
    if (dur > 0) {
        p->cmd_seek_us = (dur * (pm_position)rel_x) / (pm_position)track_w;
        p->cmd_seek_pending = 1;
        SetEvent(p->wake_event);
    }
    LeaveCriticalSection(&p->lock);
}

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
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc;
            dc = BeginPaint(hwnd, &ps);
            app_media_paint(p, dc);
            EndPaint(hwnd, &ps);
        }
        return 0;
    case APP_MEDIA_WM_FRAME:
        InvalidateRect(hwnd, &p->rc_video, FALSE);
        return 0;
    case APP_MEDIA_WM_STATE:
    case WM_TIMER:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        {
            POINT pt;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            SetFocus(hwnd);
            if (PtInRect(&p->rc_btn_close, pt)) {
                if (p->on_close != NULL) {
                    p->on_close(p->on_close_user_data);
                }
                return 0;
            }
            if (PtInRect(&p->rc_btn_play, pt) || PtInRect(&p->rc_video, pt)) {
                EnterCriticalSection(&p->lock);
                p->cmd_pause_toggle = 1;
                SetEvent(p->wake_event);
                LeaveCriticalSection(&p->lock);
                return 0;
            }
            if (PtInRect(&p->rc_btn_mute, pt)) {
                EnterCriticalSection(&p->lock);
                p->cmd_mute_toggle = 1;
                SetEvent(p->wake_event);
                LeaveCriticalSection(&p->lock);
                return 0;
            }
            if (PtInRect(&p->rc_seek, pt)) {
                p->dragging_seek = 1;
                SetCapture(hwnd);
                app_media_seek_from_x(p, pt.x);
                return 0;
            }
        }
        return 0;
    case WM_MOUSEMOVE:
        if (p->dragging_seek) {
            app_media_seek_from_x(p, (short)LOWORD(lparam));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (p->dragging_seek) {
            p->dragging_seek = 0;
            ReleaseCapture();
            app_media_seek_from_x(p, (short)LOWORD(lparam));
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE) {
            if (p->on_close != NULL) {
                p->on_close(p->on_close_user_data);
            }
            return 0;
        }
        if (wparam == VK_SPACE || wparam == VK_RETURN) {
            EnterCriticalSection(&p->lock);
            p->cmd_pause_toggle = 1;
            SetEvent(p->wake_event);
            LeaveCriticalSection(&p->lock);
            return 0;
        }
        if (wparam == 'M' || wparam == 'm') {
            EnterCriticalSection(&p->lock);
            p->cmd_mute_toggle = 1;
            SetEvent(p->wake_event);
            LeaveCriticalSection(&p->lock);
            return 0;
        }
        if (wparam == VK_LEFT || wparam == VK_RIGHT) {
            EnterCriticalSection(&p->lock);
            p->cmd_seek_us = p->current_pos_us +
                    (wparam == VK_RIGHT ? 10000000i64 : -10000000i64);
            if (p->cmd_seek_us < 0) { p->cmd_seek_us = 0; }
            p->cmd_seek_pending = 1;
            SetEvent(p->wake_event);
            LeaveCriticalSection(&p->lock);
            return 0;
        }
        if (wparam == VK_UP || wparam == VK_DOWN) {
            EnterCriticalSection(&p->lock);
            p->cmd_volume_value = p->volume + (wparam == VK_UP ? 6554 : -6554);
            if (p->cmd_volume_value < 0) { p->cmd_volume_value = 0; }
            if (p->cmd_volume_value > PMEDIA_VOLUME_MAX) {
                p->cmd_volume_value = PMEDIA_VOLUME_MAX;
            }
            p->cmd_volume_set = 1;
            SetEvent(p->wake_event);
            LeaveCriticalSection(&p->lock);
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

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

    if (!g_media_class_registered) {
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = app_media_player_wndproc;
        wc.hInstance = instance;
        wc.lpszClassName = APP_MEDIA_CLASS_NAME;
        wc.style = CS_HREDRAW | CS_VREDRAW;
        if (RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_media_class_registered = 1;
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
    p->is_local = is_local ? 1 : 0;
    p->window_active = 1;
    p->volume = PMEDIA_VOLUME_MAX;
    p->state = APP_MEDIA_STATE_LOADING;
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

    p->hwnd = CreateWindowExW(0, APP_MEDIA_CLASS_NAME, L"",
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
    EnterCriticalSection(&player->lock);
    player->stop_requested = 1;
    if (player->source != NULL) {
        AppMediaSource_Cancel(player->source);
    }
    SetEvent(player->wake_event);
    LeaveCriticalSection(&player->lock);

    if (player->worker != NULL) {
        WaitForSingleObject(player->worker, 10000);
        CloseHandle(player->worker);
        player->worker = NULL;
    }
    if (player->hwnd != NULL) {
        KillTimer(player->hwnd, APP_MEDIA_TIMER_UI);
        DestroyWindow(player->hwnd);
        player->hwnd = NULL;
    }
    app_dib_free(&player->dib[0]);
    app_dib_free(&player->dib[1]);
    CloseHandle(player->wake_event);
    DeleteCriticalSection(&player->lock);
    free(player);
    AppMediaLoader_Release();
}
