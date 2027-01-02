/*
 * Positron Windows CE / Windows Mobile CAB Setup DLL (positron_setup.dll).
 *
 * Pure Win32 C89 DLL (COREDLL.dll imports only, /subsystem:windowsce,5.00,
 * zero Positron product DLL dependencies, zero static toolhelp/aygshell
 * imports).
 *
 * Responsibilities:
 *   1. Install_Init / Uninstall_Init: gracefully close running Positron
 *      browser, standalone PXI, and standalone media player windows so
 *      wceload.exe can replace or remove binaries without a reboot.
 *   2. Install_Init: verify free space on \Windows and the target install
 *      volume before extraction; record a transient upgrade marker when
 *      upgrading an existing installation so Uninstall_Exit never prompts
 *      to wipe user data during an in-place upgrade.
 *   3. Install_Exit / Uninstall_Init: register/unregister the three bundled
 *      TTF fallback fonts via AddFontResourceW/RemoveFontResourceW and
 *      broadcast WM_FONTCHANGE so fonts work immediately without rebooting
 *      and do not stay locked during uninstall.
 *   4. Install_Exit: trigger automatic rollback (codeINSTALL_EXIT_UNINSTALL)
 *      if any payload file failed to extract, preventing mixed-version DLLs;
 *      ensure HKLM\Software\Positron\InstallDir records the real directory.
 *   5. Uninstall_Exit: on pure interactive uninstall (not upgrade, not
 *      silent /noui), optionally remove runtime user data (positron.db,
 *      apps\, icons\, owned PXI Start Menu shortcuts) with No as default.
 */

#include <windows.h>
#include <tlhelp32.h>
#include <ce_setup.h>

#define PSETUP_WIN_CLASS_BROWSER   L"PositronBrowserWindow"
#define PSETUP_WIN_CLASS_MEDIA     L"PositronMediaPlayerStandaloneWindow"
#define PSETUP_EXE_NAME            L"positron.exe"
#define PSETUP_REG_POSITRON        L"Software\\Positron"
#define PSETUP_REG_STATE           L"Software\\PositronSetup"
#define PSETUP_REG_UPGRADE_TICK    L"UpgradeTick"

#define PSETUP_UPGRADE_WINDOW_MS   120000UL
#define PSETUP_CLOSE_WAIT_MS       4500UL
#define PSETUP_CLOSE_STEP_MS       100UL
#define PSETUP_KILL_WAIT_MS        1500UL
#define PSETUP_MAX_DELETE_DEPTH    6

#define PSETUP_CSIDL_PROGRAMS      0x0002
#define PSETUP_CSIDL_WINDOWS       0x0024

#ifndef TH32CS_SNAPNOHEAPS
#define TH32CS_SNAPNOHEAPS         0x40000000
#endif

typedef HANDLE (WINAPI *pfn_CreateToolhelp32Snapshot_t)(DWORD, DWORD);
typedef BOOL (WINAPI *pfn_Process32First_t)(HANDLE, LPPROCESSENTRY32);
typedef BOOL (WINAPI *pfn_Process32Next_t)(HANDLE, LPPROCESSENTRY32);
typedef BOOL (WINAPI *pfn_CloseToolhelp32Snapshot_t)(HANDLE);
typedef LANGID (WINAPI *pfn_GetLangId_t)(void);
typedef BOOL (WINAPI *pfn_SHGetSpecialFolderPath_t)(HWND, LPWSTR, int, BOOL);

static const WCHAR *g_font_files[] = {
    L"PositronSymbolsBasic.ttf",
    L"PositronSymbols.ttf",
    L"PositronEmoji.ttf"
};

static WCHAR g_uninstall_dir[MAX_PATH];
static int g_is_upgrade = 0;

static void psetup_zero(void *ptr, DWORD bytes)
{
    unsigned char *p;
    DWORD i;

    p = (unsigned char *)ptr;
    for (i = 0; i < bytes; i++) {
        p[i] = 0;
    }
}

static int psetup_is_interactive(HWND hwndParent)
{
    return (hwndParent != NULL && IsWindow(hwndParent) &&
            IsWindowVisible(hwndParent)) ? 1 : 0;
}

