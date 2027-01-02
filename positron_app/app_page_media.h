/*
 * app_page_media.h - Private host adapter projecting HTML5 <audio>/<video>
 * elements from positron_core into bounded child players and bridging
 * positron_browser HTMLMediaElement script callbacks.
 *
 * Enforces the process-wide quota: at most 1 active video + 2 active audio
 * decoders per page, with lazy LoadLibraryW("positron_media.dll") on demand.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#ifndef POSITRON_APP_PAGE_MEDIA_H
#define POSITRON_APP_PAGE_MEDIA_H

#include <windows.h>
#include "positron_core.h"
#include "positron_browser.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_PAGE_MEDIA_MAX_ACTIVE_VIDEO 1
#define APP_PAGE_MEDIA_MAX_ACTIVE_AUDIO 2

typedef struct AppPageMedia AppPageMedia;

AppPageMedia *AppPageMedia_Create(HWND page_window, HINSTANCE instance);
void AppPageMedia_Rebuild(AppPageMedia *ctx, HANDLE document,
                          const char *document_url, HANDLE script_session,
                          int scroll_x, int scroll_y);
void AppPageMedia_RepositionForScroll(AppPageMedia *ctx,
                                      int scroll_x, int scroll_y);
void AppPageMedia_HandleHibernate(AppPageMedia *ctx);
void AppPageMedia_ClearPage(AppPageMedia *ctx);
void AppPageMedia_Destroy(AppPageMedia *ctx);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_PAGE_MEDIA_H */
