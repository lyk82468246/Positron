/*
 * app_page_media.c - Private host adapter for HTML5 <audio>/<video> elements.
 *
 * - <audio>: lightweight audio-only in-page streaming player (WaveOut sink,
 *   no child HWND, no video buffers, inline GDI play/pause/seek/mute bar).
 * - <video>: inline GDI poster card with centered play badge; tapping or JS
 *   play() invokes the host callback to launch the standalone player process.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_page_media.h"
#include "app_media_loader.h"
#include "app_media_source.h"
#include "app_url_router.h"
#include "../positron_http/positron_http.h"

#define APP_PM_STATE_IDLE     0
#define APP_PM_STATE_OPENING  1
#define APP_PM_STATE_PLAYING  2
#define APP_PM_STATE_PAUSED   3
#define APP_PM_STATE_ENDED    4
#define APP_PM_STATE_ERROR    5

typedef struct AppPageMediaSlot {
    int used;
    PCoreMediaElementInfo info;
    char resolved_url[PHTTP_URL_MAX];

    /* Lightweight audio-only worker state (used only for <audio>). */
    CRITICAL_SECTION lock;
    int lock_ready;
    HANDLE worker;
    LONG stop_req;
    AppMediaSource *source; /* protected by lock for cross-thread cancel */
    int state;
    int paused;
    int ended;
    int muted;
    int loop;
    double volume;
    pm_position current_us;
    pm_position duration_us;
    int seekable;

    /* Pending commands from UI/JS thread to worker thread. */
    int cmd_pause;
    int cmd_resume;
    int cmd_seek_pending;
    pm_position cmd_seek_us;
    int cmd_mute_dirty;
    int cmd_volume_dirty;
    int dirty_ui;
} AppPageMediaSlot;

struct AppPageMedia {
    HWND page_window;
    HINSTANCE instance;
    AppPageMediaLaunchVideoFn on_launch_video;
    void *launch_pw;
    HANDLE script_session;
    char base_url[PHTTP_URL_MAX];
    int scroll_x;
    int scroll_y;
    unsigned int count;
    AppPageMediaSlot slots[PCORE_MEDIA_ELEMENT_MAX];
};

static int app_pm_scale(int px, int dpi)
{
    int d;
    d = (dpi >= 96) ? dpi : 96;
    return (px * d + 48) / 96;
}

static void app_pm_slot_rect(const AppPageMedia *ctx,
                             const AppPageMediaSlot *slot, RECT *out)
{
    out->left = slot->info.x - ctx->scroll_x;
    out->top = slot->info.y - ctx->scroll_y;
    out->right = out->left + (slot->info.w > 0 ? slot->info.w : 0);
    out->bottom = out->top + (slot->info.h > 0 ? slot->info.h : 0);
}

static void app_pm_invalidate_slot(const AppPageMedia *ctx,
                                   const AppPageMediaSlot *slot)
{
    RECT rc;

    if (ctx == NULL || ctx->page_window == NULL || !IsWindow(ctx->page_window) ||
            slot == NULL || !slot->used || slot->info.w <= 0 || slot->info.h <= 0) {
        return;
    }
    app_pm_slot_rect(ctx, slot, &rc);
    InvalidateRect(ctx->page_window, &rc, FALSE);
}

static AppPageMediaSlot *app_pm_find_by_id(AppPageMedia *ctx, const char *id)
{
    unsigned int i;

    if (ctx == NULL || id == NULL || id[0] == '\0') {
        return NULL;
    }
    for (i = 0; i < ctx->count; i++) {
        if (ctx->slots[i].used && strcmp(ctx->slots[i].info.id, id) == 0) {
            return &ctx->slots[i];
        }
    }
    return NULL;
}

static int app_pm_resolve_src(const AppPageMedia *ctx, const char *raw,
                              char *out_url, int cap)
{
    if (raw == NULL || raw[0] == '\0') {
        out_url[0] = '\0';
        return 0;
    }
    /* Strict remote isolation: network pages only resolve http(s):// references. */
    if (AppUrlRouter_ResolveNetworkReference(ctx->base_url, raw, out_url, cap) == 0) {
        return 1;
    }
    /* Allow local file:/// media ONLY when the base document itself is file://. */
    if (AppUrlRouter_ClassifyScheme(ctx->base_url) == APP_URL_SCHEME_FILE &&
            AppUrlRouter_LooksLikeLocalPathOrFileUrl(raw) &&
            AppUrlRouter_NormalizeFileUrl(raw, out_url, cap) == 0) {
        return 1;
    }
    out_url[0] = '\0';
    return 0;
}

static void app_pm_stop_audio(AppPageMediaSlot *slot)
{
    HANDLE worker;

    if (slot == NULL || !slot->lock_ready) {
        return;
    }
    InterlockedExchange(&slot->stop_req, 1);
    EnterCriticalSection(&slot->lock);
    if (slot->source != NULL) {
        AppMediaSource_Cancel(slot->source);
    }
    worker = slot->worker;
    slot->worker = NULL;
    LeaveCriticalSection(&slot->lock);

    if (worker != NULL) {
        WaitForSingleObject(worker, 5000);
        CloseHandle(worker);
    }

    EnterCriticalSection(&slot->lock);
    slot->state = APP_PM_STATE_IDLE;
    slot->paused = 1;
    slot->ended = 0;
    slot->cmd_pause = 0;
    slot->cmd_resume = 0;
    slot->cmd_seek_pending = 0;
    slot->dirty_ui = 1;
    LeaveCriticalSection(&slot->lock);
}

static void app_pm_enforce_audio_quota(AppPageMedia *ctx,
                                       AppPageMediaSlot *exclude)
{
    unsigned int i;
    int active;

    active = 0;
    for (i = 0; i < ctx->count; i++) {
        if (&ctx->slots[i] == exclude || !ctx->slots[i].used ||
                ctx->slots[i].info.kind != PCORE_MEDIA_KIND_AUDIO ||
                ctx->slots[i].worker == NULL) {
            continue;
        }
        active++;
        if (active >= APP_PAGE_MEDIA_MAX_ACTIVE_AUDIO) {
            app_pm_stop_audio(&ctx->slots[i]);
            app_pm_invalidate_slot(ctx, &ctx->slots[i]);
        }
    }
}