static LANGID psetup_call_lang(HMODULE core, const WCHAR *name)
{
    pfn_GetLangId_t fn;

    if (core == NULL || name == NULL) {
        return 0;
    }
    fn = (pfn_GetLangId_t)GetProcAddress(core, name);
    return (fn != NULL) ? fn() : 0;
}

static int psetup_is_zh_cn(void)
{
    HMODULE core;
    LANGID lang;
    WORD primary;
    WORD sublang;

    core = GetModuleHandleW(L"coredll.dll");
    lang = psetup_call_lang(core, L"GetUserDefaultUILanguage");
    if (lang == 0) {
        lang = psetup_call_lang(core, L"GetSystemDefaultUILanguage");
    }
    if (lang == 0) {
        lang = psetup_call_lang(core, L"GetUserDefaultLangID");
    }
    if (lang == 0) {
        lang = psetup_call_lang(core, L"GetSystemDefaultLangID");
    }
    primary = (WORD)(lang & 0x03FF);
    sublang = (WORD)(lang >> 10);
    if (primary == 0x04 &&
            (sublang == 0x02 || sublang == 0x04 || sublang == 0x00)) {
        return 1;
    }
    return 0;
}

static void psetup_copy_str(WCHAR *dst, DWORD cap, const WCHAR *src)
{
    DWORD i;

    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = L'\0';
        return;
    }
    i = 0;
    while (i + 1 < cap && src[i] != L'\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = L'\0';
}

static int psetup_join_path(WCHAR out_path[MAX_PATH], const WCHAR *dir,
        const WCHAR *leaf)
{
    DWORD dlen;
    DWORD llen;
    DWORD need_sep;

    if (out_path == NULL || dir == NULL || leaf == NULL) {
        return 0;
    }
    dlen = (DWORD)lstrlenW(dir);
    llen = (DWORD)lstrlenW(leaf);
    while (dlen > 1 && (dir[dlen - 1] == L'\\' || dir[dlen - 1] == L'/')) {
        dlen--;
    }
    need_sep = (dlen > 0 && dir[dlen - 1] != L'\\' &&
            dir[dlen - 1] != L'/') ? 1 : 0;
    if (dlen + need_sep + llen + 1 > MAX_PATH) {
        out_path[0] = L'\0';
        return 0;
    }
    if (dlen > 0) {
        DWORD i;
        for (i = 0; i < dlen; i++) {
            out_path[i] = dir[i];
        }
    }
    if (need_sep) {
        out_path[dlen] = L'\\';
    }
    lstrcpyW(out_path + dlen + need_sep, leaf);
    return 1;
}

static void psetup_get_special_dir(int csidl, const WCHAR *fallback,
        WCHAR out_dir[MAX_PATH])
{
    HMODULE core;
    pfn_SHGetSpecialFolderPath_t fn;

    out_dir[0] = L'\0';
    core = GetModuleHandleW(L"coredll.dll");
    if (core != NULL) {
        fn = (pfn_SHGetSpecialFolderPath_t)GetProcAddress(
                core, L"SHGetSpecialFolderPath");
        if (fn != NULL && fn(NULL, out_dir, csidl, FALSE) &&
                out_dir[0] != L'\0') {
            return;
        }
    }
    psetup_copy_str(out_dir, MAX_PATH, fallback);
}

static void psetup_get_windows_dir(WCHAR out_dir[MAX_PATH])
{
    psetup_get_special_dir(PSETUP_CSIDL_WINDOWS, L"\\Windows", out_dir);
}

static void psetup_get_programs_dir(WCHAR out_dir[MAX_PATH])
{
    psetup_get_special_dir(PSETUP_CSIDL_PROGRAMS,
            L"\\Windows\\Start Menu\\Programs", out_dir);
}

/* ---- Running instance shutdown ---- */

typedef struct EnumCloseContext {
    int send_close;
    int found_count;
} EnumCloseContext;

static BOOL CALLBACK psetup_enum_windows_cb(HWND hwnd, LPARAM lparam)
{
    EnumCloseContext *ctx;
    WCHAR cls[64];
    int len;

    ctx = (EnumCloseContext *)lparam;
    if (ctx == NULL || !IsWindow(hwnd)) {
        return TRUE;
    }
    cls[0] = L'\0';
    len = GetClassNameW(hwnd, cls, (int)(sizeof(cls) / sizeof(cls[0])));
    if (len <= 0) {
        return TRUE;
    }
    if (lstrcmpiW(cls, PSETUP_WIN_CLASS_BROWSER) == 0 ||
            lstrcmpiW(cls, PSETUP_WIN_CLASS_MEDIA) == 0) {
        ctx->found_count++;
        if (ctx->send_close) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
    }
    return TRUE;
}

