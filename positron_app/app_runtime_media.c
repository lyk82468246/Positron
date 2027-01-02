/*
 * app_runtime_media.c - Bounded Runtime API v4 ("media.playback") host service.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_runtime_media.h"
#include "app_media_loader.h"
#include "app_media_source.h"
#include "app_url_router.h"
#include "../positron_json/positron_json.h"

#define APP_RUNTIME_MEDIA_QUEUE_CAP 32
#define APP_RUNTIME_MEDIA_MAX_PKG_BYTES (8U * 1024U * 1024U)

typedef struct AppMemMediaSrc {
    unsigned char *data;
    unsigned long size;
    pm_position pos;
} AppMemMediaSrc;

static int app_mem_read(void *ctx, unsigned char *dst, int cap, int *out_read)
{
    AppMemMediaSrc *m;
    unsigned long avail;
    unsigned long n;

    m = (AppMemMediaSrc *)ctx;
    *out_read = 0;
    if (m->pos >= (pm_position)m->size) {
        return PMEDIA_EOF;
    }
    avail = m->size - (unsigned long)m->pos;
    n = (unsigned long)cap < avail ? (unsigned long)cap : avail;
    memcpy(dst, m->data + (unsigned long)m->pos, n);
    m->pos += (pm_position)n;
    *out_read = (int)n;
    return PMEDIA_OK;
}

static int app_mem_seek(void *ctx, pm_position off, int origin, pm_position *out_pos)
{
    AppMemMediaSrc *m;
    pm_position target;

    m = (AppMemMediaSrc *)ctx;
    if (origin == PMEDIA_SEEK_SET) { target = off; }
    else if (origin == PMEDIA_SEEK_CUR) { target = m->pos + off; }
    else if (origin == PMEDIA_SEEK_END) { target = (pm_position)m->size + off; }
    else { return PMEDIA_ERROR_ARGUMENT; }
    if (target < 0 || target > (pm_position)m->size) { return PMEDIA_ERROR_IO; }
    m->pos = target;
    if (out_pos != NULL) { *out_pos = target; }
    return PMEDIA_OK;
}

static int app_mem_tell(void *ctx, pm_position *out_pos)
{
    *out_pos = ((AppMemMediaSrc *)ctx)->pos;
    return PMEDIA_OK;
}

static int app_mem_size(void *ctx, pm_position *out_size)
{
    *out_size = (pm_position)((AppMemMediaSrc *)ctx)->size;
    return PMEDIA_OK;
}

typedef struct AppRuntimeMediaSlot {
    int used;
    unsigned long handle_id;
    AppRuntimeMedia *owner;
    const AppMediaApi *api;
    HANDLE worker;
    HANDLE wake_event;
    CRITICAL_SECTION lock;

    char source_url[1024];
    int is_http;
    int loop;
    int volume;
    int muted;

    PBrowserServiceToken open_token;
    int open_replied;

    int stop_requested;
    int playing;
    int paused;
    int ended;
    int cmd_play;
    int cmd_pause;
    int cmd_stop;
    int cmd_seek;
    pm_position cmd_seek_us;
    int cmd_volume;
    int cmd_volume_val;
    int cmd_muted;
    int cmd_muted_val;

    AppMediaSource *http_src;
} AppRuntimeMediaSlot;

struct AppRuntimeMedia {
    AppRuntimeApp *app;
    unsigned long granted_permissions;
    HWND wake_hwnd;
    UINT wake_message;
    unsigned long next_handle;
    int destroyed;

    CRITICAL_SECTION queue_lock;
    AppRuntimeMediaMessage queue[APP_RUNTIME_MEDIA_QUEUE_CAP];
    unsigned int q_head;
    unsigned int q_count;
    PBrowserServiceToken listener;

    AppRuntimeMediaSlot slots[APP_RUNTIME_MEDIA_MAX_SLOTS];
};

static void app_rt_media_wake_ui(AppRuntimeMedia *m)
{
    if (m != NULL && m->wake_hwnd != NULL && m->wake_message != 0) {
        PostMessageW(m->wake_hwnd, m->wake_message, 0, 0);
    }
}

static void app_rt_media_enqueue(AppRuntimeMedia *m,
                                 unsigned long bridge_id,
                                 unsigned long request_id,
                                 int is_event,
                                 int succeeded,
                                 const char *json)
{
    AppRuntimeMediaMessage *msg;
    unsigned int idx;
    size_t len;

    if (m == NULL || json == NULL || bridge_id == 0 || request_id == 0) {
        return;
    }
    len = strlen(json);
    if (len >= APP_RUNTIME_MEDIA_MSG_JSON_MAX) {
        len = APP_RUNTIME_MEDIA_MSG_JSON_MAX - 1;
    }
    EnterCriticalSection(&m->queue_lock);
    if (!m->destroyed && m->q_count < APP_RUNTIME_MEDIA_QUEUE_CAP) {
        idx = (m->q_head + m->q_count) % APP_RUNTIME_MEDIA_QUEUE_CAP;
        msg = &m->queue[idx];
        msg->bridge_id = bridge_id;
        msg->request_id = request_id;
        msg->is_event = is_event;
        msg->succeeded = succeeded;
        msg->json_bytes = (unsigned long)len;
        memcpy(msg->json, json, len);
        msg->json[len] = '\0';
        m->q_count++;
    }
    LeaveCriticalSection(&m->queue_lock);
    app_rt_media_wake_ui(m);
}

static void app_rt_media_emit_event(AppRuntimeMedia *m, const char *json)
{
    PBrowserServiceToken tok;

    EnterCriticalSection(&m->queue_lock);
    tok = m->listener;
    LeaveCriticalSection(&m->queue_lock);
    if (tok.request_id != 0) {
        app_rt_media_enqueue(m, tok.bridge_id, tok.request_id, 1, 1, json);
    }
}

static int app_rt_media_dummy_audio_cb(void *ctx, const pm_audio_block *blk)
{
    AppRuntimeMediaSlot *s;

    (void)blk;
    s = (AppRuntimeMediaSlot *)ctx;
    return (s != NULL && s->stop_requested) ? PMEDIA_CALLBACK_STOP : PMEDIA_OK;
}

static DWORD WINAPI app_rt_media_slot_worker(LPVOID param)
{
    AppRuntimeMediaSlot *s;
    AppRuntimeMedia *m;
    AppMemMediaSrc mem_src;
    AppMediaSource *http_src;
    pm_source_callbacks src_cb;
    pm_open_options opts;
    pm_output_callbacks out_cb;
    pm_session session;
    pm_stream_info info;
    void *pkg_buf;
    unsigned int pkg_bytes;
    char json[256];
    int rc;

    s = (AppRuntimeMediaSlot *)param;
    m = s->owner;
    memset(&mem_src, 0, sizeof(mem_src));
    http_src = NULL;
    session = NULL;
    pkg_buf = NULL;
    pkg_bytes = 0;

    if (s->is_http) {
        http_src = AppMediaSource_OpenHttp(s->source_url, NULL, 30000UL);
        EnterCriticalSection(&s->lock);
        s->http_src = http_src;
        LeaveCriticalSection(&s->lock);
        if (http_src == NULL || AppMediaSource_GetCallbacks(http_src, &src_cb) != 0) {
            app_rt_media_enqueue(m, s->open_token.bridge_id, s->open_token.request_id,
                    0, 0, "{\"ok\":false,\"error\":\"Unable to open network audio source\"}");
            goto cleanup;
        }
    } else {
        PRuntimeManifestInfo minfo;
        char entry_url[1024];
        entry_url[0] = '\0';
        memset(&minfo, 0, sizeof(minfo));
        if (m->app == NULL ||
                AppRuntimeApp_ReadAlloc(m->app, NULL, s->source_url,
                APP_RUNTIME_MEDIA_MAX_PKG_BYTES, &pkg_buf, &pkg_bytes, NULL) != 0 ||
                pkg_buf == NULL || pkg_bytes == 0) {
            app_rt_media_enqueue(m, s->open_token.bridge_id, s->open_token.request_id,
                    0, 0, "{\"ok\":false,\"error\":\"Unable to read package audio resource\"}");
            goto cleanup;
        }
        mem_src.data = (unsigned char *)pkg_buf;
        mem_src.size = pkg_bytes;
        mem_src.pos = 0;
        memset(&src_cb, 0, sizeof(src_cb));
        src_cb.size = sizeof(src_cb);
        src_cb.context = &mem_src;
        src_cb.read = app_mem_read;
        src_cb.seek = app_mem_seek;
        src_cb.tell = app_mem_tell;
        src_cb.size_callback = app_mem_size;
    }

    memset(&out_cb, 0, sizeof(out_cb));
    out_cb.size = sizeof(out_cb);
    out_cb.context = s;
    out_cb.audio = app_rt_media_dummy_audio_cb;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.backend = PMEDIA_BACKEND_SOFT;
    opts.flags = PMEDIA_OPEN_STREAMING_IO | PMEDIA_OPEN_AUDIO_WAVEOUT;

    rc = s->api->pm_open(&src_cb, &opts, &out_cb, &session);
    if (rc != PMEDIA_OK || session == NULL) {
        _snprintf(json, sizeof(json) - 1,
                "{\"ok\":false,\"error\":\"Unsupported media format\",\"code\":%d}", rc);
        json[sizeof(json) - 1] = '\0';
        app_rt_media_enqueue(m, s->open_token.bridge_id, s->open_token.request_id, 0, 0, json);
        goto cleanup;
    }

    s->api->pm_set_volume(session, s->volume);
    s->api->pm_set_muted(session, s->muted);

    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    (void)s->api->pm_get_stream_info(session, &info);

    _snprintf(json, sizeof(json) - 1,
            "{\"ok\":true,\"handle\":%lu,\"durationMs\":%I64d,\"sampleRate\":%d,\"channels\":%d}",
            s->handle_id,
            info.duration_us > 0 ? (info.duration_us / 1000i64) : -1i64,
            info.sample_rate, info.channels);
    json[sizeof(json) - 1] = '\0';
    app_rt_media_enqueue(m, s->open_token.bridge_id, s->open_token.request_id, 0, 1, json);

    for (;;) {
        int do_stop;
        int do_play;
        int do_pause;
        int do_cmd_stop;
        int do_seek;
        pm_position seek_us;
        int do_vol;
        int vol_val;
        int do_mut;
        int mut_val;
        int is_playing;

        EnterCriticalSection(&s->lock);
        do_stop = s->stop_requested;
        do_play = s->cmd_play; s->cmd_play = 0;
        do_pause = s->cmd_pause; s->cmd_pause = 0;
        do_cmd_stop = s->cmd_stop; s->cmd_stop = 0;
        do_seek = s->cmd_seek; seek_us = s->cmd_seek_us; s->cmd_seek = 0;
        do_vol = s->cmd_volume; vol_val = s->cmd_volume_val; s->cmd_volume = 0;
        do_mut = s->cmd_muted; mut_val = s->cmd_muted_val; s->cmd_muted = 0;
        is_playing = s->playing;
        LeaveCriticalSection(&s->lock);

        if (do_stop) {
            break;
        }
        if (do_vol) {
            s->api->pm_set_volume(session, vol_val);
        }
        if (do_mut) {
            s->api->pm_set_muted(session, mut_val);
        }
        if (do_cmd_stop) {
            s->api->pm_pause(session);
            (void)s->api->pm_seek(session, 0);
            EnterCriticalSection(&s->lock);
            s->playing = 0;
            s->paused = 0;
            s->ended = 0;
            LeaveCriticalSection(&s->lock);
            _snprintf(json, sizeof(json) - 1,
                    "{\"type\":\"state\",\"handle\":%lu,\"state\":\"stopped\"}", s->handle_id);
            json[sizeof(json) - 1] = '\0';
            app_rt_media_emit_event(m, json);
            continue;
        }
        if (do_seek) {
            if (seek_us < 0) { seek_us = 0; }
            (void)s->api->pm_seek(session, seek_us);
            EnterCriticalSection(&s->lock);
            s->ended = 0;
            LeaveCriticalSection(&s->lock);
        }
        if (do_pause) {
            s->api->pm_pause(session);
            EnterCriticalSection(&s->lock);
            s->playing = 0;
            s->paused = 1;
            LeaveCriticalSection(&s->lock);
            _snprintf(json, sizeof(json) - 1,
                    "{\"type\":\"state\",\"handle\":%lu,\"state\":\"paused\"}", s->handle_id);
            json[sizeof(json) - 1] = '\0';
            app_rt_media_emit_event(m, json);
            continue;
        }
        if (do_play) {
            EnterCriticalSection(&s->lock);
            if (s->ended) {
                s->ended = 0;
                LeaveCriticalSection(&s->lock);
                (void)s->api->pm_seek(session, 0);
            } else {
                LeaveCriticalSection(&s->lock);
            }
            s->api->pm_resume(session);
            EnterCriticalSection(&s->lock);
            s->playing = 1;
            s->paused = 0;
            LeaveCriticalSection(&s->lock);
            _snprintf(json, sizeof(json) - 1,
                    "{\"type\":\"state\",\"handle\":%lu,\"state\":\"playing\"}", s->handle_id);
            json[sizeof(json) - 1] = '\0';
            app_rt_media_emit_event(m, json);
            is_playing = 1;
        }

        if (!is_playing) {
            WaitForSingleObject(s->wake_event, 200);
            continue;
        }

        rc = s->api->pm_pump(session, 0, 0);
        if (rc == PMEDIA_EOF) {
            if (s->loop && s->api->pm_seek(session, 0) == PMEDIA_OK) {
                continue;
            }
            EnterCriticalSection(&s->lock);
            s->playing = 0;
            s->ended = 1;
            LeaveCriticalSection(&s->lock);
            _snprintf(json, sizeof(json) - 1,
                    "{\"type\":\"ended\",\"handle\":%lu}", s->handle_id);
            json[sizeof(json) - 1] = '\0';
            app_rt_media_emit_event(m, json);
            continue;
        }
        if (rc == PMEDIA_WOULD_BLOCK) {
            WaitForSingleObject(s->wake_event, 15);
            continue;
        }
        if (rc < 0) {
            EnterCriticalSection(&s->lock);
            s->playing = 0;
            LeaveCriticalSection(&s->lock);
            _snprintf(json, sizeof(json) - 1,
                    "{\"type\":\"error\",\"handle\":%lu,\"code\":%d}", s->handle_id, rc);
            json[sizeof(json) - 1] = '\0';
            app_rt_media_emit_event(m, json);
            continue;
        }
    }

cleanup:
    if (session != NULL) {
        s->api->pm_stop(session);
        s->api->pm_close(session);
    }
    EnterCriticalSection(&s->lock);
    s->http_src = NULL;
    LeaveCriticalSection(&s->lock);
    if (http_src != NULL) {
        AppMediaSource_Close(http_src);
    }
    free(pkg_buf);
    return 0;
}

static void app_rt_media_close_slot(AppRuntimeMediaSlot *s)
{
    if (!s->used) {
        return;
    }
    EnterCriticalSection(&s->lock);
    s->stop_requested = 1;
    if (s->http_src != NULL) {
        AppMediaSource_Cancel(s->http_src);
    }
    if (s->wake_event != NULL) {
        SetEvent(s->wake_event);
    }
    LeaveCriticalSection(&s->lock);

    if (s->worker != NULL) {
        WaitForSingleObject(s->worker, 10000);
        CloseHandle(s->worker);
        s->worker = NULL;
    }
    if (s->wake_event != NULL) {
        CloseHandle(s->wake_event);
        s->wake_event = NULL;
    }
    DeleteCriticalSection(&s->lock);
    if (s->api != NULL) {
        AppMediaLoader_Release();
        s->api = NULL;
    }
    memset(s, 0, sizeof(*s));
}

static AppRuntimeMediaSlot *app_rt_media_find_slot(AppRuntimeMedia *m, unsigned long handle_id)
{
    int i;
    if (handle_id == 0) {
        return NULL;
    }
    for (i = 0; i < APP_RUNTIME_MEDIA_MAX_SLOTS; i++) {
        if (m->slots[i].used && m->slots[i].handle_id == handle_id) {
            return &m->slots[i];
        }
    }
    return NULL;
}

AppRuntimeMedia *AppRuntimeMedia_Create(AppRuntimeApp *app,
                                        unsigned long granted_permissions,
                                        HWND wake_hwnd,
                                        UINT wake_message)
{
    AppRuntimeMedia *m;

    m = (AppRuntimeMedia *)calloc(1, sizeof(*m));
    if (m == NULL) {
        return NULL;
    }
    m->app = app;
    m->granted_permissions = granted_permissions;
    m->wake_hwnd = wake_hwnd;
    m->wake_message = wake_message;
    InitializeCriticalSection(&m->queue_lock);
    return m;
}

void AppRuntimeMedia_SetWake(AppRuntimeMedia *media, HWND wake_hwnd, UINT wake_message)
{
    if (media == NULL) {
        return;
    }
    media->wake_hwnd = wake_hwnd;
    media->wake_message = wake_message;
}

int AppRuntimeMedia_Submit(AppRuntimeMedia *media,
                           const PBrowserServiceRequest *source)
{
    PJsonParseLimits limits;
    HANDLE root;
    const char *op;
    double num;
    int rc;

    if (media == NULL || source == NULL ||
            !(media->granted_permissions & PRUNTIME_PERMISSION_MEDIA)) {
        return 1;
    }
    root = NULL;
    limits.size = sizeof(limits);
    limits.version = 1;
    limits.max_bytes = 8192;
    limits.max_depth = 4;
    limits.max_tokens = 128;
    if (PJson_ParseEx(source->params_json, source->params_bytes, &limits, &root) != PJSON_PARSE_OK) {
        return 1;
    }
    if (PJson_GetType(root) != PJSON_TYPE_OBJECT) {
        PJson_Free(root);
        return 1;
    }
    op = PJson_GetString(root, "op");
    if (op == NULL) {
        PJson_Free(root);
        return 1;
    }

    rc = 1;
    if (!strcmp(op, "listen")) {
        PBrowserServiceToken prev;
        EnterCriticalSection(&media->queue_lock);
        prev = media->listener;
        media->listener = source->token;
        LeaveCriticalSection(&media->queue_lock);
        if (prev.request_id != 0) {
            app_rt_media_enqueue(media, prev.bridge_id, prev.request_id,
                    0, 1, "{\"replaced\":true}");
        }
        rc = 0;
    } else if (!strcmp(op, "open")) {
        const char *src_url;
        AppUrlSchemeKind scheme;
        const AppMediaApi *api;
        int slot_idx;
        AppRuntimeMediaSlot *s;

        src_url = PJson_GetString(root, "source");
        if (src_url == NULL || src_url[0] == '\0' || strlen(src_url) >= 1024) {
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 0, "{\"ok\":false,\"error\":\"Invalid media source\"}");
            rc = 0;
        } else {
            scheme = AppUrlRouter_ClassifyScheme(src_url);
            if ((scheme == APP_URL_SCHEME_HTTP || scheme == APP_URL_SCHEME_HTTPS) &&
                    !(media->granted_permissions & PRUNTIME_PERMISSION_HTTP)) {
                app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                        0, 0, "{\"ok\":false,\"error\":\"network.http permission required\"}");
                rc = 0;
            } else if (scheme != APP_URL_SCHEME_APP &&
                    scheme != APP_URL_SCHEME_RELATIVE &&
                    scheme != APP_URL_SCHEME_HTTP &&
                    scheme != APP_URL_SCHEME_HTTPS) {
                app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                        0, 0, "{\"ok\":false,\"error\":\"Unsupported source scheme\"}");
                rc = 0;
            } else {
                for (slot_idx = 0; slot_idx < APP_RUNTIME_MEDIA_MAX_SLOTS; slot_idx++) {
                    if (!media->slots[slot_idx].used) { break; }
                }
                if (slot_idx == APP_RUNTIME_MEDIA_MAX_SLOTS) {
                    app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                            0, 0, "{\"ok\":false,\"error\":\"Media handle limit reached (max 2)\"}");
                    rc = 0;
                } else {
                    api = AppMediaLoader_Acquire();
                    if (api == NULL) {
                        app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                                0, 0, "{\"ok\":false,\"error\":\"positron_media.dll unavailable\"}");
                        rc = 0;
                    } else {
                        s = &media->slots[slot_idx];
                        memset(s, 0, sizeof(*s));
                        s->used = 1;
                        s->handle_id = ++media->next_handle;
                        s->owner = media;
                        s->api = api;
                        s->open_token = source->token;
                        s->is_http = (scheme == APP_URL_SCHEME_HTTP || scheme == APP_URL_SCHEME_HTTPS) ? 1 : 0;
                        strcpy(s->source_url, src_url);
                        s->volume = PMEDIA_VOLUME_MAX;
                        if (PJson_GetBool(root, "loop") == 1) { s->loop = 1; }
                        if (PJson_GetDouble(root, "volume", &num) && num >= 0.0 && num <= 1.0) {
                            s->volume = (int)(num * (double)PMEDIA_VOLUME_MAX + 0.5);
                        }
                        InitializeCriticalSection(&s->lock);
                        s->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
                        if (s->wake_event == NULL) {
                            app_rt_media_close_slot(s);
                            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                                    0, 0, "{\"ok\":false,\"error\":\"Out of memory\"}");
                        } else {
                            s->worker = CreateThread(NULL, 0, app_rt_media_slot_worker, s, 0, NULL);
                            if (s->worker == NULL) {
                                app_rt_media_close_slot(s);
                                app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                                        0, 0, "{\"ok\":false,\"error\":\"Worker thread failed\"}");
                            }
                        }
                        rc = 0;
                    }
                }
            }
        }
    } else if (PJson_GetDouble(root, "handle", &num) && num >= 1.0 && num <= 2147483647.0) {
        AppRuntimeMediaSlot *s;
        s = app_rt_media_find_slot(media, (unsigned long)num);
        if (s == NULL) {
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 0, "{\"ok\":false,\"error\":\"Invalid media handle\"}");
            rc = 0;
        } else if (!strcmp(op, "play")) {
            EnterCriticalSection(&s->lock);
            s->cmd_play = 1;
            SetEvent(s->wake_event);
            LeaveCriticalSection(&s->lock);
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 1, "{\"ok\":true}");
            rc = 0;
        } else if (!strcmp(op, "pause")) {
            EnterCriticalSection(&s->lock);
            s->cmd_pause = 1;
            SetEvent(s->wake_event);
            LeaveCriticalSection(&s->lock);
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 1, "{\"ok\":true}");
            rc = 0;
        } else if (!strcmp(op, "stop")) {
            EnterCriticalSection(&s->lock);
            s->cmd_stop = 1;
            SetEvent(s->wake_event);
            LeaveCriticalSection(&s->lock);
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 1, "{\"ok\":true}");
            rc = 0;
        } else if (!strcmp(op, "seek")) {
            double pos_ms;
            if (PJson_GetDouble(root, "positionMs", &pos_ms) && pos_ms >= 0.0) {
                EnterCriticalSection(&s->lock);
                s->cmd_seek = 1;
                s->cmd_seek_us = (pm_position)(pos_ms * 1000.0);
                SetEvent(s->wake_event);
                LeaveCriticalSection(&s->lock);
                app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                        0, 1, "{\"ok\":true}");
            } else {
                app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                        0, 0, "{\"ok\":false,\"error\":\"Invalid positionMs\"}");
            }
            rc = 0;
        } else if (!strcmp(op, "setVolume")) {
            double vol;
            EnterCriticalSection(&s->lock);
            if (PJson_GetDouble(root, "volume", &vol) && vol >= 0.0 && vol <= 1.0) {
                s->cmd_volume = 1;
                s->cmd_volume_val = (int)(vol * (double)PMEDIA_VOLUME_MAX + 0.5);
            }
            if (PJson_GetObject(root, "muted") != NULL) {
                int mv = PJson_GetBool(root, "muted");
                if (mv == 0 || mv == 1) {
                    s->cmd_muted = 1;
                    s->cmd_muted_val = mv;
                }
            }
            SetEvent(s->wake_event);
            LeaveCriticalSection(&s->lock);
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 1, "{\"ok\":true}");
            rc = 0;
        } else if (!strcmp(op, "close")) {
            app_rt_media_close_slot(s);
            app_rt_media_enqueue(media, source->token.bridge_id, source->token.request_id,
                    0, 1, "{\"ok\":true}");
            rc = 0;
        }
    }

    PJson_Free(root);
    return rc;
}

void AppRuntimeMedia_Cancel(AppRuntimeMedia *media,
                            unsigned long bridge_id,
                            unsigned long request_id)
{
    if (media == NULL) {
        return;
    }
    EnterCriticalSection(&media->queue_lock);
    if (media->listener.bridge_id == bridge_id &&
            media->listener.request_id == request_id) {
        memset(&media->listener, 0, sizeof(media->listener));
    }
    LeaveCriticalSection(&media->queue_lock);
}

const AppRuntimeMediaMessage *AppRuntimeMedia_Peek(AppRuntimeMedia *media)
{
    const AppRuntimeMediaMessage *msg;

    if (media == NULL) {
        return NULL;
    }
    EnterCriticalSection(&media->queue_lock);
    msg = media->q_count > 0 ? &media->queue[media->q_head] : NULL;
    LeaveCriticalSection(&media->queue_lock);
    return msg;
}

void AppRuntimeMedia_Consume(AppRuntimeMedia *media)
{
    if (media == NULL) {
        return;
    }
    EnterCriticalSection(&media->queue_lock);
    if (media->q_count > 0) {
        media->q_head = (media->q_head + 1) % APP_RUNTIME_MEDIA_QUEUE_CAP;
        media->q_count--;
    }
    LeaveCriticalSection(&media->queue_lock);
}

int AppRuntimeMedia_HasActiveWork(AppRuntimeMedia *media)
{
    int i;
    int active;

    if (media == NULL) {
        return 0;
    }
    EnterCriticalSection(&media->queue_lock);
    active = media->q_count > 0 ? 1 : 0;
    LeaveCriticalSection(&media->queue_lock);
    if (active) {
        return 1;
    }
    for (i = 0; i < APP_RUNTIME_MEDIA_MAX_SLOTS; i++) {
        if (media->slots[i].used) {
            return 1;
        }
    }
    return 0;
}

void AppRuntimeMedia_Destroy(AppRuntimeMedia *media)
{
    int i;

    if (media == NULL) {
        return;
    }
    EnterCriticalSection(&media->queue_lock);
    media->destroyed = 1;
    memset(&media->listener, 0, sizeof(media->listener));
    LeaveCriticalSection(&media->queue_lock);

    for (i = 0; i < APP_RUNTIME_MEDIA_MAX_SLOTS; i++) {
        app_rt_media_close_slot(&media->slots[i]);
    }
    DeleteCriticalSection(&media->queue_lock);
    free(media);
}
