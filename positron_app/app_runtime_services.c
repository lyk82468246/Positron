#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "app_runtime_services.h"
#include "resource.h"
#include "../positron_json/positron_json.h"
#ifdef _DEBUG
#include <stdio.h>
#include "app_debug.h"
#endif

static const char *const app_runtime_methods[] = { "storage.sql" };

static int app_runtime_softkeys_enabled(const AppRuntimeServices *s)
{
    return s->api_version>=PRUNTIME_API_VERSION_3 &&
            s->launch_mode==PRUNTIME_LAUNCH_STANDALONE &&
            (s->granted_permissions & PRUNTIME_PERMISSION_SOFTKEYS) && s->softkeys_host;
}

static int app_runtime_softkeys(AppRuntimeServices *s, const PBrowserServiceRequest *source)
{
    PJsonParseLimits limits;
    AppRuntimeSoftkeys softkeys;
    HANDLE root;
    const char *op;
    int rc;
    unsigned int i;
    if (!app_runtime_softkeys_enabled(s)) return 1;
    for (i=0;i<16 && s->softkey_completions[i].pending;++i) { }
    if (i==16) return 1;
    root=NULL;
    limits.size=sizeof(limits); limits.version=1;
    limits.max_bytes=8192; limits.max_depth=4; limits.max_tokens=256;
    if (PJson_ParseEx(source->params_json,source->params_bytes,&limits,&root)!=PJSON_PARSE_OK) return 1;
    op=PJson_GetString(root,"op"); rc=1;
    if (PJson_GetType(root)==PJSON_TYPE_OBJECT && op && !strcmp(op,"set")) {
        if (AppRuntimeSoftkeys_ParseJson(source->params_json,source->params_bytes,&softkeys)) {
            if (!s->softkeys_host(s->softkeys_pw,&softkeys)) { PJson_Free(root); return 1; }
            s->softkey_completions[i].token=source->token;
            s->softkey_completions[i].pending=1;
            s->softkey_completions[i].succeeded=1; rc=0;
        }
    } else if (PJson_GetType(root)==PJSON_TYPE_OBJECT && op && !strcmp(op,"listen") &&
            PJson_GetObjectSize(root)==1) {
        if (s->softkey_listener.request_id) {
            s->softkey_completions[i].token=s->softkey_listener;
            s->softkey_completions[i].pending=1;
            s->softkey_completions[i].succeeded=2;
        }
        s->softkey_listener=source->token; rc=0;
    }
    PJson_Free(root);
    return rc;
}

int AppRuntimeServices_EmitSoftkeyCommand(AppRuntimeServices *s, const char *id)
{
    char json[80];
    unsigned long delivered;
    unsigned int i, c;
    int rc;
    if (!s || !s->registered || !app_runtime_softkeys_enabled(s) ||
            !s->softkey_listener.request_id || !id || !id[0] || strlen(id)>32) return 0;
    for (i=0;id[i];++i) {
        c=(unsigned char)id[i];
        if (!((c>='A' && c<='Z') || (c>='a' && c<='z') ||
                (c>='0' && c<='9') || c=='.' || c=='_' || c=='-')) return 0;
    }
    _snprintf(json,sizeof(json),"{\"type\":\"command\",\"id\":\"%s\"}",id);
    rc=PBrowser_ScriptSessionEmitServiceEvent(s->session,&s->softkey_listener,json,(unsigned long)strlen(json));
    if (rc==PBROWSER_ERROR_NOT_FOUND) memset(&s->softkey_listener,0,sizeof(s->softkey_listener));
    if (rc!=PBROWSER_OK) return 0;
    delivered=0;
    rc=PBrowser_ScriptSessionPumpServices(s->session,16,&delivered);
    if (delivered>0) s->needs_pump=1;
    return rc==PBROWSER_OK;
}

