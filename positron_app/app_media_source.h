/*
 * app_media_source.h - Host media source adapters (local file & HTTP Range)
 * and P3A playback power/storage guards for positron.exe.
 *
 * Bridges local files and bounded HTTP(S) Range streams (positron_http.dll)
 * into positron_media.dll's pm_source_callbacks without whole-file RAM copies
 * and without statically linking positron_media.lib.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#ifndef POSITRON_APP_MEDIA_SOURCE_H
#define POSITRON_APP_MEDIA_SOURCE_H

#include <windows.h>
#include "../positron_media/positron_media.h"

#ifdef __cplusplus
extern "C" {
#endif

/* P3A minimum free storage floor before writing any temporary media cache. */
#define APP_MEDIA_MIN_FREE_DISK_BYTES   (8UL * 1024UL * 1024UL)
/* Bounded in-memory sliding window for HTTP Range reads (256 KiB). */
#define APP_MEDIA_HTTP_WINDOW_BYTES     (256UL * 1024UL)
/* Default Range fetch chunk size (128 KiB). */
#define APP_MEDIA_HTTP_CHUNK_BYTES      (128UL * 1024UL)
/* Hard ceiling for non-Range sequential disk cache (16 MiB). */
#define APP_MEDIA_DISK_CACHE_MAX_BYTES  (16UL * 1024UL * 1024UL)

typedef struct AppMediaSource AppMediaSource;

/* P3A playback anti-sleep helper: throttled SystemIdleTimerReset on WinCE/WM
 * (at most once every 10 seconds while active). Safe no-op on Win32 desktop. */
void AppMediaPower_KeepAwake(int active);

/* P3A storage space pre-write guard: returns 1 iff the volume hosting `path`
 * has at least `min_free_bytes` available to the caller, 0 otherwise. */
int AppMediaStorage_HasFreeSpace(const WCHAR *path, ULONGLONG min_free_bytes);

/* Open a local file media source (zero whole-file RAM copy, 64-bit seek).
 * Returns NULL on failure. Caller closes with AppMediaSource_Close(). */
AppMediaSource *AppMediaSource_OpenFile(const WCHAR *path);

/* Open a bounded HTTP(S) Range media source.
 *   url        : absolute http:// or https:// URL (UTF-8)
 *   cache_dir  : optional writable directory for non-Range 200 fallback temp
 *                cache (guarded by APP_MEDIA_MIN_FREE_DISK_BYTES); may be NULL
 *   timeout_ms : per-range-request timeout in ms (0 -> 30000 ms default)
 * Performs an initial bounded Range probe (bytes=0-65535) to detect 206/total.
 * Returns NULL on failure. Caller closes with AppMediaSource_Close(). */
AppMediaSource *AppMediaSource_OpenHttp(const char *url,
                                        const WCHAR *cache_dir,
                                        unsigned long timeout_ms);

/* Cross-thread cooperative cancellation for active HTTP Range fetches. */
void AppMediaSource_Cancel(AppMediaSource *source);

/* Fill a pm_source_callbacks descriptor backed by `source`.
 * Valid until AppMediaSource_Close(source). Returns 0 on success, -1 on error. */
int AppMediaSource_GetCallbacks(AppMediaSource *source,
                                pm_source_callbacks *out_callbacks);

/* Query source metadata (returns 1 if Range/seekable, 0 if sequential). */
int AppMediaSource_IsSeekable(const AppMediaSource *source);
pm_position AppMediaSource_TotalSize(const AppMediaSource *source);
int AppMediaSource_LastHttpStatus(const AppMediaSource *source);
int AppMediaSource_LastHttpResult(const AppMediaSource *source);

/* Release handles, cancel pending HTTP fetch, and delete owned temp cache. */
void AppMediaSource_Close(AppMediaSource *source);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_MEDIA_SOURCE_H */