static DWORD WINAPI app_pm_audio_worker(LPVOID param)
{
    AppPageMediaSlot *slot;
    const AppMediaApi *api;
    AppMediaSource *src;
    pm_source_callbacks src_cbs;
    pm_open_options opts;
    pm_output_callbacks out_cbs;
    pm_session session;
    pm_stream_info info;
    pm_capabilities caps;
    char url[PHTTP_URL_MAX];
    int rc;
    int is_paused;
    int initial_muted;
    int initial_vol;
    int loop_flag;

    slot = (AppPageMediaSlot *)param;
    api = NULL;
    src = NULL;
    session = NULL;

    EnterCriticalSection(&slot->lock);
    strncpy(url, slot->resolved_url, sizeof(url) - 1);
    url[sizeof(url) - 1] = '\0';
    initial_muted = slot->muted;
    initial_vol = (int)(slot->volume * (double)PMEDIA_VOLUME_MAX + 0.5);
    if (initial_vol < 0) initial_vol = 0;
    if (initial_vol > PMEDIA_VOLUME_MAX) initial_vol = PMEDIA_VOLUME_MAX;
    loop_flag = slot->loop;
    slot->state = APP_PM_STATE_OPENING;
    slot->dirty_ui = 1;
    LeaveCriticalSection(&slot->lock);

    api = AppMediaLoader_Acquire();
    if (api == NULL) {
        goto fail;
    }
    if (InterlockedCompareExchange(&slot->stop_req, 0, 0) != 0) {
        goto cleanup;
    }

    if (AppUrlRouter_ClassifyScheme(url) == APP_URL_SCHEME_FILE) {
        char local_utf8[PHTTP_URL_MAX];
        WCHAR wide_path[MAX_PATH];
        if (AppUrlRouter_FileUrlToLocalPath(url, local_utf8, sizeof(local_utf8)) == 0 &&
                MultiByteToWideChar(CP_UTF8, 0, local_utf8, -1, wide_path, MAX_PATH) > 0) {
            src = AppMediaSource_OpenFile(wide_path);
        }
    } else {
        src = AppMediaSource_OpenHttp(url, NULL, 30000);
    }
    if (src == NULL) {
        goto fail;
    }

    EnterCriticalSection(&slot->lock);
    slot->source = src;
    LeaveCriticalSection(&slot->lock);

    if (InterlockedCompareExchange(&slot->stop_req, 0, 0) != 0) {
        goto cleanup;
    }
    if (AppMediaSource_GetCallbacks(src, &src_cbs) != 0) {
        goto fail;
    }

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT;
    memset(&out_cbs, 0, sizeof(out_cbs));
    out_cbs.size = sizeof(out_cbs);

    rc = api->pm_open(&src_cbs, &opts, &out_cbs, &session);
    if (rc != PMEDIA_OK || session == NULL) {
        goto fail;
    }

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    (void)api->pm_get_stream_info(session, &info);
    memset(&caps, 0, sizeof(caps));
    caps.size = sizeof(caps);
    (void)api->pm_get_capabilities(session, &caps);

    if (api->pm_set_volume != NULL) {
        (void)api->pm_set_volume(session, initial_vol);
    }
    if (api->pm_set_muted != NULL) {
        (void)api->pm_set_muted(session, initial_muted);
    }

    EnterCriticalSection(&slot->lock);
    slot->duration_us = info.duration_us;
    slot->seekable = AppMediaSource_IsSeekable(src) ? 1 : 0;
    slot->state = slot->paused ? APP_PM_STATE_PAUSED : APP_PM_STATE_PLAYING;
    slot->ended = 0;
    slot->dirty_ui = 1;
    is_paused = slot->paused;
    LeaveCriticalSection(&slot->lock);

    if (is_paused && api->pm_pause != NULL) {
        (void)api->pm_pause(session);
    }

    while (InterlockedCompareExchange(&slot->stop_req, 0, 0) == 0) {
        int do_pause = 0;
        int do_resume = 0;
        int do_seek = 0;
        pm_position seek_us = 0;
        int do_mute = 0;
        int new_muted = 0;
        int do_vol = 0;
        int new_vol = PMEDIA_VOLUME_MAX;

        EnterCriticalSection(&slot->lock);
        if (slot->cmd_pause) { do_pause = 1; slot->cmd_pause = 0; }
        if (slot->cmd_resume) { do_resume = 1; slot->cmd_resume = 0; }
        if (slot->cmd_seek_pending) {
            do_seek = 1;
            seek_us = slot->cmd_seek_us;
            slot->cmd_seek_pending = 0;
        }
        if (slot->cmd_mute_dirty) {
            do_mute = 1;
            new_muted = slot->muted;
            slot->cmd_mute_dirty = 0;
        }
        if (slot->cmd_volume_dirty) {
            do_vol = 1;
            new_vol = (int)(slot->volume * (double)PMEDIA_VOLUME_MAX + 0.5);
            if (new_vol < 0) new_vol = 0;
            if (new_vol > PMEDIA_VOLUME_MAX) new_vol = PMEDIA_VOLUME_MAX;
            slot->cmd_volume_dirty = 0;
        }
        is_paused = slot->paused;
        LeaveCriticalSection(&slot->lock);

        if (do_mute && api->pm_set_muted != NULL) {
            (void)api->pm_set_muted(session, new_muted);
        }
        if (do_vol && api->pm_set_volume != NULL) {
            (void)api->pm_set_volume(session, new_vol);
        }
        if (do_seek && api->pm_seek != NULL) {
            if (api->pm_seek(session, seek_us) == PMEDIA_OK) {
                EnterCriticalSection(&slot->lock);
                slot->current_us = seek_us;
                slot->ended = 0;
                if (!slot->paused) {
                    slot->state = APP_PM_STATE_PLAYING;
                }
                slot->dirty_ui = 1;
                LeaveCriticalSection(&slot->lock);
                if (!is_paused && api->pm_resume != NULL) {
                    (void)api->pm_resume(session);
                }
            }
        }
        if (do_pause && api->pm_pause != NULL) {
            (void)api->pm_pause(session);
            EnterCriticalSection(&slot->lock);
            slot->state = APP_PM_STATE_PAUSED;
            slot->dirty_ui = 1;
            LeaveCriticalSection(&slot->lock);
            is_paused = 1;
        }
        if (do_resume && api->pm_resume != NULL) {
            (void)api->pm_resume(session);
            EnterCriticalSection(&slot->lock);
            slot->state = APP_PM_STATE_PLAYING;
            slot->ended = 0;
            slot->dirty_ui = 1;
            LeaveCriticalSection(&slot->lock);
            is_paused = 0;
        }

        if (is_paused) {
            Sleep(25);
            continue;
        }

        AppMediaPower_KeepAwake(1);
        {
            pm_position clk = 0;
            if (api->pm_get_playback_clock_us != NULL) {
                (void)api->pm_get_playback_clock_us(session, &clk);
            }
            rc = api->pm_pump(session, clk, 12000);
            if (api->pm_get_playback_clock_us != NULL &&
                    api->pm_get_playback_clock_us(session, &clk) == PMEDIA_OK) {
                EnterCriticalSection(&slot->lock);
                if (!slot->cmd_seek_pending) {
                    slot->current_us = clk;
                }
                slot->dirty_ui = 1;
                LeaveCriticalSection(&slot->lock);
            }
        }

        if (rc == PMEDIA_OK) {
            /* Cooperative yield on WinCE without wasting a 10-15 ms tick. */
            Sleep(0);
        } else if (rc == PMEDIA_WOULD_BLOCK) {
            Sleep(15);
        } else if (rc == PMEDIA_EOF) {
            if (loop_flag && api->pm_seek != NULL &&
                    api->pm_seek(session, 0) == PMEDIA_OK) {
                EnterCriticalSection(&slot->lock);
                slot->current_us = 0;
                slot->dirty_ui = 1;
                LeaveCriticalSection(&slot->lock);
            } else {
                EnterCriticalSection(&slot->lock);
                slot->paused = 1;
                slot->ended = 1;
                slot->state = APP_PM_STATE_ENDED;
                if (slot->duration_us > 0) {
                    slot->current_us = slot->duration_us;
                }
                slot->dirty_ui = 1;
                LeaveCriticalSection(&slot->lock);
                Sleep(30);
            }
        } else {
            goto fail;
        }
    }
    goto cleanup;

fail:
    if (InterlockedCompareExchange(&slot->stop_req, 0, 0) == 0) {
        EnterCriticalSection(&slot->lock);
        slot->state = APP_PM_STATE_ERROR;
        slot->paused = 1;
        slot->dirty_ui = 1;
        LeaveCriticalSection(&slot->lock);
    }

cleanup:
    if (session != NULL && api != NULL) {
        (void)api->pm_close(session);
    }
    EnterCriticalSection(&slot->lock);
    if (slot->source == src) {
        slot->source = NULL;
    }
    LeaveCriticalSection(&slot->lock);
    if (src != NULL) {
        AppMediaSource_Close(src);
    }
    if (api != NULL) {
        AppMediaLoader_Release();
    }
    return 0;
}

