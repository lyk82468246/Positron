/*
 * app_shell_compat.c - Dynamic LoadLibrary("aygshell.dll") compatibility layer
 *
 * Strictly C89 compatible. Resolves aygshell exports by name first, then falls
 * back to verified WM5/WM6 ABI ordinals in case an OEM ROM strips export names.
 */
#include "app_shell_compat.h"
#include <string.h>

static int g_force_ce5_shell = 0;

void AppShell_SetForceCe5(int force)
{
    g_force_ce5_shell = force ? 1 : 0;
    if (g_force_ce5_shell) {
        AppShell_Shutdown();
    }
}

int AppShell_IsForceCe5(void)
{
    return g_force_ce5_shell;
}

#ifdef _WIN32_WCE

typedef BOOL (WINAPI *pfn_SHCreateMenuBar_t)(SHMENUBARINFO *);
typedef BOOL (WINAPI *pfn_SHInitDialog_t)(PSHINITDLGINFO);
typedef BOOL (WINAPI *pfn_SHHandleWMActivate_t)(HWND, WPARAM, LPARAM,
        SHACTIVATEINFO *, DWORD);
typedef BOOL (WINAPI *pfn_SHHandleWMSettingChange_t)(HWND, WPARAM, LPARAM,
        SHACTIVATEINFO *);
typedef BOOL (WINAPI *pfn_SHSipInfo_t)(UINT, UINT, PVOID, UINT);
typedef BOOL (WINAPI *pfn_SHSipPreference_t)(HWND, SIPSTATE);
typedef BOOL (WINAPI *pfn_SHFullScreen_t)(HWND, DWORD);
typedef BOOL (WINAPI *pfn_GetOpenFileNameEx_t)(LPOPENFILENAMEEX);
typedef void (WINAPI *pfn_SHSendBackToFocusWindow_t)(UINT, WPARAM, LPARAM);

/* Verified WM5/WM6 aygshell.dll ABI ordinals (fallback if names stripped). */
#define APP_SHELL_ORD_SHSipInfo                  4
#define APP_SHELL_ORD_SHSipPreference           21
#define APP_SHELL_ORD_SHCreateMenuBar           34
#define APP_SHELL_ORD_SHInitDialog              56
#define APP_SHELL_ORD_SHFullScreen              65
#define APP_SHELL_ORD_SHHandleWMSettingChange   83
#define APP_SHELL_ORD_SHHandleWMActivate        84
#define APP_SHELL_ORD_SHSendBackToFocusWindow   97
#define APP_SHELL_ORD_GetOpenFileNameEx       2042

#ifndef SHCMBM_OVERRIDEKEY
#define SHCMBM_OVERRIDEKEY (WM_USER + 403)
#endif
#ifndef SHMBOF_NODEFAULT
#define SHMBOF_NODEFAULT 0x00000001
#endif
#ifndef SHMBOF_NOTIFY
#define SHMBOF_NOTIFY 0x00000002
#endif
#ifndef VK_TBACK
#define VK_TBACK VK_ESCAPE
#endif

typedef struct AppShellState {
    int initialized;
    int platform_checked;
    int is_smartphone;
    HMODULE module;
    pfn_SHCreateMenuBar_t pSHCreateMenuBar;
    pfn_SHInitDialog_t pSHInitDialog;
    pfn_SHHandleWMActivate_t pSHHandleWMActivate;
    pfn_SHHandleWMSettingChange_t pSHHandleWMSettingChange;
    pfn_SHSipInfo_t pSHSipInfo;
    pfn_SHSipPreference_t pSHSipPreference;
    pfn_SHFullScreen_t pSHFullScreen;
    pfn_GetOpenFileNameEx_t pGetOpenFileNameEx;
    pfn_SHSendBackToFocusWindow_t pSHSendBackToFocusWindow;
} AppShellState;

static AppShellState g_shell;

static FARPROC app_shell_resolve(HMODULE mod, LPCWSTR name, WORD ordinal)
{
    FARPROC proc;

    if (mod == NULL) {
        return NULL;
    }
    proc = GetProcAddress(mod, name);
    if (proc == NULL && ordinal != 0) {
        proc = GetProcAddress(mod, (LPCWSTR) MAKEINTRESOURCEW(ordinal));
    }
    return proc;
}