static int app_runtime_clipboard(AppRuntimeServices *services,
        const PBrowserServiceRequest *source)
{
    PJsonParseLimits limits;
    HANDLE root;
    HGLOBAL memory;
    WCHAR *wide;
    const char *text;
    unsigned int i;
    double version;
    DWORD native_error;
    int length, ok;
    if (!(services->granted_permissions & PRUNTIME_PERMISSION_CLIPBOARD)) return 1;
    for (i=0;i<16 && services->clipboard[i].pending;++i) { }
    if (i==16) return 1;
    root=NULL; memory=NULL; ok=0; native_error=0;
    limits.size=sizeof(limits); limits.version=1; limits.max_bytes=262144;
    limits.max_depth=16; limits.max_tokens=1024;
    if (PJson_ParseEx(source->params_json,source->params_bytes,&limits,&root)==PJSON_PARSE_OK &&
            PJson_GetType(root)==PJSON_TYPE_OBJECT && PJson_GetDouble(root,"version",&version) && version==1) {
        text=PJson_GetString(root,"text");
        if (text && strlen(text)<=65536) {
            length=MultiByteToWideChar(CP_UTF8,0,text,-1,NULL,0);
            if (length>0) memory=GlobalAlloc(GMEM_MOVEABLE,(SIZE_T)length*sizeof(WCHAR));
            wide=memory ? (WCHAR *)GlobalLock(memory) : NULL;
            if (wide) {
                ok=MultiByteToWideChar(CP_UTF8,0,text,-1,wide,length)==length;
                GlobalUnlock(memory);
            }
            if (ok) {
                ok=0;
                /* Bootstrap runs on a temporary worker; create the native
                 * clipboard owner lazily on the live session owner thread. */
                if (!IsWindow(services->clipboard_owner)) services->clipboard_owner=CreateWindowW(
                        L"STATIC",L"",WS_POPUP,0,0,0,0,NULL,NULL,GetModuleHandle(NULL),NULL);
                if (services->clipboard_owner && OpenClipboard(services->clipboard_owner)) {
                    if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,memory)) {
                        memory=NULL; ok=1;
                    } else native_error=GetLastError();
                    CloseClipboard();
                } else native_error=GetLastError();
            }
        }
    }
    if (memory) GlobalFree(memory);
    PJson_Free(root);
    services->clipboard[i].token=source->token;
    services->clipboard[i].succeeded=ok;
    services->clipboard[i].native_error=native_error;
    services->clipboard[i].pending=1;
    return 0;
}

#ifdef _DEBUG
static void app_runtime_services_debug(AppRuntimeServices *services,
        const char *phase, int result)
{
    char message[768];
    const char *error;

    error = services->session == NULL ? NULL :
            PBrowser_ScriptSessionGetError(services->session);
    _snprintf(message, sizeof(message) - 1,
            "runtime-service phase=%s tab=%lu gen=%lu result=%d error=%s\r\n",
            phase, services->tab_id, services->generation, result,
            error == NULL ? "" : error);
    message[sizeof(message) - 1] = 0;
    AppDebug_Log(message);
}
#endif

static void app_runtime_services_wake(AppRuntimeServices *services)
{
    if (services && services->wake_hwnd && services->wake_message) {
        (void) PostMessageW(services->wake_hwnd, services->wake_message, 0, 0);
    }
}

void AppRuntimeServices_SetWake(AppRuntimeServices *services, HWND hwnd, UINT message)
{
    if (!services) return;
    services->wake_hwnd = hwnd;
    services->wake_message = message;
    if (services->media) AppRuntimeMedia_SetWake(services->media, hwnd, message);
}

int AppRuntimeServices_HasPendingWork(AppRuntimeServices *services)
{
    unsigned int i;

    if (!services || !services->registered) return 0;
    if (services->needs_pump) return 1;
    if (services->page && AppRuntimePage_HasPending(services->page)) return 1;
    if (services->http && AppRuntimeHttp_HasActiveWork(services->http)) return 1;
    if (services->media && AppRuntimeMedia_HasActiveWork(services->media)) return 1;
    for (i = 0; i < 16; ++i) {
        if (services->clipboard[i].pending || services->softkey_completions[i].pending) return 1;
    }
    return 0;
}