static int app_pm_start_or_resume_audio(AppPageMedia *ctx,
                                        AppPageMediaSlot *slot)
{
    HANDLE thread;
    int need_restart;

    if (ctx == NULL || slot == NULL || !slot->used ||
            slot->info.kind != PCORE_MEDIA_KIND_AUDIO ||
            slot->resolved_url[0] == '\0') {
        return 0;
    }
    app_pm_enforce_audio_quota(ctx, slot);

    need_restart = 0;
    EnterCriticalSection(&slot->lock);
    if (slot->worker == NULL || slot->state == APP_PM_STATE_ERROR) {
        need_restart = 1;
    } else if (slot->ended) {
        slot->paused = 0;
        slot->ended = 0;
        slot->cmd_seek_pending = 1;
        slot->cmd_seek_us = 0;
        slot->cmd_resume = 1;
        slot->dirty_ui = 1;
    } else {
        slot->paused = 0;
        slot->cmd_pause = 0;
        slot->cmd_resume = 1;
        slot->dirty_ui = 1;
    }
    LeaveCriticalSection(&slot->lock);

    if (need_restart) {
        app_pm_stop_audio(slot);
        InterlockedExchange(&slot->stop_req, 0);
        EnterCriticalSection(&slot->lock);
        slot->paused = 0;
        slot->ended = 0;
        slot->current_us = 0;
        slot->state = APP_PM_STATE_OPENING;
        slot->dirty_ui = 1;
        LeaveCriticalSection(&slot->lock);

        thread = CreateThread(NULL, 0, app_pm_audio_worker, slot, 0, NULL);
        if (thread == NULL) {
            EnterCriticalSection(&slot->lock);
            slot->state = APP_PM_STATE_ERROR;
            slot->paused = 1;
            slot->dirty_ui = 1;
            LeaveCriticalSection(&slot->lock);
            app_pm_invalidate_slot(ctx, slot);
            return 0;
        }
        EnterCriticalSection(&slot->lock);
        slot->worker = thread;
        LeaveCriticalSection(&slot->lock);
    }
    app_pm_invalidate_slot(ctx, slot);
    return 1;
}