static void app_shell_ensure_loaded(void)
{
    if (g_shell.initialized) {
        return;
    }
    g_shell.initialized = 1;
    if (g_force_ce5_shell) {
        return;
    }
    g_shell.module = LoadLibraryW(L"aygshell.dll");
    if (g_shell.module == NULL) {
        return;
    }
    g_shell.pSHCreateMenuBar = (pfn_SHCreateMenuBar_t) app_shell_resolve(
            g_shell.module, L"SHCreateMenuBar", APP_SHELL_ORD_SHCreateMenuBar);
    g_shell.pSHInitDialog = (pfn_SHInitDialog_t) app_shell_resolve(
            g_shell.module, L"SHInitDialog", APP_SHELL_ORD_SHInitDialog);
    g_shell.pSHHandleWMActivate = (pfn_SHHandleWMActivate_t) app_shell_resolve(
            g_shell.module, L"SHHandleWMActivate",
            APP_SHELL_ORD_SHHandleWMActivate);
    g_shell.pSHHandleWMSettingChange = (pfn_SHHandleWMSettingChange_t)
            app_shell_resolve(g_shell.module, L"SHHandleWMSettingChange",
            APP_SHELL_ORD_SHHandleWMSettingChange);
    g_shell.pSHSipInfo = (pfn_SHSipInfo_t) app_shell_resolve(
            g_shell.module, L"SHSipInfo", APP_SHELL_ORD_SHSipInfo);
    g_shell.pSHSipPreference = (pfn_SHSipPreference_t) app_shell_resolve(
            g_shell.module, L"SHSipPreference", APP_SHELL_ORD_SHSipPreference);
    g_shell.pSHFullScreen = (pfn_SHFullScreen_t) app_shell_resolve(
            g_shell.module, L"SHFullScreen", APP_SHELL_ORD_SHFullScreen);
    g_shell.pGetOpenFileNameEx = (pfn_GetOpenFileNameEx_t) app_shell_resolve(
            g_shell.module, L"GetOpenFileNameEx",
            APP_SHELL_ORD_GetOpenFileNameEx);
    g_shell.pSHSendBackToFocusWindow = (pfn_SHSendBackToFocusWindow_t)
            app_shell_resolve(g_shell.module, L"SHSendBackToFocusWindow",
            APP_SHELL_ORD_SHSendBackToFocusWindow);
}

int AppShell_IsAygShellAvailable(void)
{
    app_shell_ensure_loaded();
    return (g_shell.module != NULL && g_shell.pSHCreateMenuBar != NULL) ? 1 : 0;
}

int AppShell_IsSmartphone(void)
{
    WCHAR platform[64];

    if (!g_shell.platform_checked) {
        g_shell.platform_checked = 1;
        g_shell.is_smartphone = 0;
        memset(platform, 0, sizeof(platform));
        if (SystemParametersInfoW(SPI_GETPLATFORMTYPE,
                sizeof(platform), platform, 0)) {
            platform[(sizeof(platform) / sizeof(platform[0])) - 1] = L'\0';
            if (lstrcmpiW(platform, L"SmartPhone") == 0) {
                g_shell.is_smartphone = 1;
            }
        }
    }
    return g_shell.is_smartphone;
}

void AppShell_Shutdown(void)
{
    if (g_shell.module != NULL) {
        FreeLibrary(g_shell.module);
    }
    g_shell.initialized = 0;
    g_shell.module = NULL;
    g_shell.pSHCreateMenuBar = NULL;
    g_shell.pSHInitDialog = NULL;
    g_shell.pSHHandleWMActivate = NULL;
    g_shell.pSHHandleWMSettingChange = NULL;
    g_shell.pSHSipInfo = NULL;
    g_shell.pSHSipPreference = NULL;
    g_shell.pSHFullScreen = NULL;
    g_shell.pGetOpenFileNameEx = NULL;
    g_shell.pSHSendBackToFocusWindow = NULL;
}

BOOL AppShell_CreateMenuBar(SHMENUBARINFO *pmbi)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHCreateMenuBar != NULL && pmbi != NULL) {
        return g_shell.pSHCreateMenuBar(pmbi);
    }
    if (pmbi != NULL) {
        pmbi->hwndMB = NULL;
    }
    return FALSE;
}

BOOL AppShell_InitDialog(SHINITDLGINFO *pshidi)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHInitDialog != NULL && pshidi != NULL) {
        return g_shell.pSHInitDialog(pshidi);
    }
    return FALSE;
}

BOOL AppShell_HandleWMActivate(HWND hwnd, WPARAM wparam, LPARAM lparam,
        SHACTIVATEINFO *psai, DWORD flags)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHHandleWMActivate != NULL) {
        return g_shell.pSHHandleWMActivate(hwnd, wparam, lparam, psai, flags);
    }
    return FALSE;
}

