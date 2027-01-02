/*
 * app_media_loader.h - Lazy dynamic LoadLibraryW("positron_media.dll") loader.
 *
 * Avoids any static link dependency on positron_media.lib so positron.exe
 * incurs zero idle Slot-0 overhead when media playback is unused and degrades
 * gracefully when positron_media.dll is not installed.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#ifndef POSITRON_APP_MEDIA_LOADER_H
#define POSITRON_APP_MEDIA_LOADER_H

#include <windows.h>
#include "../positron_media/positron_media.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_MEDIA_MIN_ABI_VERSION 0x00010006UL

typedef struct AppMediaApi {
    unsigned long (WINAPI *unused_pad)(void); /* reserved */
    unsigned long (*pm_abi_version)(void);
    int (*pm_probe)(const pm_source_callbacks *source, pm_probe_info *out_info);
    int (*pm_probe_ex)(const pm_source_callbacks *source, unsigned long flags,
                       pm_probe_info *out_info);
    int (*pm_open)(const pm_source_callbacks *source,
                   const pm_open_options *options,
                   const pm_output_callbacks *output,
                   pm_session *out_session);
    int (*pm_close)(pm_session session);
    int (*pm_pump)(pm_session session, pm_position clock_us, int budget_us);
    int (*pm_pause)(pm_session session);
    int (*pm_resume)(pm_session session);
    int (*pm_stop)(pm_session session);
    int (*pm_seek)(pm_session session, pm_position position_us);
    int (*pm_get_stream_info)(pm_session session, pm_stream_info *out_info);
    int (*pm_get_capabilities)(pm_session session, pm_capabilities *out_capabilities);
    int (*pm_get_backend)(pm_session session);
    const char *(*pm_last_error)(pm_session session);
    int (*pm_set_volume)(pm_session session, int volume);
    int (*pm_get_volume)(pm_session session, int *out_volume);
    int (*pm_set_muted)(pm_session session, int muted);
    int (*pm_get_muted)(pm_session session, int *out_muted);
    int (*pm_get_playback_clock_us)(pm_session session, pm_position *out_clock_us);
    int (*pm_convert_video_rgb565)(const pm_video_frame *frame,
                                   unsigned short *dst_rgb565,
                                   int dst_stride_pixels);
    int (*pm_get_sync_stats)(pm_session session, pm_sync_stats *out_stats);
} AppMediaApi;

/* Lazily loads positron_media.dll (first searching next to positron.exe, then
 * standard search path), verifies ABI >= APP_MEDIA_MIN_ABI_VERSION, increments
 * refcount, and returns the API table. Returns NULL if unavailable/incompatible. */
const AppMediaApi *AppMediaLoader_Acquire(void);

/* Decrements refcount. When refcount reaches 0, keeps DLL loaded until
 * AppMediaLoader_UnloadIfIdle() or AppMediaLoader_Shutdown() is called. */
void AppMediaLoader_Release(void);

/* Frees positron_media.dll immediately if refcount == 0 (e.g. WM_HIBERNATE). */
void AppMediaLoader_UnloadIfIdle(void);

/* Process-exit cleanup (called from WM_DESTROY after all players close). */
void AppMediaLoader_Shutdown(void);

/* Returns 1 if positron_media.dll is currently loaded in this process. */
int AppMediaLoader_IsLoaded(void);

/* Returns 1 if `url` has a known supported media file extension (ignoring
 * query/fragment), 0 otherwise. */
int AppMediaLoader_IsMediaUrl(const char *url);

/* Returns 1 if `content_type` starts with "audio/" or "video/" (case-insensitive). */
int AppMediaLoader_IsMediaMime(const char *content_type);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_MEDIA_LOADER_H */