static void app_pm_pause_audio(AppPageMedia *ctx, AppPageMediaSlot *slot)
{
    if (slot == NULL || !slot->lock_ready) return;
    EnterCriticalSection(&slot->lock);
    slot->paused = 1;
    if (slot->worker != NULL) {
        slot->cmd_resume = 0;
        slot->cmd_pause = 1;
    }
    slot->dirty_ui = 1;
    LeaveCriticalSection(&slot->lock);
    app_pm_invalidate_slot(ctx, slot);
}

static int app_pm_js_command(void *pw, const char *element_id, const char *op,
                             const char *str_arg, double num_arg)
{
    AppPageMedia *ctx;
    AppPageMediaSlot *slot;

    ctx = (AppPageMedia *)pw;
    slot = app_pm_find_by_id(ctx, element_id);
    if (slot == NULL || op == NULL) {
        return -1;
    }
    if (strcmp(op, "setSrc") == 0) {
        if (slot->info.kind == PCORE_MEDIA_KIND_AUDIO) {
            app_pm_stop_audio(slot);
        }
        EnterCriticalSection(&slot->lock);
        slot->paused = 1;
        slot->ended = 0;
        slot->current_us = 0;
        slot->duration_us = 0;
        (void)app_pm_resolve_src(ctx, str_arg, slot->resolved_url,
                sizeof(slot->resolved_url));
        LeaveCriticalSection(&slot->lock);
        app_pm_invalidate_slot(ctx, slot);
        return 0;
    }
    if (strcmp(op, "load") == 0) {
        if (slot->info.kind == PCORE_MEDIA_KIND_AUDIO) {
            app_pm_stop_audio(slot);
        }
        EnterCriticalSection(&slot->lock);
        slot->paused = 1;
        slot->ended = 0;
        slot->current_us = 0;
        LeaveCriticalSection(&slot->lock);
        app_pm_invalidate_slot(ctx, slot);
        return 0;
    }
    if (strcmp(op, "pause") == 0) {
        if (slot->info.kind == PCORE_MEDIA_KIND_AUDIO) {
            app_pm_pause_audio(ctx, slot);
        } else {
            slot->paused = 1;
        }
        return 0;
    }
    if (strcmp(op, "setMuted") == 0) {
        EnterCriticalSection(&slot->lock);
        slot->muted = (num_arg != 0.0) ? 1 : 0;
        slot->cmd_mute_dirty = 1;
        LeaveCriticalSection(&slot->lock);
        app_pm_invalidate_slot(ctx, slot);
        return 0;
    }
    if (strcmp(op, "setVolume") == 0) {
        if (num_arg < 0.0) num_arg = 0.0;
        if (num_arg > 1.0) num_arg = 1.0;
        EnterCriticalSection(&slot->lock);
        slot->volume = num_arg;
        slot->cmd_volume_dirty = 1;
        LeaveCriticalSection(&slot->lock);
        return 0;
    }
    if (strcmp(op, "seek") == 0) {
        if (num_arg >= 0.0) {
            pm_position target_us = (pm_position)(num_arg * 1000000.0);
            EnterCriticalSection(&slot->lock);
            slot->current_us = target_us;
            if (slot->worker != NULL) {
                slot->cmd_seek_pending = 1;
                slot->cmd_seek_us = target_us;
            }
            slot->dirty_ui = 1;
            LeaveCriticalSection(&slot->lock);
            app_pm_invalidate_slot(ctx, slot);
        }
        return 0;
    }
    if (strcmp(op, "play") == 0) {
        if (slot->resolved_url[0] == '\0') {
            return -1;
        }
        if (slot->info.kind == PCORE_MEDIA_KIND_VIDEO) {
            /* Delegate <video> playback to standalone fullscreen player process. */
            if (ctx->on_launch_video != NULL &&
                    ctx->on_launch_video(ctx->launch_pw, slot->resolved_url)) {
                return 0;
            }
            return -1;
        }
        return app_pm_start_or_resume_audio(ctx, slot) ? 0 : -1;
    }
    return -1;
}

static int app_pm_js_get_state(void *pw, const char *element_id,
                               PBrowserMediaState *out_state)
{
    AppPageMedia *ctx;
    AppPageMediaSlot *slot;

    ctx = (AppPageMedia *)pw;
    slot = app_pm_find_by_id(ctx, element_id);
    if (slot == NULL || out_state == NULL) {
        return -1;
    }
    EnterCriticalSection(&slot->lock);
    out_state->paused = slot->paused;
    out_state->ended = slot->ended;
    out_state->muted = slot->muted;
    out_state->ready_state = (slot->state == APP_PM_STATE_PLAYING ||
            slot->state == APP_PM_STATE_PAUSED ||
            slot->state == APP_PM_STATE_ENDED) ? 4 :
            (slot->resolved_url[0] ? 1 : 0);
    out_state->network_state = (slot->state == APP_PM_STATE_OPENING) ? 2 :
            (slot->resolved_url[0] ? 1 : 0);
    out_state->video_width = slot->info.kind == PCORE_MEDIA_KIND_VIDEO ? slot->info.w : 0;
    out_state->video_height = slot->info.kind == PCORE_MEDIA_KIND_VIDEO ? slot->info.h : 0;
    out_state->volume = slot->volume;
    out_state->current_time = (double)slot->current_us / 1000000.0;
    out_state->duration = slot->duration_us > 0 ?
            ((double)slot->duration_us / 1000000.0) : -1.0;
    strncpy(out_state->current_src, slot->resolved_url, sizeof(out_state->current_src) - 1);
    out_state->current_src[sizeof(out_state->current_src) - 1] = '\0';
    LeaveCriticalSection(&slot->lock);
    return 0;
}

static void app_pm_format_time(pm_position us, WCHAR *out, int cap)
{
    unsigned long secs;
    unsigned long mins;

    if (us < 0) us = 0;
    secs = (unsigned long)(us / 1000000);
    mins = secs / 60UL;
    secs = secs % 60UL;
    _snwprintf(out, (size_t)cap - 1U, L"%02lu:%02lu", mins, secs);
    out[cap - 1] = L'\0';
}

