/*
 * app_page_media.h - Private host adapter projecting HTML5 <audio>/<video>
 * elements from positron_core into lightweight inline GDI controls and
 * bridging positron_browser HTMLMediaElement script callbacks.
 *
 * Policy:
 *   - <audio>: lightweight audio-only in-page streaming playback (zero video
 *     DIBs, zero child HWND, lazy LoadLibraryW("positron_media.dll"), max 2
 *     active audio decoders per tab).
 *   - <video>: crisp in-page poster/play card; tapping or JS play() delegates
 *     to the standalone lightweight fullscreen player process (--play) via
 *     on_launch_video callback so browser Slot-0 stays light.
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

#define APP_PAGE_MEDIA_MAX_ACTIVE_AUDIO 2

typedef struct AppPageMedia AppPageMedia;
typedef int (*AppPageMediaLaunchVideoFn)(void *pw, const char *url);

AppPageMedia *AppPageMedia_Create(HWND page_window, HINSTANCE instance,
                                  AppPageMediaLaunchVideoFn on_launch_video,
                                  void *launch_pw);
void AppPageMedia_Rebuild(AppPageMedia *ctx, HANDLE document,
                          const char *document_url, HANDLE script_session,
                          int scroll_x, int scroll_y);
void AppPageMedia_RepositionForScroll(AppPageMedia *ctx,
                                      int scroll_x, int scroll_y);
void AppPageMedia_Paint(AppPageMedia *ctx, HDC hdc,
                        int scroll_x, int scroll_y, int dpi);
int AppPageMedia_HandleTap(AppPageMedia *ctx, int doc_x, int doc_y, int dpi);
int AppPageMedia_Tick(AppPageMedia *ctx);
int AppPageMedia_HasActiveAudio(const AppPageMedia *ctx);
unsigned int AppPageMedia_Count(const AppPageMedia *ctx);
void AppPageMedia_HandleHibernate(AppPageMedia *ctx);
void AppPageMedia_ClearPage(AppPageMedia *ctx);
void AppPageMedia_Destroy(AppPageMedia *ctx);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_PAGE_MEDIA_H */
