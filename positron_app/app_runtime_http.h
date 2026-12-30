/* EXE worker scheduling. HTTP wire/URL/redirect rules stay in HTTP DLL. */
#ifndef POSITRON_APP_RUNTIME_HTTP_H
#define POSITRON_APP_RUNTIME_HTTP_H
#include <windows.h>
#include "positron_browser.h"
#define APP_RUNTIME_HTTP_MAX_SLOTS 4
typedef struct AppRuntimeHttp AppRuntimeHttp;
typedef struct AppRuntimeHttpMessage {
    struct AppRuntimeHttpMessage *next;
    unsigned long bridge_id, request_id;
    int is_event, succeeded;
    char *json_ptr;
    unsigned int json_bytes;
} AppRuntimeHttpMessage;
AppRuntimeHttp *AppRuntimeHttp_Create(void);
int AppRuntimeHttp_Submit(AppRuntimeHttp *http, const PBrowserServiceRequest *request);
void AppRuntimeHttp_Cancel(AppRuntimeHttp *http, unsigned long bridge, unsigned long request);
/* UI only: borrowed head remains valid until Consume/Cancel/Destroy. */
const AppRuntimeHttpMessage *AppRuntimeHttp_Peek(AppRuntimeHttp *http);
void AppRuntimeHttp_Consume(AppRuntimeHttp *http);
int AppRuntimeHttp_HasActiveWork(AppRuntimeHttp *http);
void AppRuntimeHttp_Destroy(AppRuntimeHttp *http);
#endif