static int app_runtime_submit(void *parameter, const PBrowserServiceRequest *source)
{
    AppRuntimeServices *services;
    PRuntimeServiceRequest request;
    int rc;

    services = (AppRuntimeServices *) parameter;
    if (source == NULL || source->size < sizeof(*source) ||
            source->version != PBROWSER_SERVICE_VERSION ||
            source->tab_id != services->tab_id ||
            source->page_generation != services->generation) return 1;
    if (!strcmp(source->method,"ui.softkeys")) {
        rc = app_runtime_softkeys(services,source);
        if (!rc) { services->needs_pump = 1; app_runtime_services_wake(services); }
        return rc;
    }
    if (services->api_version>=PRUNTIME_API_VERSION_4 && !strcmp(source->method,"media.playback")) {
        rc = (services->granted_permissions & PRUNTIME_PERMISSION_MEDIA) ?
                AppRuntimeMedia_Submit(services->media,source) : 1;
        if (!rc) { services->needs_pump = 1; app_runtime_services_wake(services); }
        return rc;
    }
    if (services->api_version>=PRUNTIME_API_VERSION_2) {
        if (!strcmp(source->method,"http.request") || !strcmp(source->method,"http.stream")) {
            rc = (services->granted_permissions & PRUNTIME_PERMISSION_HTTP) ?
                    AppRuntimeHttp_Submit(services->http,source) : 1;
            if (!rc) { services->needs_pump = 1; app_runtime_services_wake(services); }
            return rc;
        }
        if (!strcmp(source->method,"clipboard.write")) {
            rc = app_runtime_clipboard(services,source);
            if (!rc) { services->needs_pump = 1; app_runtime_services_wake(services); }
            return rc;
        }
    }
    if (strcmp(source->method,"storage.sql") || !(services->granted_permissions & PRUNTIME_PERMISSION_SQL)) return 1;
    memset(&request, 0, sizeof(request));
    request.size = sizeof(request);
    request.version = PRUNTIME_VERSION;
    request.tab_id = source->tab_id;
    request.page_generation = source->page_generation;
    request.bridge_id = source->token.bridge_id;
    request.request_id = source->token.request_id;
    request.method = source->method;
    request.json = source->params_json;
    request.json_bytes = source->params_bytes;
    rc = AppRuntimePage_Submit(services->page, &request) == PRUNTIME_OK ? 0 : 1;
    if (!rc) { services->needs_pump = 1; app_runtime_services_wake(services); }
    return rc;
}

static void app_runtime_cancel(void *parameter, const PBrowserServiceToken *token)
{
    AppRuntimeServices *services;
    unsigned int i;

    services = (AppRuntimeServices *) parameter;
    if (token != NULL) AppRuntimePage_Cancel(services->page,
            token->bridge_id, token->request_id);
    if (token != NULL) {
        if (services->softkey_listener.bridge_id==token->bridge_id &&
                services->softkey_listener.request_id==token->request_id)
            memset(&services->softkey_listener,0,sizeof(services->softkey_listener));
        AppRuntimeHttp_Cancel(services->http,token->bridge_id,token->request_id);
        AppRuntimeMedia_Cancel(services->media,token->bridge_id,token->request_id);
        for (i=0;i<16;++i) if (services->clipboard[i].pending &&
                services->clipboard[i].token.bridge_id==token->bridge_id &&
                services->clipboard[i].token.request_id==token->request_id) services->clipboard[i].pending=0;
        for (i=0;i<16;++i) if (services->softkey_completions[i].pending &&
                services->softkey_completions[i].token.bridge_id==token->bridge_id &&
                services->softkey_completions[i].token.request_id==token->request_id) services->softkey_completions[i].pending=0;
    }
}

int AppRuntimeServices_Begin(AppRuntimeServices *services, AppRuntimeApp *app,
        unsigned long tab_id, unsigned long generation)
{
    memset(services, 0, sizeof(*services));
    services->tab_id = tab_id;
    services->generation = generation;
    services->api_version=AppRuntimeApp_ApiVersion(app);
    services->launch_mode=AppRuntimeApp_LaunchMode(app);
    services->granted_permissions=AppRuntimeApp_GrantedPermissions(app);
    if (services->granted_permissions & PRUNTIME_PERMISSION_SQL) {
        services->page = AppRuntimeApp_BeginPage(app, tab_id, generation);
        if (!services->page) return 1;
        if (services->api_version>=PRUNTIME_API_VERSION_2) {
            services->sql_json=(char *)malloc(PRUNTIME_SERVICE_V2_JSON_BYTES+1);
            if (!services->sql_json) { AppRuntimeServices_Revoke(services); return 1; }
        }
    }
    if (services->granted_permissions & PRUNTIME_PERMISSION_HTTP) {
        services->http=AppRuntimeHttp_Create();
        if (!services->http) { AppRuntimeServices_Revoke(services); return 1; }
    }
    if (services->api_version>=PRUNTIME_API_VERSION_4 &&
            (services->granted_permissions & PRUNTIME_PERMISSION_MEDIA)) {
        services->media=AppRuntimeMedia_Create(app,services->granted_permissions,
                services->wake_hwnd,services->wake_message);
        if (!services->media) { AppRuntimeServices_Revoke(services); return 1; }
    }
    return services->api_version>=PRUNTIME_API_VERSION_2 || services->page ? 0 : 1;
}