static int psetup_scan_windows(int send_close)
{
    EnumCloseContext ctx;

    ctx.send_close = send_close;
    ctx.found_count = 0;
    EnumWindows(psetup_enum_windows_cb, (LPARAM)&ctx);
    return ctx.found_count;
}

typedef struct ToolhelpApi {
    HMODULE mod;
    pfn_CreateToolhelp32Snapshot_t create_snap;
    pfn_Process32First_t proc_first;
    pfn_Process32Next_t proc_next;
    pfn_CloseToolhelp32Snapshot_t close_snap;
} ToolhelpApi;

static int psetup_toolhelp_open(ToolhelpApi *api)
{
    psetup_zero(api, sizeof(*api));
    api->mod = LoadLibraryW(L"toolhelp.dll");
    if (api->mod == NULL) {
        return 0;
    }
    api->create_snap = (pfn_CreateToolhelp32Snapshot_t)
            GetProcAddress(api->mod, L"CreateToolhelp32Snapshot");
    api->proc_first = (pfn_Process32First_t)
            GetProcAddress(api->mod, L"Process32First");
    api->proc_next = (pfn_Process32Next_t)
            GetProcAddress(api->mod, L"Process32Next");
    api->close_snap = (pfn_CloseToolhelp32Snapshot_t)
            GetProcAddress(api->mod, L"CloseToolhelp32Snapshot");
    if (api->create_snap == NULL || api->proc_first == NULL ||
            api->proc_next == NULL || api->close_snap == NULL) {
        FreeLibrary(api->mod);
        psetup_zero(api, sizeof(*api));
        return 0;
    }
    return 1;
}

static void psetup_toolhelp_close(ToolhelpApi *api)
{
    if (api != NULL && api->mod != NULL) {
        FreeLibrary(api->mod);
        psetup_zero(api, sizeof(*api));
    }
}

static const WCHAR *psetup_basename(const WCHAR *path)
{
    const WCHAR *base;
    const WCHAR *p;

    if (path == NULL) {
        return L"";
    }
    base = path;
    for (p = path; *p != L'\0'; p++) {
        if (*p == L'\\' || *p == L'/') {
            base = p + 1;
        }
    }
    return base;
}

