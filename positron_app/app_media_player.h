/*
 * app_media_player.h - Built-in native media player for positron.exe.
 *
 * Provides two modes sharing one zero-flicker RGB565 offscreen GDI engine:
 *   1. AppMediaPlayer_RunStandalone(): Lightweight standalone process entry
 *      (--play) with its own mutex (isolated from PositronBrowserWindow),
 *      true WM6 SHFullScreen immersion, auto-hiding slim overlay controls,
 *      and WM6 aygshell softkey bar overlay.
 *   2. AppMediaPlayer_Open(): Embedded child view for inline page slots.
 *
 * Lazily loads positron_media.dll via AppMediaLoader (zero idle Slot-0 cost).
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

/* Run the standalone top-level media player process for `url_or_path`.
 * Runs in an independent single-instance player process (separate from the
 * browser mutex so browser + player coexist cleanly on WM6).
 * Returns process exit code (0 on normal close, non-zero on init error). */
int AppMediaPlayer_RunStandalone(HINSTANCE instance,
                                 const char *url_or_path,
                                 int show_command);

/* Open a local file or HTTP(S) URL in an embedded child view inside
 * `parent_hwnd` occupying `rect`. */
AppMediaPlayer *AppMediaPlayer_Open(HINSTANCE instance,
                                    HWND parent_hwnd,
                                    const RECT *rect,
                                    const char *url_or_path,
                                    int is_local,
                                    const WCHAR *cache_dir,
                                    AppMediaCloseCallback on_close,
                                    void *on_close_user_data);

/* Reposition/resize an embedded media player child window on parent WM_SIZE. */
void AppMediaPlayer_SetBounds(AppMediaPlayer *player, const RECT *rect);

/* Returns 1 if the player window is active and visible. */
int AppMediaPlayer_IsVisible(const AppMediaPlayer *player);

/* Returns the player HWND (or NULL). */
HWND AppMediaPlayer_Hwnd(const AppMediaPlayer *player);

/* Pause/lifecycle helpers (e.g. on WM_HIBERNATE or focus transitions). */
void AppMediaPlayer_Pause(AppMediaPlayer *player);
void AppMediaPlayer_HandleHibernate(AppMediaPlayer *player);
void AppMediaPlayer_HandleActivate(AppMediaPlayer *player, int active);

/* Stop worker, join cleanly, free DIBs, destroy window, release DLL ref. */
void AppMediaPlayer_Close(AppMediaPlayer *player);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_APP_MEDIA_PLAYER_H */