static void app_pm_extract_label(const char *url, WCHAR *out, int cap)
{
    const char *base;
    const char *q;
    char utf8[96];
    int len;

    if (url == NULL || url[0] == '\0') {
        wcsncpy(out, L"Video", (size_t)cap - 1U);
        out[cap - 1] = L'\0';
        return;
    }
    base = strrchr(url, '/');
    if (base != NULL && base[1] != '\0') {
        base++;
    } else {
        base = strrchr(url, '\\');
        if (base != NULL && base[1] != '\0') base++;
        else base = url;
    }
    q = strpbrk(base, "?#");
    len = q != NULL ? (int)(q - base) : (int)strlen(base);
    if (len <= 0) {
        wcsncpy(out, L"Video", (size_t)cap - 1U);
        out[cap - 1] = L'\0';
        return;
    }
    if (len >= (int)sizeof(utf8)) len = (int)sizeof(utf8) - 1;
    memcpy(utf8, base, (size_t)len);
    utf8[len] = '\0';
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, cap) <= 0) {
        wcsncpy(out, L"Video", (size_t)cap - 1U);
        out[cap - 1] = L'\0';
    }
}

static void app_pm_draw_play_tri(HDC hdc, int cx, int cy, int r, COLORREF color)
{
    POINT pts[3];
    HBRUSH br;
    HPEN pen;
    HGDIOBJ old_br;
    HGDIOBJ old_pen;

    pts[0].x = cx - r / 2;
    pts[0].y = cy - r;
    pts[1].x = cx - r / 2;
    pts[1].y = cy + r;
    pts[2].x = cx + r;
    pts[2].y = cy;

    br = CreateSolidBrush(color);
    pen = CreatePen(PS_SOLID, 1, color);
    old_br = SelectObject(hdc, br);
    old_pen = SelectObject(hdc, pen);
    Polygon(hdc, pts, 3);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);
}

static void app_pm_audio_layout(const RECT *rc, int dpi,
                                RECT *rc_play, RECT *rc_bar,
                                RECT *rc_time, RECT *rc_mute)
{
    int h;
    int pad;
    int btn_w;
    int mute_w;
    int time_w;

    h = rc->bottom - rc->top;
    pad = app_pm_scale(4, dpi);
    btn_w = h;
    if (btn_w < app_pm_scale(24, dpi)) btn_w = app_pm_scale(24, dpi);
    if (btn_w > app_pm_scale(40, dpi)) btn_w = app_pm_scale(40, dpi);
    mute_w = app_pm_scale(24, dpi);
    time_w = app_pm_scale(70, dpi);
    if (rc->right - rc->left < btn_w + mute_w + time_w + app_pm_scale(36, dpi)) {
        time_w = 0;
    }

    rc_play->left = rc->left + 1;
    rc_play->top = rc->top + 1;
    rc_play->right = rc->left + btn_w;
    rc_play->bottom = rc->bottom - 1;

    rc_mute->right = rc->right - 1;
    rc_mute->left = rc_mute->right - mute_w;
    rc_mute->top = rc->top + 1;
    rc_mute->bottom = rc->bottom - 1;

    rc_time->right = rc_mute->left - pad;
    rc_time->left = rc_time->right - time_w;
    rc_time->top = rc->top + 1;
    rc_time->bottom = rc->bottom - 1;

    rc_bar->left = rc_play->right + pad * 2;
    rc_bar->right = (time_w > 0 ? rc_time->left : rc_mute->left) - pad * 2;
    rc_bar->top = rc->top;
    rc_bar->bottom = rc->bottom;
}

