/* EXE registration and scheduling only; Runtime owns queue/SQL semantics. */
#ifndef POSITRON_APP_RUNTIME_SERVICES_H
#define POSITRON_APP_RUNTIME_SERVICES_H
#include "app_runtime_app.h"
#include "positron_browser.h"
#include "app_runtime_http.h"
#include "app_runtime_media.h"
#include "app_runtime_softkeys.h"
typedef struct AppRuntimeClipboardCompletion {
    PBrowserServiceToken token;
    int pending, succeeded;
    DWORD native_error;
} AppRuntimeClipboardCompletion;
typedef struct AppRuntimeServices {
    AppRuntimePage *page;
    HANDLE session;
    unsigned long tab_id;
    unsigned long generation;
    int registered;
    int needs_pump;
    HWND wake_hwnd;
    UINT wake_message;
    unsigned int api_version;
    unsigned int launch_mode;
    AppRuntimeSoftkeysHostFn softkeys_host;
    void *softkeys_pw;
    PBrowserServiceToken softkey_listener;
    unsigned long granted_permissions;
    AppRuntimeHttp *http;
    AppRuntimeMedia *media;
    HWND clipboard_owner;
    char *sql_json;
    const char *methods[6];
    AppRuntimeClipboardCompletion clipboard[16];
    AppRuntimeClipboardCompletion softkey_completions[16]; /* succeeded=2: replaced listener */
    PRuntimeServiceResult result; /* fixed owner-UI copy, never a stack frame */
} AppRuntimeServices;
int AppRuntimeServices_Begin(AppRuntimeServices *services, AppRuntimeApp *app,
        unsigned long tab_id, unsigned long generation);
/* After bootstrap, before author scripts: 0 pending, 1 ready, -1 failed. */
int AppRuntimeServices_Prepare(AppRuntimeServices *services, HANDLE session);
int AppRuntimeServices_Pump(AppRuntimeServices *services);
int AppRuntimeServices_HasPendingWork(AppRuntimeServices *services);
void AppRuntimeServices_SetWake(AppRuntimeServices *services, HWND hwnd, UINT message);
int AppRuntimeServices_EmitSoftkeyCommand(AppRuntimeServices *services, const char *command_id);
void AppRuntimeServices_Revoke(AppRuntimeServices *services);
#endif