int AppRuntimeServices_Prepare(AppRuntimeServices *services, HANDLE session)
{
    PBrowserServiceOptions options;
    PBrowserServiceOptionsEx options_ex;
    char grants[160];
    unsigned long count;
    HINSTANCE instance;
    HRSRC resource;
    HGLOBAL loaded;
    const char *source;
    DWORD bytes;
    int ready;
    int rc;

    if (services->registered) return 1;
    ready = services->page ? AppRuntimePage_Ready(services->page) : 1;
    if (ready <= 0) return ready;
    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.version = PBROWSER_SERVICE_VERSION;
    options.tab_id = services->tab_id;
    options.page_generation = services->generation;
    options.methods = app_runtime_methods;
    options.method_count = 1;
    options.submit = app_runtime_submit;
    options.cancel = app_runtime_cancel;
    options.pw = services;
    services->session = session;
    if (services->api_version==1) {
        if (PBrowser_ScriptSessionRegisterServices(session, &options) != PBROWSER_OK) return -1;
    } else {
        count=0;
        if (services->granted_permissions & PRUNTIME_PERMISSION_SQL) services->methods[count++]="storage.sql";
        if (services->granted_permissions & PRUNTIME_PERMISSION_HTTP) {
            services->methods[count++]="http.request"; services->methods[count++]="http.stream";
        }
        if (services->granted_permissions & PRUNTIME_PERMISSION_CLIPBOARD) services->methods[count++]="clipboard.write";
        if (app_runtime_softkeys_enabled(services)) services->methods[count++]="ui.softkeys";
        if (services->api_version>=PRUNTIME_API_VERSION_4 &&
                (services->granted_permissions & PRUNTIME_PERMISSION_MEDIA)) services->methods[count++]="media.playback";
        memset(&options_ex,0,sizeof(options_ex)); options_ex.size=sizeof(options_ex); options_ex.version=2;
        options_ex.tab_id=services->tab_id; options_ex.page_generation=services->generation;
        options_ex.methods=services->methods; options_ex.method_count=count;
        options_ex.submit=app_runtime_submit; options_ex.cancel=app_runtime_cancel; options_ex.pw=services;
        options_ex.max_request_json_bytes=262144; options_ex.max_response_json_bytes=262144;
        options_ex.max_queued_events=32;
        rc=count ? PBrowser_ScriptSessionRegisterServicesEx(session,&options_ex) : PBROWSER_OK;
        if (rc!=PBROWSER_OK) {
#ifdef _DEBUG
            app_runtime_services_debug(services,"register-v2",rc);
#endif
            return -1;
        }
        _snprintf(grants,sizeof(grants),"window.__positronGranted={sql:%d,http:%d,clipboard:%d,softkeys:%d,media:%d};",
                (services->granted_permissions & PRUNTIME_PERMISSION_SQL)!=0,
                (services->granted_permissions & PRUNTIME_PERMISSION_HTTP)!=0,
                (services->granted_permissions & PRUNTIME_PERMISSION_CLIPBOARD)!=0,
                app_runtime_softkeys_enabled(services)!=0,
                (services->api_version>=PRUNTIME_API_VERSION_4 && (services->granted_permissions & PRUNTIME_PERMISSION_MEDIA)!=0));
        if (PBrowser_ScriptSessionEvaluate(session,grants,(int)strlen(grants))!=0) {
#ifdef _DEBUG
            app_runtime_services_debug(services,"grants",-1);
#endif
            return -1;
        }
    }
    services->registered = 1;
    instance = GetModuleHandle(NULL);
    resource = FindResource(instance, MAKEINTRESOURCE(services->api_version==1 ?
            IDR_APP_RUNTIME_SDK : (services->api_version==4 ? IDR_APP_RUNTIME_SDK_V4 :
            (services->api_version==3 ? IDR_APP_RUNTIME_SDK_V3 : IDR_APP_RUNTIME_SDK_V2))), RT_RCDATA);
    if (resource == NULL) return -1;
    bytes = SizeofResource(instance, resource);
    loaded = LoadResource(instance, resource);
    source = loaded == NULL ? NULL : (const char *) LockResource(loaded);
    if (source == NULL || !bytes || bytes > 8192 ||
            PBrowser_ScriptSessionEvaluate(session, source, (int) bytes) != 0) {
#ifdef _DEBUG
        app_runtime_services_debug(services,"sdk",-1);
#endif
        return -1;
    }
    return 1;
}

