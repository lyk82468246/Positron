/*
 * compat_win32/aygshell.h - Minimal Win32 desktop shim for WM6 <aygshell.h>.
 * Used ONLY by Win32 (x86) builds; ARMV4I uses the real WM6 SDK <aygshell.h>.
 */
#ifndef POSITRON_COMPAT_WIN32_AYGSHELL_H
#define POSITRON_COMPAT_WIN32_AYGSHELL_H

#ifndef I_IMAGENONE
#define I_IMAGENONE (-2)
#endif
#ifndef NOMENU
#define NOMENU 0xFFFF
#endif
#ifndef SHIDIM_FLAGS
#define SHIDIM_FLAGS 0x0001
#endif
#ifndef SHIDIF_SIZEDLGFULLSCREEN
#define SHIDIF_SIZEDLGFULLSCREEN 0x0004
#endif
#ifndef SHIDIF_SIPDOWN
#define SHIDIF_SIPDOWN 0x0008
#endif
#ifndef SHCMBM_GETSUBMENU
#define SHCMBM_GETSUBMENU (WM_USER + 401)
#endif
#ifndef WM_HIBERNATE
#define WM_HIBERNATE 0x03FF
#endif
#ifndef SPI_GETPLATFORMTYPE
#define SPI_GETPLATFORMTYPE 257
#endif
#ifndef SPI_GETOEMINFO
#define SPI_GETOEMINFO 258
#endif
#ifndef SPI_SETSIPINFO
#define SPI_SETSIPINFO 224
#endif
#ifndef SETTINGCHANGE_RESET
#define SETTINGCHANGE_RESET 0x00003002
#endif

#ifndef RC_INVOKED
#include <windows.h>

typedef enum tagSIPSTATE {
    SIP_UP = 0,
    SIP_DOWN,
    SIP_FORCEDOWN,
    SIP_UNCHANGED,
    SIP_INPUTDIALOGINIT
} SIPSTATE;

typedef struct tagSHACTIVATEINFO {
    DWORD cbSize;
    HWND hwndLastFocus;
    UINT fSipUp : 1;
    UINT fSipOnDeactivation : 1;
    UINT fActive : 1;
    UINT fReserved : 29;
} SHACTIVATEINFO;

typedef struct tagSHINITDLGINFO {
    DWORD dwMask;
    HWND hDlg;
    DWORD dwFlags;
} SHINITDLGINFO;

typedef struct tagSHMENUBARINFO {
    DWORD cbSize;
    HWND hwndParent;
    DWORD dwFlags;
    UINT nToolBarId;
    HINSTANCE hInstRes;
    int nBmpId;
    int cBmpImages;
    HWND hwndMB;
    COLORREF clrBk;
} SHMENUBARINFO;

static __inline BOOL SHSipPreference(HWND hwnd, SIPSTATE st) { (void)hwnd; (void)st; return TRUE; }
static __inline BOOL SHInitDialog(SHINITDLGINFO *p) { (void)p; return TRUE; }
static __inline BOOL SHHandleWMActivate(HWND h, WPARAM w, LPARAM l, SHACTIVATEINFO *s, DWORD f) { (void)h; (void)w; (void)l; (void)s; (void)f; return TRUE; }
static __inline BOOL SHHandleWMSettingChange(HWND h, WPARAM w, LPARAM l, SHACTIVATEINFO *s) { (void)h; (void)w; (void)l; (void)s; return TRUE; }
static __inline BOOL SHCreateMenuBar(SHMENUBARINFO *p) { (void)p; return FALSE; }
static __inline void CommandBar_Destroy(HWND h) { (void)h; }
static __inline BOOL IsCommandBarMessage(HWND h, LPMSG m) { (void)h; (void)m; return FALSE; }
#endif /* !RC_INVOKED */

#endif /* POSITRON_COMPAT_WIN32_AYGSHELL_H */
