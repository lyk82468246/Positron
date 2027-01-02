/*
 * app_page_media.c - Private host adapter for HTML5 <audio>/<video> elements.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_page_media.h"
#include "app_media_player.h"
#include "app_media_loader.h"
#include "app_url_router.h"
#include "../positron_http/positron_http.h"

typedef struct AppPageMediaSlot {
    int used;
    PCoreMediaElementInfo info;
    char resolved_url[PHTTP_URL_MAX];
    AppMediaPlayer *player;
    int paused;
    int ended;
    int muted;
    double volume;
    double current_time;
    double duration;
} AppPageMediaSlot;

struct AppPageMedia {
    HWND page_window;
    HINSTANCE instance;
    HANDLE script_session;
    char base_url[PHTTP_URL_MAX];
    int scroll_x;
    int scroll_y;
    unsigned int count;
    AppPageMediaSlot slots[PCORE_MEDIA_ELEMENT_MAX];
};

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

static void app_pm_enforce_quota(AppPageMedia *ctx, int kind,
                                 AppPageMediaSlot *exclude)
{
    unsigned int i;
    int limit;
    int active;

    limit = (kind == PCORE_MEDIA_KIND_VIDEO) ?
            APP_PAGE_MEDIA_MAX_ACTIVE_VIDEO : APP_PAGE_MEDIA_MAX_ACTIVE_AUDIO;
    active = 0;
    for (i = 0; i < ctx->count; i++) {
        if (&ctx->slots[i] == exclude || !ctx->slots[i].used ||
                ctx->slots[i].info.kind != kind || ctx->slots[i].player == NULL) {
            continue;
        }
        active++;
        if (active >= limit) {
            AppMediaPlayer_Close(ctx->slots[i].player);
            ctx->slots[i].player = NULL;
            ctx->slots[i].paused = 1;
        }
    }
}

static void app_pm_slot_rect(const AppPageMedia *ctx,
                             const AppPageMediaSlot *slot, RECT *out)
{
    out->left = slot->info.x - ctx->scroll_x;
    out->top = slot->info.y - ctx->scroll_y;
    out->right = out->left + (slot->info.w > 0 ? slot->info.w : 1);
    out->bottom = out->top + (slot->info.h > 0 ? slot->info.h : 1);
}

static int app_pm_resolve_src(const AppPageMedia *ctx, const char *raw,
                              char *out_url, int cap)
{
    if (raw == NULL || raw[0] == '\0') {
        out_url[0] = '\0';
        return 0;
    }
    if (AppUrlRouter_ResolveNetworkReference(ctx->base_url, raw, out_url, cap) == 0) {
        return 1;
    }
    out_url[0] = '\0';
    return 0;
}

static int app_pm_js_command(void *pw, const char *element_id, const char *op,
                             const char *str_arg, double num_arg)
{
    AppPageMedia *ctx;
    AppPageMediaSlot *slot;
    RECT rc;

    ctx = (AppPageMedia *)pw;
    slot = app_pm_find_by_id(ctx, element_id);
    if (slot == NULL || op == NULL) {
        return -1;
    }
    if (strcmp(op, "setSrc") == 0) {
        if (slot->player != NULL) {
            AppMediaPlayer_Close(slot->player);
            slot->player = NULL;
        }
        slot->paused = 1;
        slot->ended = 0;
        slot->current_time = 0.0;
        (void)app_pm_resolve_src(ctx, str_arg, slot->resolved_url,
                sizeof(slot->resolved_url));
        return 0;
    }
    if (strcmp(op, "load") == 0) {
        if (slot->player != NULL) {
            AppMediaPlayer_Close(slot->player);
            slot->player = NULL;
        }
        slot->paused = 1;
        slot->ended = 0;
        slot->current_time = 0.0;
        return 0;
    }
    if (strcmp(op, "pause") == 0) {
        slot->paused = 1;
        if (slot->player != NULL) {
            AppMediaPlayer_Pause(slot->player);
        }
        return 0;
    }
    if (strcmp(op, "setMuted") == 0) {
        slot->muted = (num_arg != 0.0) ? 1 : 0;
        return 0;
    }
    if (strcmp(op, "setVolume") == 0) {
        if (num_arg < 0.0) { num_arg = 0.0; }
        if (num_arg > 1.0) { num_arg = 1.0; }
        slot->volume = num_arg;
        return 0;
    }
    if (strcmp(op, "seek") == 0) {
        if (num_arg >= 0.0) {
            slot->current_time = num_arg;
        }
        return 0;
    }
    if (strcmp(op, "play") == 0) {
        if (slot->resolved_url[0] == '\0') {
            return -1;
        }
        app_pm_enforce_quota(ctx, slot->info.kind, slot);
        if (slot->player == NULL && ctx->page_window != NULL) {
            app_pm_slot_rect(ctx, slot, &rc);
            slot->player = AppMediaPlayer_Open(ctx->instance, ctx->page_window,
                    &rc, slot->resolved_url, 0, NULL, NULL, NULL);
            if (slot->player == NULL) {
                return -1;
            }
        }
        slot->paused = 0;
        slot->ended = 0;
        return 0;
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
    out_state->paused = slot->paused;
    out_state->ended = slot->ended;
    out_state->muted = slot->muted;
    out_state->ready_state = slot->player != NULL ? 4 : (slot->resolved_url[0] ? 1 : 0);
    out_state->network_state = slot->resolved_url[0] ? 1 : 0;
    out_state->video_width = slot->info.kind == PCORE_MEDIA_KIND_VIDEO ? slot->info.w : 0;
    out_state->video_height = slot->info.kind == PCORE_MEDIA_KIND_VIDEO ? slot->info.h : 0;
    out_state->volume = slot->volume;
    out_state->current_time = slot->current_time;
    out_state->duration = slot->duration;
    strncpy(out_state->current_src, slot->resolved_url, sizeof(out_state->current_src) - 1);
    out_state->current_src[sizeof(out_state->current_src) - 1] = '\0';
    return 0;
}

AppPageMedia *AppPageMedia_Create(HWND page_window, HINSTANCE instance)
{
    AppPageMedia *ctx;

    ctx = (AppPageMedia *)calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        return NULL;
    }
    ctx->page_window = page_window;
    ctx->instance = instance;
    return ctx;
}

void AppPageMedia_ClearPage(AppPageMedia *ctx)
{
    unsigned int i;

    if (ctx == NULL) {
        return;
    }
    for (i = 0; i < PCORE_MEDIA_ELEMENT_MAX; i++) {
        if (ctx->slots[i].player != NULL) {
            AppMediaPlayer_Close(ctx->slots[i].player);
            ctx->slots[i].player = NULL;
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
            slot->used = 1;
            slot->paused = 1;
            slot->muted = (slot->info.flags & PCORE_MEDIA_FLAG_MUTED) ? 1 : 0;
            slot->volume = 1.0;
            slot->duration = -1.0;
            (void)app_pm_resolve_src(ctx, slot->info.src, slot->resolved_url,
                    sizeof(slot->resolved_url));
            ctx->count++;
        }
    }
    /* Register HTMLMediaElement JS bridge only when the page has media elements. */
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
    unsigned int i;
    RECT rc;

    if (ctx == NULL) {
        return;
    }
    ctx->scroll_x = scroll_x;
    ctx->scroll_y = scroll_y;
    for (i = 0; i < ctx->count; i++) {
        if (ctx->slots[i].used && ctx->slots[i].player != NULL) {
            app_pm_slot_rect(ctx, &ctx->slots[i], &rc);
            AppMediaPlayer_SetBounds(ctx->slots[i].player, &rc);
        }
    }
}

void AppPageMedia_HandleHibernate(AppPageMedia *ctx)
{
    unsigned int i;

    if (ctx == NULL) {
        return;
    }
    for (i = 0; i < ctx->count; i++) {
        if (ctx->slots[i].used && ctx->slots[i].player != NULL) {
            AppMediaPlayer_HandleHibernate(ctx->slots[i].player);
            ctx->slots[i].paused = 1;
        }
    }
}

void AppPageMedia_Destroy(AppPageMedia *ctx)
{
    if (ctx == NULL) {
        return;
    }
    AppPageMedia_ClearPage(ctx);
    free(ctx);
}