static int psetup_count_positron_procs(ToolhelpApi *api, int terminate_all)
{
    HANDLE snap;
    PROCESSENTRY32 pe;
    DWORD self_pid;
    int count;

    if (api == NULL || api->mod == NULL) {
        return -1;
    }
    snap = api->create_snap(TH32CS_SNAPPROCESS | TH32CS_SNAPNOHEAPS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return -1;
    }
    self_pid = GetCurrentProcessId();
    count = 0;
    psetup_zero(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (api->proc_first(snap, &pe)) {
        do {
            if (pe.th32ProcessID != self_pid &&
                    lstrcmpiW(psetup_basename(pe.szExeFile),
                    PSETUP_EXE_NAME) == 0) {
                count++;
                if (terminate_all) {
                    HANDLE proc;
                    proc = OpenProcess(0, FALSE, pe.th32ProcessID);
                    if (proc != NULL) {
                        TerminateProcess(proc, 1);
                        CloseHandle(proc);
                    }
                }
            }
            psetup_zero(&pe, sizeof(pe));
            pe.dwSize = sizeof(pe);
        } while (api->proc_next(snap, &pe));
    }
    api->close_snap(snap);
    return count;
}

static int psetup_any_running(ToolhelpApi *api)
{
    int procs;

    if (psetup_scan_windows(0) > 0) {
        return 1;
    }
    procs = psetup_count_positron_procs(api, 0);
    if (procs > 0) {
        return 1;
    }
    return 0;
}

/* Returns 1 if Positron is cleanly stopped (safe to proceed), 0 if user cancelled. */
static int psetup_close_running_instances(HWND hwndParent)
{
    ToolhelpApi api;
    int has_th;
    int interactive;
    int zh;

    has_th = psetup_toolhelp_open(&api);
    interactive = psetup_is_interactive(hwndParent);
    zh = psetup_is_zh_cn();

    for (;;) {
        DWORD waited;

        if (!psetup_any_running(has_th ? &api : NULL)) {
            if (has_th) {
                psetup_toolhelp_close(&api);
            }
            return 1;
        }

        psetup_scan_windows(1);
        for (waited = 0; waited < PSETUP_CLOSE_WAIT_MS;
                waited += PSETUP_CLOSE_STEP_MS) {
            Sleep(PSETUP_CLOSE_STEP_MS);
            if (!psetup_any_running(has_th ? &api : NULL)) {
                if (has_th) {
                    psetup_toolhelp_close(&api);
                }
                return 1;
            }
            if (waited == 1500UL) {
                psetup_scan_windows(1);
            }
        }

        if (interactive) {
            int choice;
            choice = MessageBoxW(hwndParent,
                    zh ?
                    L"Positron \x6b63\x5728\x8fd0\x884c\xff0c\x8bf7\x5148\x5173\x95ed\x5b83\x540e\x70b9\x51fb\x201c\x91cd\x8bd5\x201d\xff0c\x6216\x70b9\x51fb\x201c\x53d6\x6d88\x201d\x3002" :
                    L"Positron is still running. Please close it and tap Retry, or tap Cancel.",
                    L"Positron",
                    MB_RETRYCANCEL | MB_ICONWARNING);
            if (choice != IDRETRY) {
                if (has_th) {
                    psetup_toolhelp_close(&api);
                }
                return 0;
            }
        } else {
            /* Unattended /noui install or uninstall: do not hang on a modal
             * dialog; terminate remaining stuck positron.exe processes. */
            if (has_th) {
                psetup_count_positron_procs(&api, 1);
                for (waited = 0; waited < PSETUP_KILL_WAIT_MS;
                        waited += PSETUP_CLOSE_STEP_MS) {
                    Sleep(PSETUP_CLOSE_STEP_MS);
                    if (!psetup_any_running(&api)) {
                        break;
                    }
                }
                psetup_toolhelp_close(&api);
            }
            return 1;
        }
    }
}

/* ---- Font registration / unregistration ---- */

static void psetup_manage_fonts(int register_fonts)
{
    WCHAR win_dir[MAX_PATH];
    WCHAR fonts_dir[MAX_PATH];
    WCHAR font_path[MAX_PATH];
    DWORD i;
    int changed;

    psetup_get_windows_dir(win_dir);
    if (!psetup_join_path(fonts_dir, win_dir, L"fonts")) {
        return;
    }
    changed = 0;
    for (i = 0; i < (DWORD)(sizeof(g_font_files) / sizeof(g_font_files[0]));
            i++) {
        if (!psetup_join_path(font_path, fonts_dir, g_font_files[i])) {
            continue;
        }
        if (register_fonts) {
            if (GetFileAttributesW(font_path) != 0xFFFFFFFFUL) {
                if (AddFontResourceW(font_path) > 0) {
                    changed = 1;
                }
            }
        } else {
            if (RemoveFontResourceW(font_path)) {
                changed = 1;
            }
        }
    }
    if (changed) {
        PostMessageW(HWND_BROADCAST, WM_FONTCHANGE, 0, 0);
    }
}

/* ---- Upgrade marker in HKCU\Software\PositronSetup ---- */

static int psetup_has_existing_install_reg(void)
{
    HKEY key;

    key = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PSETUP_REG_POSITRON, 0, 0,
            &key) == ERROR_SUCCESS) {
        RegCloseKey(key);
        return 1;
    }
    return 0;
}

static void psetup_set_upgrade_marker(void)
{
    HKEY key;
    DWORD disp;
    DWORD tick;

    key = NULL;
    disp = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, PSETUP_REG_STATE, 0, NULL, 0, 0,
            NULL, &key, &disp) == ERROR_SUCCESS) {
        tick = GetTickCount();
        RegSetValueExW(key, PSETUP_REG_UPGRADE_TICK, 0, REG_DWORD,
                (const BYTE *)&tick, sizeof(tick));
        RegCloseKey(key);
    }
}

