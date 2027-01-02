/*
 * app_shell_compat.h - Dynamic LoadLibrary("aygshell.dll") compatibility layer
 *
 * Avoids any static dependency on aygshell.lib so one ARMV4I binary runs across
 * pure Windows CE 5.0 (no aygshell.dll), Windows Mobile 5.0 (Pocket PC and
 * Standard/Smartphone), and Windows Mobile 6.x, while compiling cleanly on
 * Win32 desktop as safe no-ops.
 *
 * Strictly C89 compatible.
 */
#ifndef POSITRON_APP_SHELL_COMPAT_H
#define POSITRON_APP_SHELL_COMPAT_H

#include <windows.h>
#include <aygshell.h>
#ifdef _WIN32_WCE
#include <commdlg.h>
#endif

/* Returns 1 if aygshell.dll was dynamically loaded and not forced off. */
int AppShell_IsAygShellAvailable(void);

/* Returns 1 on Windows Mobile Standard (Smartphone) platform. */
int AppShell_IsSmartphone(void);

/* Force pure CE 5.0 shell degradation (--force-ce5-shell) for testing/CE5. */
void AppShell_SetForceCe5(int force);
int AppShell_IsForceCe5(void);

/* Optional cleanup of cached aygshell.dll module handle on process exit. */
void AppShell_Shutdown(void);

BOOL AppShell_CreateMenuBar(SHMENUBARINFO *pmbi);
BOOL AppShell_InitDialog(SHINITDLGINFO *pshidi);
BOOL AppShell_HandleWMActivate(HWND hwnd, WPARAM wparam, LPARAM lparam,
        SHACTIVATEINFO *psai, DWORD flags);
BOOL AppShell_HandleWMSettingChange(HWND hwnd, WPARAM wparam, LPARAM lparam,
        SHACTIVATEINFO *psai);
BOOL AppShell_SipPreference(HWND hwnd, SIPSTATE state);
BOOL AppShell_SipInfo(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni);
BOOL AppShell_FullScreen(HWND hwnd, DWORD dwState);

#ifndef SHFS_SHOWTASKBAR
#define SHFS_SHOWTASKBAR            0x0001
#define SHFS_HIDETASKBAR            0x0002
#define SHFS_SHOWSIPBUTTON          0x0004
#define SHFS_HIDESIPBUTTON          0x0008
#define SHFS_SHOWSTARTICON          0x0010
#define SHFS_HIDESTARTICON          0x0020
#endif

/* Smartphone/WM hardware Back key (VK_TBACK) override and text-edit helper. */
void AppShell_OverrideBackKey(HWND menu_bar);
void AppShell_SendBackToFocusWindow(UINT message, WPARAM wparam, LPARAM lparam);

#ifdef _WIN32_WCE
/* Returns 1 if accepted, 0 if cancelled, -1 if GetOpenFileNameEx is absent. */
int AppShell_GetOpenFileNameEx(OPENFILENAMEEX *pofnex);
#endif

#endif /* POSITRON_APP_SHELL_COMPAT_H */