int AppRuntimeServices_Pump(AppRuntimeServices *services)
{
    PRuntimeServiceResult *result;
    PBrowserServiceToken token;
    unsigned long delivered;
    unsigned int drained;
    unsigned int i;
    PRuntimeServiceResultHeader header;
    const AppRuntimeHttpMessage *message;
    const char *json;
    char clipboard_json[192];
    int rc, had_work;

    if (!services->registered) return 0;
    had_work = services->needs_pump;
    /* One bounded heap-owned copy per context, no allocation in idle ticks. */
    result = &services->result;
    for (drained = 0; services->page && drained < 4; ++drained) {
        if (!services->registered) return 0;
        result->size = sizeof(*result);
        result->version = PRUNTIME_VERSION;
        if (services->api_version>=PRUNTIME_API_VERSION_2) {
            header.size=sizeof(header); header.version=PRUNTIME_SERVICE_QUEUE_EX_VERSION;
            rc=AppRuntimePage_TakeEx(services->page,&header,services->sql_json,PRUNTIME_SERVICE_V2_JSON_BYTES+1);
            if (rc==PRUNTIME_OK) {
                result->tab_id=header.tab_id; result->page_generation=header.page_generation;
                result->bridge_id=header.bridge_id; result->request_id=header.request_id;
                result->result=header.result; result->json_bytes=header.json_bytes;
            }
        } else rc = AppRuntimePage_Take(services->page, result);
        if (rc == PRUNTIME_NOT_FOUND) break;
        if (rc == PRUNTIME_OK) {
            had_work = 1;
            if (result->tab_id != services->tab_id ||
                    result->page_generation != services->generation) rc = PRUNTIME_STATE;
            else {
                token.bridge_id = result->bridge_id;
                token.request_id = result->request_id;
                rc = PBrowser_ScriptSessionCompleteService(services->session, &token,
                        result->result == PRUNTIME_OK, services->sql_json ? services->sql_json : result->json,
                        result->json_bytes);
                /* NOT_FOUND means this single request was already cancelled by JS. */
                if (rc == PBROWSER_OK || rc == PBROWSER_ERROR_NOT_FOUND) rc = PRUNTIME_OK;
                else rc = PRUNTIME_STATE;
            }
        }
        if (rc != PRUNTIME_OK) {
#ifdef _DEBUG
            app_runtime_services_debug(services, "result", rc);
#endif
            return 1;
        }
    }
    if (!services->registered) return 0;
    for (drained=0;drained<32;++drained) {
        message=AppRuntimeHttp_Peek(services->http);
        if (!message) break;
        had_work = 1;
        token.bridge_id=message->bridge_id; token.request_id=message->request_id;
        rc=message->is_event ? PBrowser_ScriptSessionEmitServiceEvent(services->session,&token,
                message->json_ptr,message->json_bytes) : PBrowser_ScriptSessionCompleteService(services->session,&token,
                message->succeeded,message->json_ptr,message->json_bytes);
        if (rc==PBROWSER_ERROR_LIMIT) break; /* retain head, pump Browser first */
        AppRuntimeHttp_Consume(services->http);
        /* NOT_FOUND is an already-cancelled token; discard without revoking others. */
        if (rc!=PBROWSER_OK && rc!=PBROWSER_ERROR_NOT_FOUND) return 1;
    }
    for (drained=0;drained<32;++drained) {
        const AppRuntimeMediaMessage *mmsg;
        mmsg=AppRuntimeMedia_Peek(services->media);
        if (!mmsg) break;
        had_work = 1;
        token.bridge_id=mmsg->bridge_id; token.request_id=mmsg->request_id;
        rc=mmsg->is_event ? PBrowser_ScriptSessionEmitServiceEvent(services->session,&token,
                mmsg->json,mmsg->json_bytes) : PBrowser_ScriptSessionCompleteService(services->session,&token,
                mmsg->succeeded,mmsg->json,mmsg->json_bytes);
        if (rc==PBROWSER_ERROR_LIMIT) break;
        AppRuntimeMedia_Consume(services->media);
        if (rc!=PBROWSER_OK && rc!=PBROWSER_ERROR_NOT_FOUND) return 1;
    }
    for (i=0;i<16;++i) if (services->clipboard[i].pending) {
        had_work = 1;
        _snprintf(clipboard_json,sizeof(clipboard_json)-1,
                "{\"version\":1,\"error\":{\"native\":%lu,\"message\":\"Clipboard write failed\"}}",
                (unsigned long)services->clipboard[i].native_error);
        clipboard_json[sizeof(clipboard_json)-1]=0;
        json=services->clipboard[i].succeeded ? "{\"version\":1,\"copied\":true}" : clipboard_json;
        rc=PBrowser_ScriptSessionCompleteService(services->session,&services->clipboard[i].token,
                services->clipboard[i].succeeded,json,(unsigned long)strlen(json));
        if (rc==PBROWSER_ERROR_LIMIT) break;
        services->clipboard[i].pending=0;
        if (rc!=PBROWSER_OK && rc!=PBROWSER_ERROR_NOT_FOUND) return 1;
    }
    delivered = 0;
    for (i=0;i<16;++i) if (services->softkey_completions[i].pending) {
        had_work = 1;
        json=services->softkey_completions[i].succeeded==2 ? "{\"replaced\":true}" : "{\"ok\":true}";
        rc=PBrowser_ScriptSessionCompleteService(services->session,&services->softkey_completions[i].token,
                1,json,(unsigned long)strlen(json));
        if (rc==PBROWSER_ERROR_LIMIT) break;
        services->softkey_completions[i].pending=0;
        if (rc!=PBROWSER_OK && rc!=PBROWSER_ERROR_NOT_FOUND) return 1;
    }
    if (!had_work) return 0;
    if (services->api_version>=PRUNTIME_API_VERSION_2 && !(services->granted_permissions & (PRUNTIME_PERMISSION_SQL | PRUNTIME_PERMISSION_HTTP | PRUNTIME_PERMISSION_CLIPBOARD | PRUNTIME_PERMISSION_MEDIA)) && !app_runtime_softkeys_enabled(services)) {
        services->needs_pump = 0;
        return 0;
    }
    rc = PBrowser_ScriptSessionPumpServices(services->session, services->api_version>=PRUNTIME_API_VERSION_2 ? 16 : 4, &delivered);
    services->needs_pump = (rc == PBROWSER_OK && delivered > 0) ? 1 : 0;
#ifdef _DEBUG
    if (rc != PBROWSER_OK) app_runtime_services_debug(services, "callback", rc);
#endif
    return rc == PBROWSER_OK ? 0 : 1;
}

void AppRuntimeServices_Revoke(AppRuntimeServices *services)
{
    memset(&services->softkey_listener,0,sizeof(services->softkey_listener));
    if (services->softkeys_host) services->softkeys_host(services->softkeys_pw,NULL);
    services->softkeys_host=NULL; services->softkeys_pw=NULL;
    if (services->registered) {
        services->registered = 0;
        (void) PBrowser_ScriptSessionRevokeServices(services->session);
    }
    services->session = NULL;
    AppRuntimeHttp_Destroy(services->http); services->http=NULL;
    AppRuntimeMedia_Destroy(services->media); services->media=NULL;
    free(services->sql_json); services->sql_json=NULL;
    memset(services->clipboard,0,sizeof(services->clipboard));
    memset(services->softkey_completions,0,sizeof(services->softkey_completions));
    if (services->clipboard_owner) DestroyWindow(services->clipboard_owner);
    services->clipboard_owner=NULL;
    AppRuntimePage_Release(&services->page);
}