static void app_pm_paint_audio(HDC hdc, const AppPageMediaSlot *slot,
                               const RECT *rc, int dpi)
{
    HBRUSH bg_br;
    HBRUSH btn_br;
    HBRUSH track_br;
    HBRUSH fill_br;
    HBRUSH white_br;
    HPEN border_pen;
    HGDIOBJ old_pen;
    HGDIOBJ old_br;
    HFONT font;
    HGDIOBJ old_font;
    RECT rc_play;
    RECT rc_bar;
    RECT rc_time;
    RECT rc_mute;
    int state;
    int paused;
    int muted;
    pm_position cur_us;
    pm_position dur_us;
    int cy;

    EnterCriticalSection(&((AppPageMediaSlot *)slot)->lock);
    state = slot->state;
    paused = slot->paused;
    muted = slot->muted;
    cur_us = slot->current_us;
    dur_us = slot->duration_us;
    LeaveCriticalSection(&((AppPageMediaSlot *)slot)->lock);

    bg_br = CreateSolidBrush(RGB(28, 32, 40));
    border_pen = CreatePen(PS_SOLID, 1, RGB(66, 76, 94));
    old_br = SelectObject(hdc, bg_br);
    old_pen = SelectObject(hdc, border_pen);
    Rectangle(hdc, rc->left, rc->top, rc->right, rc->bottom);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(bg_br);
    DeleteObject(border_pen);

    app_pm_audio_layout(rc, dpi, &rc_play, &rc_bar, &rc_time, &rc_mute);

    /* Play / Pause button */
    btn_br = CreateSolidBrush(state == APP_PM_STATE_ERROR ?
            RGB(165, 48, 48) : RGB(42, 130, 218));
    FillRect(hdc, &rc_play, btn_br);
    DeleteObject(btn_br);

    cy = (rc_play.top + rc_play.bottom) / 2;
    if (!paused && (state == APP_PM_STATE_PLAYING || state == APP_PM_STATE_OPENING)) {
        int cx = (rc_play.left + rc_play.right) / 2;
        int bw = app_pm_scale(3, dpi);
        int bh = app_pm_scale(6, dpi);
        RECT b1, b2;
        white_br = CreateSolidBrush(RGB(255, 255, 255));
        b1.left = cx - bw - app_pm_scale(1, dpi);
        b1.right = cx - app_pm_scale(1, dpi);
        b1.top = cy - bh;
        b1.bottom = cy + bh;
        b2.left = cx + app_pm_scale(1, dpi);
        b2.right = cx + bw + app_pm_scale(1, dpi);
        b2.top = cy - bh;
        b2.bottom = cy + bh;
        FillRect(hdc, &b1, white_br);
        FillRect(hdc, &b2, white_br);
        DeleteObject(white_br);
    } else {
        app_pm_draw_play_tri(hdc, (rc_play.left + rc_play.right) / 2, cy,
                app_pm_scale(5, dpi), RGB(255, 255, 255));
    }

    /* Progress track */
    if (rc_bar.right > rc_bar.left + app_pm_scale(8, dpi)) {
        int th = app_pm_scale(4, dpi);
        int bw = rc_bar.right - rc_bar.left;
        int fill_w = 0;
        RECT tr;
        if (dur_us > 0 && cur_us > 0) {
            if (cur_us >= dur_us) fill_w = bw;
            else fill_w = (int)((cur_us * (pm_position)bw) / dur_us);
        }
        tr.left = rc_bar.left;
        tr.right = rc_bar.right;
        tr.top = cy - th / 2;
        tr.bottom = tr.top + th;
        track_br = CreateSolidBrush(RGB(68, 76, 92));
        FillRect(hdc, &tr, track_br);
        DeleteObject(track_br);

        if (fill_w > 0) {
            tr.right = rc_bar.left + fill_w;
            fill_br = CreateSolidBrush(RGB(64, 160, 255));
            FillRect(hdc, &tr, fill_br);
            DeleteObject(fill_br);
        }
        /* Thumb dot */
        {
            int r = app_pm_scale(4, dpi);
            int tx = rc_bar.left + fill_w;
            RECT dot;
            dot.left = tx - r;
            dot.right = tx + r;
            dot.top = cy - r;
            dot.bottom = cy + r;
            white_br = CreateSolidBrush(RGB(240, 244, 250));
            FillRect(hdc, &dot, white_br);
            DeleteObject(white_br);
        }
    }

    /* Time & Mute text */
    font = (HFONT)GetStockObject(SYSTEM_FONT);
    old_font = SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);

    if (rc_time.right > rc_time.left) {
        WCHAR t1[16];
        WCHAR t2[16];
        WCHAR buf[40];
        if (state == APP_PM_STATE_OPENING) {
            wcscpy(buf, L"...");
        } else if (state == APP_PM_STATE_ERROR) {
            wcscpy(buf, L"Err");
        } else if (dur_us > 0) {
            app_pm_format_time(cur_us, t1, 16);
            app_pm_format_time(dur_us, t2, 16);
            _snwprintf(buf, 39, L"%s/%s", t1, t2);
            buf[39] = L'\0';
        } else {
            app_pm_format_time(cur_us, buf, 40);
        }
        SetTextColor(hdc, RGB(215, 224, 238));
        DrawTextW(hdc, buf, -1, &rc_time, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    SetTextColor(hdc, muted ? RGB(230, 96, 96) : RGB(195, 208, 228));
    DrawTextW(hdc, muted ? L"X" : L"V", -1, &rc_mute,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, old_font);
}

static void app_pm_paint_video(HDC hdc, const AppPageMediaSlot *slot,
                               const RECT *rc, int dpi)
{
    HBRUSH bg_br;
    HBRUSH badge_br;
    HBRUSH bar_br;
    HPEN border_pen;
    HPEN ring_pen;
    HGDIOBJ old_br;
    HGDIOBJ old_pen;
    HFONT font;
    HGDIOBJ old_font;
    int w;
    int h;
    int cx;
    int cy;
    int rad;
    RECT rc_cap;
    WCHAR label[96];
    WCHAR caption[128];

    w = rc->right - rc->left;
    h = rc->bottom - rc->top;
    bg_br = CreateSolidBrush(RGB(18, 22, 30));
    border_pen = CreatePen(PS_SOLID, 1, RGB(58, 68, 86));
    old_br = SelectObject(hdc, bg_br);
    old_pen = SelectObject(hdc, border_pen);
    Rectangle(hdc, rc->left, rc->top, rc->right, rc->bottom);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(bg_br);
    DeleteObject(border_pen);

    cx = (rc->left + rc->right) / 2;
    cy = (rc->top + rc->bottom) / 2;
    rad = app_pm_scale(22, dpi);
    if (rad * 3 > h) rad = h / 3;
    if (rad * 3 > w) rad = w / 3;
    if (rad < app_pm_scale(10, dpi)) rad = app_pm_scale(10, dpi);

    /* Centered circular play badge */
    badge_br = CreateSolidBrush(RGB(42, 130, 218));
    ring_pen = CreatePen(PS_SOLID, app_pm_scale(2, dpi), RGB(230, 240, 255));
    old_br = SelectObject(hdc, badge_br);
    old_pen = SelectObject(hdc, ring_pen);
    Ellipse(hdc, cx - rad, cy - rad, cx + rad, cy + rad);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(badge_br);
    DeleteObject(ring_pen);

    app_pm_draw_play_tri(hdc, cx + rad / 10, cy, rad / 2, RGB(255, 255, 255));

    /* Bottom slim label strip if tall enough */
    if (h >= app_pm_scale(56, dpi)) {
        rc_cap.left = rc->left + 1;
        rc_cap.right = rc->right - 1;
        rc_cap.bottom = rc->bottom - 1;
        rc_cap.top = rc_cap.bottom - app_pm_scale(20, dpi);
        bar_br = CreateSolidBrush(RGB(10, 12, 18));
        FillRect(hdc, &rc_cap, bar_br);
        DeleteObject(bar_br);

        app_pm_extract_label(slot->resolved_url, label, 96);
        _snwprintf(caption, 127, L" VIDEO  %s", label);
        caption[127] = L'\0';
        font = (HFONT)GetStockObject(SYSTEM_FONT);
        old_font = SelectObject(hdc, font);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(210, 222, 238));
        DrawTextW(hdc, caption, -1, &rc_cap,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(hdc, old_font);
    }
}

AppPageMedia *AppPageMedia_Create(HWND page_window, HINSTANCE instance,
                                  AppPageMediaLaunchVideoFn on_launch_video,
                                  void *launch_pw)
{
    AppPageMedia *ctx;

    ctx = (AppPageMedia *)calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        return NULL;
    }
    ctx->page_window = page_window;
    ctx->instance = instance;
    ctx->on_launch_video = on_launch_video;
    ctx->launch_pw = launch_pw;
    return ctx;
}