static int psetup_check_upgrade_marker(void)
{
    HKEY key;
    DWORD type;
    DWORD tick;
    DWORD bytes;
    DWORD elapsed;

    key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, PSETUP_REG_STATE, 0, 0,
            &key) != ERROR_SUCCESS) {
        return 0;
    }
    type = 0;
    tick = 0;
    bytes = sizeof(tick);
    if (RegQueryValueExW(key, PSETUP_REG_UPGRADE_TICK, NULL, &type,
            (LPBYTE)&tick, &bytes) != ERROR_SUCCESS ||
            type != REG_DWORD || bytes != sizeof(tick)) {
        RegCloseKey(key);
        return 0;
    }
    RegCloseKey(key);
    elapsed = GetTickCount() - tick;
    return (elapsed < PSETUP_UPGRADE_WINDOW_MS) ? 1 : 0;
}

static void psetup_clear_upgrade_marker(void)
{
    RegDeleteKeyW(HKEY_CURRENT_USER, PSETUP_REG_STATE);
}

/* ---- Disk space pre-check ---- */

static int psetup_get_free_bytes_for_path(const WCHAR *path,
        ULARGE_INTEGER *out_free)
{
    WCHAR probe[MAX_PATH];
    DWORD len;

    if (out_free == NULL) {
        return 0;
    }
    out_free->QuadPart = 0;
    if (path == NULL || path[0] == L'\0') {
        return GetDiskFreeSpaceExW(L"\\", out_free, NULL, NULL) ? 1 : 0;
    }
    psetup_copy_str(probe, MAX_PATH, path);
    for (;;) {
        DWORD attr;
        attr = GetFileAttributesW(probe);
        if (attr != 0xFFFFFFFFUL && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (GetDiskFreeSpaceExW(probe, out_free, NULL, NULL)) {
                return 1;
            }
        }
        len = (DWORD)lstrlenW(probe);
        while (len > 1 && (probe[len - 1] == L'\\' ||
                probe[len - 1] == L'/')) {
            len--;
        }
        if (len <= 1) {
            break;
        }
        while (len > 1 && probe[len - 1] != L'\\' &&
                probe[len - 1] != L'/') {
            len--;
        }
        if (len <= 1) {
            probe[0] = L'\\';
            probe[1] = L'\0';
            return GetDiskFreeSpaceExW(probe, out_free, NULL, NULL) ? 1 : 0;
        }
        probe[len - 1] = L'\0';
    }
    return GetDiskFreeSpaceExW(L"\\", out_free, NULL, NULL) ? 1 : 0;
}

static int psetup_same_volume(const WCHAR *a, const WCHAR *b)
{
    ULARGE_INTEGER fa, ta, fb, tb;

    if (!psetup_get_free_bytes_for_path(a, &fa)) {
        return 0;
    }
    if (!psetup_get_free_bytes_for_path(b, &fb)) {
        return 0;
    }
    /* Compare total volume size as a lightweight CE volume identity check. */
    ta.QuadPart = 0;
    tb.QuadPart = 0;
    GetDiskFreeSpaceExW(L"\\", &fa, &ta, NULL);
    if (b != NULL && b[0] == L'\\' && b[1] != L'\0') {
        WCHAR probe[MAX_PATH];
        DWORD i;
        probe[0] = L'\\';
        i = 1;
        while (i + 1 < MAX_PATH && b[i] != L'\0' && b[i] != L'\\') {
            probe[i] = b[i];
            i++;
        }
        probe[i] = L'\0';
        if (GetDiskFreeSpaceExW(probe, &fb, &tb, NULL) &&
                ta.QuadPart > 0 && tb.QuadPart > 0) {
            return (ta.QuadPart == tb.QuadPart) ? 1 : 0;
        }
    }
    return 1;
}

