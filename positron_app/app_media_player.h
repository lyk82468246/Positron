/*
 * app_media_player.h - Built-in native media player view for positron.exe.
 *
 * Hosts a double-buffered 16-bit RGB565 DIBSection video surface + native GDI
 * transport controls driven by a dedicated Media Pump Worker thread.
 * Lazily loads positron_media.dll via AppMediaLoader (zero idle Slot-0 cost).
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#ifndef POSITRON_APP_MEDIA_PLAYER_H
#define POSITRON_APP_MEDIA_PLAYER_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AppMediaPlayer AppMediaPlayer;

typedef void (*AppMediaCloseCallback)(void *user_data);

/* Open a local file or HTTP(S) URL in the built-in media player child view
 * inside `parent_hwnd` occupying `rect`.
 *   url_or_path : UTF-8 http://, https://, file://, or local path
 *   is_local    : 1 for local file path, 0 for HTTP(S) URL
 *   cache_dir   : optional writable temp directory for non-Range 200 fallback
 *   on_close    : optional UI-thread callback invoked when user clicks Close/Esc
 * Returns NULL if positron_media.dll is unavailable or window creation fails
 * (caller may show fallback UI or download prompt). */
AppMediaPlayer *AppMediaPlayer_Open(HINSTANCE instance,
                                    HWND parent_hwnd,
                                    const RECT *rect,
                                    const char *url_or_path,
                                    int is_local,
                                    const WCHAR *cache_dir,
                                    AppMediaCloseCallback on_close,
                                    void *on_close_user_data);

/* Reposition/resize the media player child window on parent WM_SIZE. */
void AppMediaPlayer_SetBounds(AppMediaPlayer *player, const RECT *rect);

/* Returns 1 if the player window is active and visible. */
int AppMediaPlayer_IsVisible(const AppMediaPlayer *player);

/* Returns the child HWND (or NULL). */
HWND AppMediaPlayer_Hwnd(const AppMediaPlayer *player);

/* Pause/resume helper (e.g. on WM_HIBERNATE or focus transitions). */
void AppMediaPlayer_Pause(AppMediaPlayer *player);
void AppMediaPlayer_HandleHibernate(AppMediaPlayer *player);
void AppMediaPlayer_HandleActivate(AppMediaPlayer *player, int active);

/* Stop worker, join cleanly, free DIBs, destroy child window, release DLL ref. */
void AppMediaPlayer_Close(AppMediaPlayer *player);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_MEDIA_PLAYER_H */
