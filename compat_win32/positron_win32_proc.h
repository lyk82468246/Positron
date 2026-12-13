/*
 * compat_win32/positron_win32_proc.h - Force-included ONLY on Win32 builds of
 * positron_app so WinCE wide-string GetProcAddress(mod, L"..."/TEXT("..."))
 * calls compile and resolve cleanly against desktop Win32 ANSI GetProcAddress.
 */
#ifndef POSITRON_COMPAT_WIN32_PROC_H
#define POSITRON_COMPAT_WIN32_PROC_H

#ifndef _WIN32_WCE
#include <winsock2.h>
#include <windows.h>

#ifndef VER_PLATFORM_WIN32_CE
#define VER_PLATFORM_WIN32_CE 3
#endif
#ifndef SPI_GETPLATFORMTYPE
#define SPI_GETPLATFORMTYPE 257
#endif
#ifndef SPI_GETOEMINFO
#define SPI_GETOEMINFO 258
#endif

static __inline FARPROC positron_win32_get_proc_w(HMODULE mod, LPCWSTR name)
{
    char ascii[128];
    int i;
    if (name == NULL) {
        return NULL;
    }
    if (((ULONG_PTR) name >> 16) == 0) {
        return GetProcAddress(mod, (LPCSTR) name);
    }
    for (i = 0; i < 127 && name[i] != L'\0'; ++i) {
        ascii[i] = (char) name[i];
    }
    ascii[i] = '\0';
    return GetProcAddress(mod, ascii);
}

#define GetProcAddress(m, n) positron_win32_get_proc_w((m), (n))
#endif /* !_WIN32_WCE */

#endif /* POSITRON_COMPAT_WIN32_PROC_H */