static int psetup_check_free_space(HWND hwndParent, BOOL is_upgrade,
        const WCHAR *install_dir)
{
    WCHAR win_dir[MAX_PATH];
    ULARGE_INTEGER win_free;
    ULARGE_INTEGER dst_free;
    DWORD need_win_mb;
    DWORD need_dst_mb;
    int same_vol;
    int zh;

    psetup_get_windows_dir(win_dir);
    same_vol = psetup_same_volume(win_dir, install_dir);
    if (same_vol) {
        need_win_mb = is_upgrade ? 3UL : 7UL;
        need_dst_mb = 0UL;
    } else {
        need_win_mb = is_upgrade ? 2UL : 5UL;
        need_dst_mb = is_upgrade ? 1UL : 2UL;
    }

    zh = psetup_is_zh_cn();
    if (psetup_get_free_bytes_for_path(win_dir, &win_free)) {
        if (win_free.QuadPart < (((ULONGLONG)need_win_mb) << 20)) {
            if (psetup_is_interactive(hwndParent)) {
                MessageBoxW(hwndParent,
                        zh ?
                        L"\x8bbe\x5907\x4e3b\x5b58\x50a8\x7a7a\x95f4\x4e0d\x8db3\uff08\\Windows \x9700\x8981\x81f3\x5c11 5-7 MB \x53ef\x7528\x7a7a\x95f4\uff09\uff0c\x65e0\x6cd5\x5b89\x88c5 Positron\x3002" :
                        L"Insufficient device main storage (at least 5-7 MB free required in \\Windows) to install Positron.",
                        L"Positron",
                        MB_OK | MB_ICONERROR);
            }
            return 0;
        }
    }

    if (need_dst_mb > 0 && install_dir != NULL && install_dir[0] != L'\0' &&
            psetup_get_free_bytes_for_path(install_dir, &dst_free)) {
        if (dst_free.QuadPart < (((ULONGLONG)need_dst_mb) << 20)) {
            if (psetup_is_interactive(hwndParent)) {
                MessageBoxW(hwndParent,
                        zh ?
                        L"\x76ee\x6807\x5b89\x88c5\x4f4d\x7f6e\x53ef\x7528\x7a7a\x95f4\x4e0d\x8db3\uff0c\x65e0\x6cd5\x5b89\x88c5 Positron\x3002" :
                        L"Insufficient free space in the selected installation location for Positron.",
                        L"Positron",
                        MB_OK | MB_ICONERROR);
            }
            return 0;
        }
    }
    return 1;
}

/* ---- Runtime user-data & owned PXI shortcut cleanup ---- */

static int psetup_path_exists(const WCHAR *path)
{
    return (path != NULL && path[0] != L'\0' &&
            GetFileAttributesW(path) != 0xFFFFFFFFUL) ? 1 : 0;
}

static void psetup_delete_file_if_present(const WCHAR *dir, const WCHAR *name)
{
    WCHAR path[MAX_PATH];

    if (psetup_join_path(path, dir, name)) {
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path);
    }
}

static void psetup_remove_tree(const WCHAR *dir, int depth)
{
    HANDLE heap;
    WIN32_FIND_DATAW *fd;
    WCHAR *pattern;
    WCHAR *child;
    HANDLE find;

    if (dir == NULL || dir[0] == L'\0' || depth > PSETUP_MAX_DELETE_DEPTH) {
        return;
    }
    if (!psetup_path_exists(dir)) {
        return;
    }
    heap = GetProcessHeap();
    fd = (WIN32_FIND_DATAW *)HeapAlloc(heap, 0, sizeof(WIN32_FIND_DATAW));
    pattern = (WCHAR *)HeapAlloc(heap, 0, MAX_PATH * sizeof(WCHAR));
    child = (WCHAR *)HeapAlloc(heap, 0, MAX_PATH * sizeof(WCHAR));
    if (fd == NULL || pattern == NULL || child == NULL) {
        if (fd != NULL) HeapFree(heap, 0, fd);
        if (pattern != NULL) HeapFree(heap, 0, pattern);
        if (child != NULL) HeapFree(heap, 0, child);
        return;
    }

    if (psetup_join_path(pattern, dir, L"*")) {
        find = FindFirstFileW(pattern, fd);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (lstrcmpW(fd->cFileName, L".") == 0 ||
                        lstrcmpW(fd->cFileName, L"..") == 0) {
                    continue;
                }
                if (!psetup_join_path(child, dir, fd->cFileName)) {
                    continue;
                }
                if ((fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    psetup_remove_tree(child, depth + 1);
                } else {
                    SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(child);
                }
            } while (FindNextFileW(find, fd));
            FindClose(find);
        }
    }

    HeapFree(heap, 0, fd);
    HeapFree(heap, 0, pattern);
    HeapFree(heap, 0, child);
    SetFileAttributesW(dir, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(dir);
}

