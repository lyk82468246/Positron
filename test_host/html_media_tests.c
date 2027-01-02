/* Offline public-ABI consumer: HTML5 <audio>/<video> Core layout/enumeration and Browser HTMLMediaElement bridge assertions. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "positron_core.h"
#include "positron_browser.h"

static char g_html_media_error[512];

typedef struct hm_bridge_ctx {
    HANDLE doc;
    int cmd_count;
    unsigned int next_listener;
    char last_id[64];
    char last_op[32];
    char last_str[256];
    double last_num;
    int paused;
    int ended;
    int muted;
    double volume;
    double current_time;
    double duration;
    char current_src[256];
} hm_bridge_ctx;

static int hm_dom_get_relation(void *pw, const char *id, unsigned int relation,
        unsigned int index, char *out_value, int out_capacity,
        int *out_bytes, int *out_number)
{
    hm_bridge_ctx *c;
    PCoreMediaElementInfo mi;
    const char *tag;
    int len;

    (void)index;
    if (out_bytes != NULL) { *out_bytes = 0; }
    if (out_number != NULL) { *out_number = 0; }
    if (relation != PBROWSER_SCRIPT_NODE_RELATION_TAG_NAME) {
        return 2;
    }
    c = (hm_bridge_ctx *)pw;
    memset(&mi, 0, sizeof(mi));
    mi.size = sizeof(mi);
    mi.version = PCORE_MEDIA_ELEMENT_VERSION;
    if (PCore_MediaElementInfoById(c->doc, id, &mi) != 0) {
        return 2;
    }
    tag = mi.kind == PCORE_MEDIA_KIND_VIDEO ? "VIDEO" : "AUDIO";
    len = (int)strlen(tag);
    if (out_bytes != NULL) { *out_bytes = len; }
    if (out_value != NULL && out_capacity > len) {
        strcpy(out_value, tag);
    }
    return 0;
}

static int hm_dom_get_text(void *pw, const char *id, char *out, int cap, int *out_len)
{
    (void)pw; (void)id;
    if (out_len != NULL) { *out_len = 0; }
    if (out != NULL && cap > 0) { out[0] = '\0'; }
    return 0;
}

static int hm_dom_has_id(void *pw, const char *id)
{
    hm_bridge_ctx *c;
    PCoreMediaElementInfo mi;

    c = (hm_bridge_ctx *)pw;
    memset(&mi, 0, sizeof(mi));
    mi.size = sizeof(mi);
    mi.version = PCORE_MEDIA_ELEMENT_VERSION;
    return PCore_MediaElementInfoById(c->doc, id, &mi) == 0 ? 1 : 0;
}

static unsigned int hm_add_listener(void *pw, const char *element_id,
        const char *event_type, int capture)
{
    hm_bridge_ctx *c;
    (void)element_id; (void)event_type; (void)capture;
    c = (hm_bridge_ctx *)pw;
    return ++c->next_listener;
}

static int hm_remove_listener(void *pw, unsigned int listener)
{
    (void)pw; (void)listener;
    return 1;
}

static int hm_media_command(void *pw, const char *id, const char *op,
                            const char *str_arg, double num_arg)
{
    hm_bridge_ctx *c;

    c = (hm_bridge_ctx *)pw;
    c->cmd_count++;
    _snprintf(c->last_id, sizeof(c->last_id) - 1, "%s", id ? id : "");
    c->last_id[sizeof(c->last_id) - 1] = '\0';
    _snprintf(c->last_op, sizeof(c->last_op) - 1, "%s", op ? op : "");
    c->last_op[sizeof(c->last_op) - 1] = '\0';
    _snprintf(c->last_str, sizeof(c->last_str) - 1, "%s", str_arg ? str_arg : "");
    c->last_str[sizeof(c->last_str) - 1] = '\0';
    c->last_num = num_arg;
    if (strcmp(op, "play") == 0) { c->paused = 0; c->ended = 0; return 0; }
    if (strcmp(op, "pause") == 0) { c->paused = 1; return 0; }
    if (strcmp(op, "load") == 0) { c->paused = 1; c->current_time = 0.0; return 0; }
    if (strcmp(op, "seek") == 0) { c->current_time = num_arg; return 0; }
    if (strcmp(op, "setVolume") == 0) { c->volume = num_arg; return 0; }
    if (strcmp(op, "setMuted") == 0) { c->muted = num_arg != 0.0 ? 1 : 0; return 0; }
    if (strcmp(op, "setSrc") == 0) {
        _snprintf(c->current_src, sizeof(c->current_src) - 1, "%s", str_arg ? str_arg : "");
        c->current_src[sizeof(c->current_src) - 1] = '\0';
        return 0;
    }
    return -1;
}

static int hm_media_get_state(void *pw, const char *id, PBrowserMediaState *out_state)
{
    hm_bridge_ctx *c;

    (void)id;
    c = (hm_bridge_ctx *)pw;
    out_state->paused = c->paused;
    out_state->ended = c->ended;
    out_state->muted = c->muted;
    out_state->ready_state = 4;
    out_state->network_state = 1;
    out_state->video_width = 320;
    out_state->video_height = 240;
    out_state->volume = c->volume;
    out_state->current_time = c->current_time;
    out_state->duration = c->duration;
    strcpy(out_state->current_src, c->current_src);
    return 0;
}

#define HM_CHECK(cond, msg) do { if (!(cond)) { \
    const char *serr = session != NULL ? PBrowser_ScriptSessionGetError(session) : ""; \
    _snprintf(g_html_media_error, sizeof(g_html_media_error), "%s (line=%d%s%s)", (msg), __LINE__, \
        (serr != NULL && serr[0] != '\0') ? ", err=" : "", \
        (serr != NULL && serr[0] != '\0') ? serr : ""); \
    g_html_media_error[sizeof(g_html_media_error) - 1] = '\0'; \
    goto done; } } while (0)

BOOL test1407_html_media_contract(void)
{
    HANDLE doc;
    HANDLE cap_doc;
    HANDLE session;
    PCoreMediaElementInfo mi;
    PBrowserScriptDomReadCallbacks dom_read;
    PBrowserScriptDomRelationCallbacks dom_rel;
    PBrowserScriptEventCallbacks ev_cbs;
    PBrowserScriptMediaCallbacks media_cbs;
    hm_bridge_ctx ctx;
    int ok;

    doc = NULL;
    cap_doc = NULL;
    session = NULL;
    ok = 0;
    g_html_media_error[0] = '\0';

    /* ---- 1. Core HTML5 <video>/<audio>/<source> layout & enumeration ---- */
    {
        static const char html[] =
            "<!doctype html><html><body style='margin:0'>"
            "<video id='vdef' controls poster='cover.jpg'>"
            "<source src='clip.mp4' type='video/mp4'>Fallback text</video>"
            "<video id='vdim' width='320' height='180' loop muted src='direct.mp4'></video>"
            "<video id='vcss' style='width:200px;height:100px' autoplay preload='none' src='css.mp4'></video>"
            "<audio id='ahid' src='sfx.wav'></audio>"
            "<audio id='actl' controls><source src='song.mp3' type='audio/mpeg'></audio>"
            "</body></html>";

        PCore_SetDeviceViewport(480, 640, 96);
        doc = PCore_ParseHTML(html, (int)strlen(html));
        HM_CHECK(doc != NULL, "parse media HTML");
        HM_CHECK(PCore_StyleDocument(doc, NULL) == 0, "style media HTML");
        HM_CHECK(PCore_LayoutDocument(doc, 480, 640) == 0, "layout media HTML");
        HM_CHECK(PCore_MediaElementCount(doc) == 5, "enumerated 5 media elements");

        /* vdef: default 300x150, <source> selected, poster, controls flag */
        memset(&mi, 0, sizeof(mi)); mi.size = sizeof(mi); mi.version = PCORE_MEDIA_ELEMENT_VERSION;
        HM_CHECK(PCore_MediaElementInfo(doc, 0, &mi) == 0, "query index 0");
        HM_CHECK(mi.kind == PCORE_MEDIA_KIND_VIDEO && strcmp(mi.id, "vdef") == 0 &&
                strcmp(mi.src, "clip.mp4") == 0 && strcmp(mi.mime_type, "video/mp4") == 0 &&
                strcmp(mi.poster, "cover.jpg") == 0 &&
                (mi.flags & PCORE_MEDIA_FLAG_CONTROLS) != 0 &&
                mi.w == 300 && mi.h == 150,
                "vdef default 300x150 + <source> + poster");

        /* vdim: presentational width=320 height=180 + loop|muted */
        memset(&mi, 0, sizeof(mi)); mi.size = sizeof(mi); mi.version = PCORE_MEDIA_ELEMENT_VERSION;
        HM_CHECK(PCore_MediaElementInfoById(doc, "vdim", &mi) == 0, "query vdim by id");
        HM_CHECK(mi.kind == PCORE_MEDIA_KIND_VIDEO && strcmp(mi.src, "direct.mp4") == 0 &&
                (mi.flags & (PCORE_MEDIA_FLAG_LOOP | PCORE_MEDIA_FLAG_MUTED)) ==
                (PCORE_MEDIA_FLAG_LOOP | PCORE_MEDIA_FLAG_MUTED) &&
                mi.w == 320 && mi.h == 180,
                "vdim presentational 320x180 + loop/muted");

        /* vcss: author CSS overrides UA default + autoplay + preload=none */
        memset(&mi, 0, sizeof(mi)); mi.size = sizeof(mi); mi.version = PCORE_MEDIA_ELEMENT_VERSION;
        HM_CHECK(PCore_MediaElementInfoById(doc, "vcss", &mi) == 0, "query vcss by id");
        HM_CHECK(mi.w == 200 && mi.h == 100 &&
                (mi.flags & (PCORE_MEDIA_FLAG_AUTOPLAY | PCORE_MEDIA_FLAG_PRELOAD_NONE)) ==
                (PCORE_MEDIA_FLAG_AUTOPLAY | PCORE_MEDIA_FLAG_PRELOAD_NONE),
                "vcss author CSS 200x100 + autoplay/preload");

        /* ahid: <audio> without controls has 0x0 geometry but is still enumerated */
        memset(&mi, 0, sizeof(mi)); mi.size = sizeof(mi); mi.version = PCORE_MEDIA_ELEMENT_VERSION;
        HM_CHECK(PCore_MediaElementInfoById(doc, "ahid", &mi) == 0, "query ahid by id");
        HM_CHECK(mi.kind == PCORE_MEDIA_KIND_AUDIO && strcmp(mi.src, "sfx.wav") == 0 &&
                (mi.flags & PCORE_MEDIA_FLAG_CONTROLS) == 0 && mi.w == 0 && mi.h == 0,
                "ahid display:none 0x0 still enumerated");

        /* actl: <audio controls> has default 240x36 + <source> */
        memset(&mi, 0, sizeof(mi)); mi.size = sizeof(mi); mi.version = PCORE_MEDIA_ELEMENT_VERSION;
        HM_CHECK(PCore_MediaElementInfoById(doc, "actl", &mi) == 0, "query actl by id");
        HM_CHECK(mi.kind == PCORE_MEDIA_KIND_AUDIO && strcmp(mi.src, "song.mp3") == 0 &&
                strcmp(mi.mime_type, "audio/mpeg") == 0 &&
                (mi.flags & PCORE_MEDIA_FLAG_CONTROLS) != 0 &&
                mi.w == 240 && mi.h == 36,
                "actl audio controls 240x36");

        /* Out-of-range / invalid struct fail closed. */
        HM_CHECK(PCore_MediaElementInfo(doc, 5, &mi) != 0, "index out of range rejected");
        HM_CHECK(PCore_MediaElementInfoById(doc, "missing", &mi) != 0, "missing id rejected");
    }

    /* ---- 2. Core hard cap enforcement (PCORE_MEDIA_ELEMENT_MAX == 8) ---- */
    {
        static const char cap_html[] =
            "<html><body>"
            "<audio id='a1'></audio><audio id='a2'></audio><audio id='a3'></audio><audio id='a4'></audio>"
            "<audio id='a5'></audio><audio id='a6'></audio><audio id='a7'></audio><audio id='a8'></audio>"
            "<audio id='a9'></audio><video id='v10'></video><video id='v11'></video><video id='v12'></video>"
            "</body></html>";
        cap_doc = PCore_ParseHTML(cap_html, (int)strlen(cap_html));
        HM_CHECK(cap_doc != NULL && PCore_MediaElementCount(cap_doc) == PCORE_MEDIA_ELEMENT_MAX,
                "hard cap at PCORE_MEDIA_ELEMENT_MAX == 8");
        PCore_FreeDocument(cap_doc);
        cap_doc = NULL;
    }

    /* ---- 3. Browser bounded HTMLMediaElement JS bridge & event dispatch ---- */
    {
        static const char js_test[] =
            "var v = document.getElementById('vdim');"
            "if (!v) throw new Error('missing vdim');"
            "if (v.canPlayType('audio/mpeg') !== 'probably') throw new Error('mp3 canPlayType');"
            "if (v.canPlayType('video/mp4; codecs=\"avc1.42E01E\"') !== 'probably') throw new Error('h264 canPlayType');"
            "if (v.canPlayType('video/webm; codecs=\"vp9\"') !== '') throw new Error('vp9 must be unsupported');"
            "if (!v.paused || v.videoWidth !== 320 || v.videoHeight !== 240) throw new Error('initial state');"
            "if (v.duration !== 42.5) throw new Error('duration');"
            "var playOk = false;"
            "v.play().then(function(){ playOk = true; });"
            "if (!playOk || v.paused) throw new Error('play failed');"
            "v.currentTime = 12.25;"
            "if (Math.abs(v.currentTime - 12.25) > 0.01) throw new Error('seek failed');"
            "v.volume = 0.5; v.muted = true;"
            "if (Math.abs(v.volume - 0.5) > 0.01 || !v.muted) throw new Error('volume/mute failed');"
            "v.pause();"
            "if (!v.paused) throw new Error('pause failed');"
            "window.__evLog = [];"
            "v.addEventListener('timeupdate', function(ev){ window.__evLog.push(ev.type); });"
            "v.onended = function(ev){ window.__evLog.push('on:' + ev.type); };";
        static const char js_verify_ev[] =
            "if (!window.__evLog || window.__evLog.length !== 2 || "
            "window.__evLog[0] !== 'timeupdate' || window.__evLog[1] !== 'on:ended') "
            "throw new Error('media event log mismatch: ' + JSON.stringify(window.__evLog));";

        memset(&ctx, 0, sizeof(ctx));
        ctx.doc = doc;
        ctx.paused = 1;
        ctx.volume = 1.0;
        ctx.duration = 42.5;
        strcpy(ctx.current_src, "https://example.com/direct.mp4");

        session = PBrowser_ScriptSessionCreate(5000);
        HM_CHECK(session != NULL, "create script session");
        memset(&dom_read, 0, sizeof(dom_read));
        dom_read.size = sizeof(dom_read);
        dom_read.pw = &ctx;
        dom_read.has_element = hm_dom_has_id;
        dom_read.get_text = hm_dom_get_text;
        HM_CHECK(PBrowser_ScriptSessionRegisterDomReadCallbacks(session, &dom_read) == 0,
                "register dom read callbacks");
        memset(&dom_rel, 0, sizeof(dom_rel));
        dom_rel.size = sizeof(dom_rel);
        dom_rel.pw = &ctx;
        dom_rel.get_relation = hm_dom_get_relation;
        HM_CHECK(PBrowser_ScriptSessionRegisterDomRelationCallbacks(session, &dom_rel) == 0,
                "register dom relation callbacks");
        memset(&ev_cbs, 0, sizeof(ev_cbs));
        ev_cbs.size = sizeof(ev_cbs);
        ev_cbs.pw = &ctx;
        ev_cbs.add_listener = hm_add_listener;
        ev_cbs.remove_listener = hm_remove_listener;
        HM_CHECK(PBrowser_ScriptSessionRegisterEventCallbacks(session, &ev_cbs) == 0,
                "register event callbacks");
        memset(&media_cbs, 0, sizeof(media_cbs));
        media_cbs.size = sizeof(media_cbs);
        media_cbs.version = PBROWSER_MEDIA_CALLBACKS_VERSION;
        media_cbs.pw = &ctx;
        media_cbs.command = hm_media_command;
        media_cbs.get_state = hm_media_get_state;
        HM_CHECK(PBrowser_ScriptSessionRegisterMediaCallbacks(session, &media_cbs) == 0,
                "register media callbacks before bootstrap");
        HM_CHECK(PBrowser_ScriptSessionRegisterMediaCallbacks(session, &media_cbs) != 0,
                "duplicate media callbacks registration rejected");
        HM_CHECK(PBrowser_ScriptSessionEvaluateBootstrap(session) == 0,
                "bootstrap script session with media bridge");
        HM_CHECK(PBrowser_ScriptSessionEvaluate(session, js_test, (int)strlen(js_test)) == 0,
                "HTMLMediaElement JS properties/methods");
        HM_CHECK(ctx.cmd_count >= 5 && strcmp(ctx.last_op, "pause") == 0,
                "host received media commands");

        /* Dispatch allowlisted media events + fail-closed reject invalid event. */
        HM_CHECK(PBrowser_ScriptSessionDispatchMediaEvent(session, "vdim", "timeupdate") == 0,
                "dispatch timeupdate");
        HM_CHECK(PBrowser_ScriptSessionDispatchMediaEvent(session, "vdim", "ended") == 0,
                "dispatch ended");
        HM_CHECK(PBrowser_ScriptSessionDispatchMediaEvent(session, "vdim", "not_a_media_event") != 0,
                "unknown media event rejected");
        HM_CHECK(PBrowser_ScriptSessionEvaluate(session, js_verify_ev, (int)strlen(js_verify_ev)) == 0,
                "JS observed timeupdate and onended");

        PBrowser_ScriptSessionDestroy(session);
        session = NULL;
    }

    ok = 1;
done:
    if (session != NULL) { PBrowser_ScriptSessionDestroy(session); }
    if (cap_doc != NULL) { PCore_FreeDocument(cap_doc); }
    if (doc != NULL) { PCore_FreeDocument(doc); }
    return ok ? TRUE : FALSE;
}

const char *test1407_html_media_last_error(void)
{
    return g_html_media_error;
}