void AppPageMedia_ClearPage(AppPageMedia *ctx)
{
    unsigned int i;

    if (ctx == NULL) {
        return;
    }
    for (i = 0; i < PCORE_MEDIA_ELEMENT_MAX; i++) {
        if (ctx->slots[i].lock_ready) {
            app_pm_stop_audio(&ctx->slots[i]);
            DeleteCriticalSection(&ctx->slots[i].lock);
            ctx->slots[i].lock_ready = 0;
        }
        ctx->slots[i].used = 0;
    }
    ctx->count = 0;
    ctx->script_session = NULL;
    ctx->base_url[0] = '\0';
}

void AppPageMedia_Rebuild(AppPageMedia *ctx, HANDLE document,
                          const char *document_url, HANDLE script_session,
                          int scroll_x, int scroll_y)
{
    unsigned int total;
    unsigned int i;

    if (ctx == NULL) {
        return;
    }
    AppPageMedia_ClearPage(ctx);
    ctx->scroll_x = scroll_x;
    ctx->scroll_y = scroll_y;
    ctx->script_session = script_session;
    if (document_url != NULL) {
        strncpy(ctx->base_url, document_url, sizeof(ctx->base_url) - 1);
        ctx->base_url[sizeof(ctx->base_url) - 1] = '\0';
    }
    if (document == NULL) {
        return;
    }
    total = PCore_MediaElementCount(document);
    if (total > PCORE_MEDIA_ELEMENT_MAX) {
        total = PCORE_MEDIA_ELEMENT_MAX;
    }
    for (i = 0; i < total; i++) {
        AppPageMediaSlot *slot;
        slot = &ctx->slots[ctx->count];
        memset(slot, 0, sizeof(*slot));
        slot->info.size = sizeof(slot->info);
        slot->info.version = PCORE_MEDIA_ELEMENT_VERSION;
        if (PCore_MediaElementInfo(document, i, &slot->info) == 0) {
            InitializeCriticalSection(&slot->lock);
            slot->lock_ready = 1;
            slot->used = 1;
            slot->paused = 1;
            slot->muted = (slot->info.flags & PCORE_MEDIA_FLAG_MUTED) ? 1 : 0;
            slot->loop = (slot->info.flags & PCORE_MEDIA_FLAG_LOOP) ? 1 : 0;
            slot->volume = 1.0;
            (void)app_pm_resolve_src(ctx, slot->info.src, slot->resolved_url,
                    sizeof(slot->resolved_url));
            ctx->count++;
        }
    }
    if (ctx->count > 0 && script_session != NULL) {
        PBrowserScriptMediaCallbacks cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.size = sizeof(cbs);
        cbs.version = PBROWSER_MEDIA_CALLBACKS_VERSION;
        cbs.pw = ctx;
        cbs.command = app_pm_js_command;
        cbs.get_state = app_pm_js_get_state;
        cbs.can_play_type = NULL;
        (void)PBrowser_ScriptSessionRegisterMediaCallbacks(script_session, &cbs);
    }
}

void AppPageMedia_RepositionForScroll(AppPageMedia *ctx,
                                      int scroll_x, int scroll_y)
{
    if (ctx == NULL) {
        return;
    }
    ctx->scroll_x = scroll_x;
    ctx->scroll_y = scroll_y;
}

void AppPageMedia_Paint(AppPageMedia *ctx, HDC hdc,
                        int scroll_x, int scroll_y, int dpi)
{
    unsigned int i;
    RECT rc;

    if (ctx == NULL || hdc == NULL || ctx->count == 0) {
        return;
    }
    ctx->scroll_x = scroll_x;
    ctx->scroll_y = scroll_y;
    for (i = 0; i < ctx->count; i++) {
        AppPageMediaSlot *slot = &ctx->slots[i];
        if (!slot->used || slot->info.w <= 0 || slot->info.h <= 0) {
            continue;
        }
        rc.left = slot->info.x - scroll_x;
        rc.top = slot->info.y - scroll_y;
        rc.right = rc.left + slot->info.w;
        rc.bottom = rc.top + slot->info.h;
        if (slot->info.kind == PCORE_MEDIA_KIND_VIDEO) {
            app_pm_paint_video(hdc, slot, &rc, dpi);
        } else if (slot->info.kind == PCORE_MEDIA_KIND_AUDIO) {
            if ((slot->info.flags & PCORE_MEDIA_FLAG_CONTROLS) ||
                    slot->worker != NULL) {
                app_pm_paint_audio(hdc, slot, &rc, dpi);
            }
        }
    }
}