static int psetup_ascii_contains_ci(const char *haystack, DWORD hlen,
        const char *needle)
{
    DWORD nlen;
    DWORD i;
    DWORD j;

    nlen = 0;
    while (needle[nlen] != '\0') {
        nlen++;
    }
    if (nlen == 0 || hlen < nlen) {
        return 0;
    }
    for (i = 0; i + nlen <= hlen; i++) {
        for (j = 0; j < nlen; j++) {
            char a;
            char b;
            a = haystack[i + j];
            b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
            if (a != b) {
                break;
            }
        }
        if (j == nlen) {
            return 1;
        }
    }
    return 0;
}

static int psetup_is_owned_pxi_shortcut(const WCHAR *lnk_path)
{
    HANDLE file;
    char buf[512];
    DWORD got;

    file = CreateFileW(lnk_path, GENERIC_READ, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    got = 0;
    if (!ReadFile(file, buf, sizeof(buf) - 1, &got, NULL) || got == 0) {
        CloseHandle(file);
        return 0;
    }
    CloseHandle(file);
    buf[got] = '\0';
    if (psetup_ascii_contains_ci(buf, got, "positron.exe\" --app ") ||
            psetup_ascii_contains_ci(buf, got, "positron.exe --app ")) {
        return 1;
    }
    return 0;
}

static int psetup_scan_pxi_shortcuts(int delete_them)
{
    WCHAR prog_dir[MAX_PATH];
    WCHAR pattern[MAX_PATH];
    WCHAR path[MAX_PATH];
    HANDLE heap;
    WIN32_FIND_DATAW *fd;
    HANDLE find;
    int found;

    psetup_get_programs_dir(prog_dir);
    if (!psetup_join_path(pattern, prog_dir, L"*.lnk")) {
        return 0;
    }
    heap = GetProcessHeap();
    fd = (WIN32_FIND_DATAW *)HeapAlloc(heap, 0, sizeof(WIN32_FIND_DATAW));
    if (fd == NULL) {
        return 0;
    }
    found = 0;
    find = FindFirstFileW(pattern, fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if ((fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                continue;
            }
            if (!psetup_join_path(path, prog_dir, fd->cFileName)) {
                continue;
            }
            if (psetup_is_owned_pxi_shortcut(path)) {
                found++;
                if (delete_them) {
                    DeleteFileW(path);
                }
            }
        } while (FindNextFileW(find, fd));
        FindClose(find);
    }
    HeapFree(heap, 0, fd);
    return found;
}

static int psetup_has_user_data(const WCHAR *dir)
{
    WCHAR path[MAX_PATH];

    if (dir != NULL && dir[0] != L'\0') {
        if (psetup_join_path(path, dir, L"positron.db") &&
                psetup_path_exists(path)) {
            return 1;
        }
        if (psetup_join_path(path, dir, L"apps") &&
                psetup_path_exists(path)) {
            return 1;
        }
        if (psetup_join_path(path, dir, L"icons") &&
                psetup_path_exists(path)) {
            return 1;
        }
    }
    if (psetup_scan_pxi_shortcuts(0) > 0) {
        return 1;
    }
    return 0;
}

static void psetup_wipe_user_data(const WCHAR *dir)
{
    WCHAR path[MAX_PATH];

    if (dir != NULL && dir[0] != L'\0') {
        psetup_delete_file_if_present(dir, L"positron.db");
        psetup_delete_file_if_present(dir, L"positron.db-journal");
        psetup_delete_file_if_present(dir, L"positron.db-wal");
        psetup_delete_file_if_present(dir, L"positron.db-shm");
        psetup_delete_file_if_present(dir, L"positron_bootstrap.pbc");
        psetup_delete_file_if_present(dir, L"positron-debug.log");
        if (psetup_join_path(path, dir, L"apps")) {
            psetup_remove_tree(path, 0);
        }
        if (psetup_join_path(path, dir, L"icons")) {
            psetup_remove_tree(path, 0);
        }
        RemoveDirectoryW(dir);
    }
    psetup_scan_pxi_shortcuts(1);
}

/* ---- Standard wceload.exe Setup DLL exports ---- */

BOOL WINAPI DllMain(HANDLE hinst, DWORD reason, LPVOID reserved)
{
    (void)hinst;
    (void)reason;
    (void)reserved;
    return TRUE;
}

codeINSTALL_INIT Install_Init(
    HWND hwndParent,
    BOOL fFirstCall,
    BOOL fPreviouslyInstalled,
    LPCTSTR pszInstallDir)
{
    BOOL is_upgrade;

    (void)fFirstCall;
    is_upgrade = (fPreviouslyInstalled ||
            psetup_has_existing_install_reg()) ? TRUE : FALSE;

    if (is_upgrade) {
        psetup_set_upgrade_marker();
    }

    if (!psetup_close_running_instances(hwndParent)) {
        psetup_clear_upgrade_marker();
        return codeINSTALL_INIT_CANCEL;
    }

    if (!psetup_check_free_space(hwndParent, is_upgrade, pszInstallDir)) {
        psetup_clear_upgrade_marker();
        return codeINSTALL_INIT_CANCEL;
    }

    return codeINSTALL_INIT_CONTINUE;
}

codeINSTALL_EXIT Install_Exit(
    HWND hwndParent,
    LPCTSTR pszInstallDir,
    WORD cFailedDirs,
    WORD cFailedFiles,
    WORD cFailedRegKeys,
    WORD cFailedRegVals,
    WORD cFailedShortcuts)
{
    HKEY key;

    (void)cFailedDirs;
    (void)cFailedRegKeys;
    (void)cFailedRegVals;
    (void)cFailedShortcuts;

    psetup_clear_upgrade_marker();

    if (cFailedFiles > 0) {
        if (psetup_is_interactive(hwndParent)) {
            int zh;
            zh = psetup_is_zh_cn();
            MessageBoxW(hwndParent,
                    zh ?
                    L"\x90e8\x5206 Positron \x6587\x4ef6\x5b89\x88c5\x5931\x8d25\uff0c\x6b63\x5728\x56de\x6eda\x5b89\x88c5\x3002" :
                    L"Some Positron files failed to install. Rolling back installation.",
                    L"Positron",
                    MB_OK | MB_ICONERROR);
        }
        return codeINSTALL_EXIT_UNINSTALL;
    }

    if (pszInstallDir != NULL && pszInstallDir[0] != L'\0') {
        key = NULL;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PSETUP_REG_POSITRON, 0, 0,
                &key) == ERROR_SUCCESS) {
            RegSetValueExW(key, L"InstallDir", 0, REG_SZ,
                    (const BYTE *)pszInstallDir,
                    (DWORD)((lstrlenW(pszInstallDir) + 1) * sizeof(WCHAR)));
            RegCloseKey(key);
        }
    }

    psetup_manage_fonts(1);
    return codeINSTALL_EXIT_DONE;
}

