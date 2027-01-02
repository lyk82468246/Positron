/* Offline public-ABI consumer: Runtime API v4 media.playback permission & Browser service bridge assertions. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "positron_runtime.h"
#include "positron_browser.h"

static char g_rtv4_error[512];

static int rtv4_create_manifest(const char *json, PRuntimeManifestHandle *out_manifest)
{
    return PRuntime_ManifestCreate(json, (unsigned int)strlen(json), out_manifest);
}

typedef struct rtv4_svc_ctx {
    int submits;
    int cancels;
    PBrowserServiceToken last_token;
    char last_method[64];
    char last_params[256];
} rtv4_svc_ctx;

static int rtv4_svc_submit(void *pw, const PBrowserServiceRequest *req)
{
    rtv4_svc_ctx *c;

    c = (rtv4_svc_ctx *)pw;
    c->submits++;
    c->last_token = req->token;
    _snprintf(c->last_method, sizeof(c->last_method) - 1, "%s", req->method ? req->method : "");
    c->last_method[sizeof(c->last_method) - 1] = '\0';
    if (req->params_json && req->params_bytes < sizeof(c->last_params)) {
        memcpy(c->last_params, req->params_json, req->params_bytes);
        c->last_params[req->params_bytes] = '\0';
    }
    return 0;
}

static void rtv4_svc_cancel(void *pw, const PBrowserServiceToken *token)
{
    rtv4_svc_ctx *c;

    (void)token;
    c = (rtv4_svc_ctx *)pw;
    c->cancels++;
}

#define RTV4_CHECK(cond, msg) do { if (!(cond)) { \
    _snprintf(g_rtv4_error, sizeof(g_rtv4_error), "%s (line=%d)", (msg), __LINE__); \
    goto done; } } while (0)

BOOL test1408_runtime_v4_media_contract(void)
{
    PRuntimeManifestHandle m;
    PRuntimeManifestInfo info;
    unsigned int api_ver;
    unsigned int icon_len;
    char icon_path[256];
    HANDLE session;
    PBrowserServiceOptionsEx opts_ex;
    rtv4_svc_ctx svc;
    const char *methods[2];
    unsigned long delivered;
    int ok;

    m = NULL;
    session = NULL;
    ok = 0;
    g_rtv4_error[0] = '\0';

    /* ---- 1. Valid v4 browser-mode manifest with media.playback alone ---- */
    {
        const char *j =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":4,"
            "\"id\":\"com.example.podcast\",\"name\":\"Podcast\",\"version\":1,"
            "\"entry\":\"index.html\",\"permissions\":[\"media.playback\"],"
            "\"migrations\":[]}";
        RTV4_CHECK(rtv4_create_manifest(j, &m) == PRUNTIME_OK && m != NULL,
                "v4 browser media.playback accepted");
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info); info.version = PRUNTIME_VERSION;
        api_ver = 0;
        RTV4_CHECK(PRuntime_ManifestGetInfo(m, &info) == PRUNTIME_OK &&
                info.requested_permissions == PRUNTIME_PERMISSION_MEDIA,
                "v4 requested_permissions == MEDIA");
        RTV4_CHECK(PRuntime_ManifestGetApiVersion(m, &api_ver) == PRUNTIME_OK &&
                api_ver == PRUNTIME_API_VERSION_4 &&
                PRuntime_ManifestGetLaunchMode(m) == PRUNTIME_LAUNCH_BROWSER,
                "v4 api version & browser launch mode exact");
        RTV4_CHECK(PRuntime_ManifestClose(&m) == PRUNTIME_OK && m == NULL, "close v4 manifest");
    }

    /* ---- 2. Valid v4 standalone manifest with ALL 5 permissions + icon ---- */
    {
        const char *j =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":4,"
            "\"id\":\"com.example.player\",\"name\":\"Player\",\"version\":2,"
            "\"entry\":\"index.html\",\"launchMode\":\"standalone\","
            "\"icon\":\"assets/icon.ico\","
            "\"permissions\":[\"storage.sql\",\"network.http\",\"clipboard.write\","
            "\"ui.softkeys\",\"media.playback\"],\"migrations\":[]}";
        RTV4_CHECK(rtv4_create_manifest(j, &m) == PRUNTIME_OK && m != NULL,
                "v4 standalone all-permissions manifest accepted");
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info); info.version = PRUNTIME_VERSION;
        api_ver = 0; icon_len = 0; icon_path[0] = '\0';
        RTV4_CHECK(PRuntime_ManifestGetInfo(m, &info) == PRUNTIME_OK &&
                info.requested_permissions == PRUNTIME_PERMISSION_ALL &&
                PRuntime_ManifestGetApiVersion(m, &api_ver) == PRUNTIME_OK &&
                api_ver == PRUNTIME_API_VERSION_4 &&
                PRuntime_ManifestGetLaunchMode(m) == PRUNTIME_LAUNCH_STANDALONE &&
                PRuntime_ManifestGetIconPath(m, icon_path, sizeof(icon_path), &icon_len) == PRUNTIME_OK &&
                strcmp(icon_path, "assets/icon.ico") == 0,
                "v4 standalone all permissions + icon exact");
        RTV4_CHECK(PRuntime_ManifestClose(&m) == PRUNTIME_OK, "close v4 standalone manifest");
    }

    /* ---- 3. Fail-closed checks: media.playback rejected on v1/v2/v3 ---- */
    {
        const char *j1 =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":1,\"id\":\"a.b\",\"name\":\"A\",\"version\":1,"
            "\"entry\":\"index.html\",\"permissions\":[\"media.playback\"],\"migrations\":[]}";
        const char *j2 =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":2,\"id\":\"a.b\",\"name\":\"A\",\"version\":1,"
            "\"entry\":\"index.html\",\"permissions\":[\"media.playback\"],\"migrations\":[]}";
        const char *j3 =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":3,\"id\":\"a.b\",\"name\":\"A\",\"version\":1,"
            "\"entry\":\"index.html\",\"permissions\":[\"media.playback\"],\"migrations\":[]}";
        const char *jdup =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":4,\"id\":\"a.b\",\"name\":\"A\",\"version\":1,"
            "\"entry\":\"index.html\",\"permissions\":[\"media.playback\",\"media.playback\"],\"migrations\":[]}";
        const char *jv5 =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":5,\"id\":\"a.b\",\"name\":\"A\",\"version\":1,"
            "\"entry\":\"index.html\",\"permissions\":[],\"migrations\":[]}";
        const char *jsoft_browser =
            "{\"manifestVersion\":1,\"runtimeApiVersion\":4,\"id\":\"a.b\",\"name\":\"A\",\"version\":1,"
            "\"entry\":\"index.html\",\"launchMode\":\"browser\",\"permissions\":[\"ui.softkeys\",\"media.playback\"],\"migrations\":[]}";

        RTV4_CHECK(rtv4_create_manifest(j1, &m) == PRUNTIME_UNSUPPORTED && m == NULL, "v1 rejects media.playback");
        RTV4_CHECK(rtv4_create_manifest(j2, &m) == PRUNTIME_UNSUPPORTED && m == NULL, "v2 rejects media.playback");
        RTV4_CHECK(rtv4_create_manifest(j3, &m) == PRUNTIME_UNSUPPORTED && m == NULL, "v3 rejects media.playback");
        RTV4_CHECK(rtv4_create_manifest(jdup, &m) == PRUNTIME_INVALID && m == NULL, "v4 rejects duplicate media.playback");
        RTV4_CHECK(rtv4_create_manifest(jv5, &m) == PRUNTIME_UNSUPPORTED && m == NULL, "v5 unknown version rejected");
        RTV4_CHECK(rtv4_create_manifest(jsoft_browser, &m) == PRUNTIME_INVALID && m == NULL, "v4 browser rejects ui.softkeys");
    }

    /* ---- 4. Browser PBrowser_ScriptSessionRegisterServicesEx media.playback bridge contract ---- */
    {
        const char *js_req =
            "window.__mediaResult = null; window.__mediaEvents = [];"
            "window.__tok = PositronServices.request('media.playback',"
            " {op:'open', source:'app://audio/beep.wav', loop:false, volume:0.5},"
            " function(ok, res) { window.__mediaResult = {ok: ok, res: res}; },"
            " function(ev) { window.__mediaEvents.push(ev); });";
        const char *js_check =
            "if (!window.__mediaResult || !window.__mediaResult.ok || "
            "window.__mediaResult.res.handle !== 1 || window.__mediaEvents.length !== 1 || "
            "window.__mediaEvents[0].type !== 'state') { throw new Error('media bridge mismatch'); }";

        session = PBrowser_ScriptSessionCreate(5000);
        RTV4_CHECK(session != NULL, "create script session");
        RTV4_CHECK(PBrowser_ScriptSessionEvaluateBootstrap(session) == 0, "bootstrap script session");

        memset(&svc, 0, sizeof(svc));
        methods[0] = "media.playback";
        memset(&opts_ex, 0, sizeof(opts_ex));
        opts_ex.size = sizeof(opts_ex);
        opts_ex.version = 2;
        opts_ex.tab_id = 42;
        opts_ex.page_generation = 7;
        opts_ex.methods = methods;
        opts_ex.method_count = 1;
        opts_ex.submit = rtv4_svc_submit;
        opts_ex.cancel = rtv4_svc_cancel;
        opts_ex.pw = &svc;
        opts_ex.max_request_json_bytes = 65536;
        opts_ex.max_response_json_bytes = 65536;
        opts_ex.max_queued_events = 32;

        RTV4_CHECK(PBrowser_ScriptSessionRegisterServicesEx(session, &opts_ex) == PBROWSER_OK,
                "register media.playback service");
        RTV4_CHECK(PBrowser_ScriptSessionEvaluate(session, js_req, (int)strlen(js_req)) == 0,
                "evaluate media.playback request");
        RTV4_CHECK(svc.submits == 1 && strcmp(svc.last_method, "media.playback") == 0 &&
                strstr(svc.last_params, "beep.wav") != NULL,
                "media.playback request received by host");

        /* Push an event + completion and pump on owner thread. */
        {
            const char *ev_json = "{\"type\":\"state\",\"handle\":1,\"state\":\"playing\"}";
            const char *done_json = "{\"ok\":true,\"handle\":1,\"durationMs\":500,\"sampleRate\":8000,\"channels\":1}";
            RTV4_CHECK(PBrowser_ScriptSessionEmitServiceEvent(session, &svc.last_token,
                    ev_json, (unsigned long)strlen(ev_json)) == PBROWSER_OK,
                    "emit media event");
            RTV4_CHECK(PBrowser_ScriptSessionCompleteService(session, &svc.last_token,
                    1, done_json, (unsigned long)strlen(done_json)) == PBROWSER_OK,
                    "complete media open");
            delivered = 0;
            RTV4_CHECK(PBrowser_ScriptSessionPumpServices(session, 16, &delivered) == PBROWSER_OK &&
                    delivered >= 2, "pump delivered event + completion");
            RTV4_CHECK(PBrowser_ScriptSessionEvaluate(session, js_check, (int)strlen(js_check)) == 0,
                    "JS observed media event and handle");
        }

        /* Revoke services cleanly on teardown. */
        RTV4_CHECK(PBrowser_ScriptSessionRevokeServices(session) == PBROWSER_OK,
                "revoke media.playback service");
        PBrowser_ScriptSessionDestroy(session);
        session = NULL;
    }

    ok = 1;
done:
    if (m != NULL) { PRuntime_ManifestClose(&m); }
    if (session != NULL) { PBrowser_ScriptSessionDestroy(session); }
    return ok ? TRUE : FALSE;
}

const char *test1408_runtime_v4_media_last_error(void)
{
    return g_rtv4_error;
}