BOOL AppShell_HandleWMSettingChange(HWND hwnd, WPARAM wparam, LPARAM lparam,
        SHACTIVATEINFO *psai)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHHandleWMSettingChange != NULL) {
        return g_shell.pSHHandleWMSettingChange(hwnd, wparam, lparam, psai);
    }
    return FALSE;
}

BOOL AppShell_SipPreference(HWND hwnd, SIPSTATE state)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHSipPreference != NULL && hwnd != NULL) {
        return g_shell.pSHSipPreference(hwnd, state);
    }
    return FALSE;
}

BOOL AppShell_SipInfo(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHSipInfo != NULL) {
        return g_shell.pSHSipInfo(uiAction, uiParam, pvParam, fWinIni);
    }
    if (uiAction == SPI_GETSIPINFO && pvParam != NULL) {
        SIPINFO *sip = (SIPINFO *) pvParam;
        sip->fdwFlags = 0;
    }
    return FALSE;
}

BOOL AppShell_FullScreen(HWND hwnd, DWORD dwState)
{
    app_shell_ensure_loaded();
    if (g_shell.pSHFullScreen != NULL && hwnd != NULL) {
        return g_shell.pSHFullScreen(hwnd, dwState);
    }
    return FALSE;
}

int AppShell_GetOpenFileNameEx(OPENFILENAMEEX *pofnex)
{
    app_shell_ensure_loaded();
    if (g_shell.pGetOpenFileNameEx == NULL || pofnex == NULL) {
        return -1;
    }
    return g_shell.pGetOpenFileNameEx(pofnex) ? 1 : 0;
}

void AppShell_OverrideBackKey(HWND menu_bar)
{
    if (menu_bar == NULL || !AppShell_IsAygShellAvailable()) {
        return;
    }
    SendMessage(menu_bar, SHCMBM_OVERRIDEKEY, VK_TBACK,
            MAKELPARAM(SHMBOF_NODEFAULT | SHMBOF_NOTIFY,
                       SHMBOF_NODEFAULT | SHMBOF_NOTIFY));
}

void AppShell_SendBackToFocusWindow(UINT message, WPARAM wparam, LPARAM lparam)
{
    HWND focus;

    app_shell_ensure_loaded();
    if (g_shell.pSHSendBackToFocusWindow != NULL) {
        g_shell.pSHSendBackToFocusWindow(message, wparam, lparam);
        return;
    }
    if ((LOWORD(lparam) & 0x1000) == 0) {
        focus = GetFocus();
        if (focus != NULL) {
            SendMessage(focus, WM_CHAR, VK_BACK, 1);
        }
    }
}

#else /* Win32 desktop */

int AppShell_IsAygShellAvailable(void) { return 0; }
int AppShell_IsSmartphone(void) { return 0; }
void AppShell_Shutdown(void) {}

BOOL AppShell_CreateMenuBar(SHMENUBARINFO *pmbi)
{
    if (pmbi != NULL) pmbi->hwndMB = NULL;
    return FALSE;
}

BOOL AppShell_InitDialog(SHINITDLGINFO *pshidi)
{
    (void) pshidi;
    return TRUE;
}

BOOL AppShell_HandleWMActivate(HWND hwnd, WPARAM wparam, LPARAM lparam,
        SHACTIVATEINFO *psai, DWORD flags)
{
    (void) hwnd; (void) wparam; (void) lparam; (void) psai; (void) flags;
    return TRUE;
}

BOOL AppShell_HandleWMSettingChange(HWND hwnd, WPARAM wparam, LPARAM lparam,
        SHACTIVATEINFO *psai)
{
    (void) hwnd; (void) wparam; (void) lparam; (void) psai;
    return TRUE;
}

BOOL AppShell_SipPreference(HWND hwnd, SIPSTATE state)
{
    (void) hwnd; (void) state;
    return TRUE;
}

BOOL AppShell_SipInfo(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni)
{
    (void) uiAction; (void) uiParam; (void) pvParam; (void) fWinIni;
    return FALSE;
}

BOOL AppShell_FullScreen(HWND hwnd, DWORD dwState)
{
    (void) hwnd; (void) dwState;
    return FALSE;
}

void AppShell_OverrideBackKey(HWND menu_bar)
{
    (void) menu_bar;
}

void AppShell_SendBackToFocusWindow(UINT message, WPARAM wparam, LPARAM lparam)
{
    (void) message; (void) wparam; (void) lparam;
}

#endif /* _WIN32_WCE */