codeUNINSTALL_INIT Uninstall_Init(
    HWND hwndParent,
    LPCTSTR pszInstallDir)
{
    psetup_copy_str(g_uninstall_dir, MAX_PATH, pszInstallDir);
    g_is_upgrade = psetup_check_upgrade_marker();

    if (!psetup_close_running_instances(hwndParent)) {
        return codeUNINSTALL_INIT_CANCEL;
    }

    psetup_manage_fonts(0);
    return codeUNINSTALL_INIT_CONTINUE;
}

codeUNINSTALL_EXIT Uninstall_Exit(
    HWND hwndParent)
{
    if (g_is_upgrade) {
        return codeUNINSTALL_EXIT_DONE;
    }

    psetup_clear_upgrade_marker();
    if (g_uninstall_dir[0] != L'\0') {
        psetup_delete_file_if_present(g_uninstall_dir,
                L"positron_bootstrap.pbc");
    }

    if (psetup_is_interactive(hwndParent) &&
            psetup_has_user_data(g_uninstall_dir)) {
        int zh;
        int choice;
        zh = psetup_is_zh_cn();
        choice = MessageBoxW(hwndParent,
                zh ?
                L"\x662f\x5426\x540c\x65f6\x5220\x9664 Positron \x7684\x7528\x6237\x6570\x636e\uff08\x4e66\x7b7e\x3001\x5386\x53f2\x3001\x8bbe\x7f6e\uff09\x548c\x5df2\x5b89\x88c5\x7684\x5e94\x7528\xff1f" :
                L"Also remove Positron user data (bookmarks, history, settings) and installed apps?",
                L"Positron",
                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (choice == IDYES) {
            psetup_wipe_user_data(g_uninstall_dir);
        }
    }

    return codeUNINSTALL_EXIT_DONE;
}
