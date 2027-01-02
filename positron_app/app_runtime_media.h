/*
 * app_runtime_media.h - Bounded Runtime API v4 ("media.playback") host service.
 *
 * Enforces a hard cap of 2 concurrent audio handles per PXI app instance,
 * lazily loads positron_media.dll via AppMediaLoader, restricts package
 * resources to same-ID AppRuntimeApp_ReadAlloc, requires network.http for
 * remote HTTP(S) URLs, and revokes/joins all audio workers on teardown.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#ifndef POSITRON_APP_RUNTIME_MEDIA_H
#define POSITRON_APP_RUNTIME_MEDIA_H

#include <windows.h>
#include "app_runtime_app.h"
#include "positron_browser.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_RUNTIME_MEDIA_MAX_SLOTS 2
#define APP_RUNTIME_MEDIA_MSG_JSON_MAX 512

typedef struct AppRuntimeMedia AppRuntimeMedia;

typedef struct AppRuntimeMediaMessage {
    unsigned long bridge_id;
    unsigned long request_id;
    int is_event;
    int succeeded;
    unsigned long json_bytes;
    char json[APP_RUNTIME_MEDIA_MSG_JSON_MAX];
} AppRuntimeMediaMessage;

AppRuntimeMedia *AppRuntimeMedia_Create(AppRuntimeApp *app,
                                        unsigned long granted_permissions,
                                        HWND wake_hwnd,
                                        UINT wake_message);
void AppRuntimeMedia_SetWake(AppRuntimeMedia *media, HWND wake_hwnd, UINT wake_message);
int AppRuntimeMedia_Submit(AppRuntimeMedia *media,
                           const PBrowserServiceRequest *source);
void AppRuntimeMedia_Cancel(AppRuntimeMedia *media,
                            unsigned long bridge_id,
                            unsigned long request_id);
const AppRuntimeMediaMessage *AppRuntimeMedia_Peek(AppRuntimeMedia *media);
void AppRuntimeMedia_Consume(AppRuntimeMedia *media);
int AppRuntimeMedia_HasActiveWork(AppRuntimeMedia *media);
void AppRuntimeMedia_Destroy(AppRuntimeMedia *media);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_RUNTIME_MEDIA_H */