int AppPageMedia_HandleTap(AppPageMedia *ctx, int doc_x, int doc_y, int dpi)
{
    unsigned int i;

    if (ctx == NULL || ctx->count == 0) {
        return 0;
    }
    for (i = 0; i < ctx->count; i++) {
        AppPageMediaSlot *slot = &ctx->slots[i];
        if (!slot->used || slot->info.w <= 0 || slot->info.h <= 0) {
            continue;
        }
        if (doc_x < slot->info.x || doc_x >= slot->info.x + slot->info.w ||
                doc_y < slot->info.y || doc_y >= slot->info.y + slot->info.h) {
            continue;
        }
        if (slot->info.kind == PCORE_MEDIA_KIND_VIDEO) {
            if (slot->resolved_url[0] != '\0' && ctx->on_launch_video != NULL) {
                (void)ctx->on_launch_video(ctx->launch_pw, slot->resolved_url);
            }
            return 1;
        }
        if (slot->info.kind == PCORE_MEDIA_KIND_AUDIO) {
            RECT rc_doc;
            RECT rc_play;
            RECT rc_bar;
            RECT rc_time;
            RECT rc_mute;
            int paused;
            int state;
            pm_position dur_us;

            rc_doc.left = slot->info.x;
            rc_doc.top = slot->info.y;
            rc_doc.right = slot->info.x + slot->info.w;
            rc_doc.bottom = slot->info.y + slot->info.h;
            app_pm_audio_layout(&rc_doc, dpi, &rc_play, &rc_bar, &rc_time, &rc_mute);

            EnterCriticalSection(&slot->lock);
            paused = slot->paused;
            state = slot->state;
            dur_us = slot->duration_us;
            LeaveCriticalSection(&slot->lock);

            if (doc_x >= rc_play.left && doc_x <= rc_play.right) {
                if (!paused && (state == APP_PM_STATE_PLAYING ||
                        state == APP_PM_STATE_OPENING)) {
                    app_pm_pause_audio(ctx, slot);
                } else {
                    (void)app_pm_start_or_resume_audio(ctx, slot);
                }
                return 1;
            }
            if (doc_x >= rc_mute.left && doc_x <= rc_mute.right) {
                EnterCriticalSection(&slot->lock);
                slot->muted = slot->muted ? 0 : 1;
                slot->cmd_mute_dirty = 1;
                LeaveCriticalSection(&slot->lock);
                app_pm_invalidate_slot(ctx, slot);
                return 1;
            }
            if (doc_x >= rc_bar.left && doc_x <= rc_bar.right &&
                    rc_bar.right > rc_bar.left && dur_us > 0) {
                int rel = doc_x - rc_bar.left;
                int bw = rc_bar.right - rc_bar.left;
                pm_position target_us = (dur_us * (pm_position)rel) / (pm_position)bw;
                if (target_us < 0) target_us = 0;
                if (target_us > dur_us) target_us = dur_us;
                EnterCriticalSection(&slot->lock);
                slot->current_us = target_us;
                if (slot->worker != NULL) {
                    slot->cmd_seek_pending = 1;
                    slot->cmd_seek_us = target_us;
                }
                slot->dirty_ui = 1;
                LeaveCriticalSection(&slot->lock);
                app_pm_invalidate_slot(ctx, slot);
                return 1;
            }
            /* Tap elsewhere on audio bar toggles play/pause for easy touch target. */
            if (!paused && (state == APP_PM_STATE_PLAYING ||
                    state == APP_PM_STATE_OPENING)) {
                app_pm_pause_audio(ctx, slot);
            } else {
                (void)app_pm_start_or_resume_audio(ctx, slot);
            }
            return 1;
        }
    }
    return 0;
}

int AppPageMedia_Tick(AppPageMedia *ctx)
{
    unsigned int i;
    int any_active;

    if (ctx == NULL || ctx->count == 0) {
        return 0;
    }
    any_active = 0;
    for (i = 0; i < ctx->count; i++) {
        AppPageMediaSlot *slot = &ctx->slots[i];
        int dirty = 0;
        int active = 0;

        if (!slot->used || slot->info.kind != PCORE_MEDIA_KIND_AUDIO ||
                !slot->lock_ready) {
            continue;
        }
        EnterCriticalSection(&slot->lock);
        if (slot->dirty_ui) {
            dirty = 1;
            slot->dirty_ui = 0;
        }
        if (slot->worker != NULL && !slot->paused &&
                (slot->state == APP_PM_STATE_PLAYING ||
                 slot->state == APP_PM_STATE_OPENING)) {
            active = 1;
        }
        LeaveCriticalSection(&slot->lock);
        if (dirty) {
            app_pm_invalidate_slot(ctx, slot);
        }
        if (active) {
            any_active = 1;
        }
    }
    return any_active;
}

int AppPageMedia_HasActiveAudio(const AppPageMedia *ctx)
{
    unsigned int i;

    if (ctx == NULL || ctx->count == 0) {
        return 0;
    }
    for (i = 0; i < ctx->count; i++) {
        const AppPageMediaSlot *slot = &ctx->slots[i];
        int active;
        if (!slot->used || slot->info.kind != PCORE_MEDIA_KIND_AUDIO ||
                !slot->lock_ready) {
            continue;
        }
        EnterCriticalSection(&((AppPageMediaSlot *)slot)->lock);
        active = (slot->worker != NULL && !slot->paused &&
                (slot->state == APP_PM_STATE_PLAYING ||
                 slot->state == APP_PM_STATE_OPENING)) ? 1 : 0;
        LeaveCriticalSection(&((AppPageMediaSlot *)slot)->lock);
        if (active) {
            return 1;
        }
    }
    return 0;
}

unsigned int AppPageMedia_Count(const AppPageMedia *ctx)
{
    return ctx != NULL ? ctx->count : 0;
}

void AppPageMedia_HandleHibernate(AppPageMedia *ctx)
{
    unsigned int i;

    if (ctx == NULL) {
        return;
    }
    for (i = 0; i < ctx->count; i++) {
        if (ctx->slots[i].used && ctx->slots[i].info.kind == PCORE_MEDIA_KIND_AUDIO) {
            app_pm_stop_audio(&ctx->slots[i]);
            app_pm_invalidate_slot(ctx, &ctx->slots[i]);
        }
    }
    AppMediaLoader_UnloadIfIdle();
}

void AppPageMedia_Destroy(AppPageMedia *ctx)
{
    if (ctx == NULL) {
        return;
    }
    AppPageMedia_ClearPage(ctx);
    free(ctx);
}
