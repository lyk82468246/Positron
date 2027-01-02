/*
 * compat/positron_accel_loader.c - SEH-verified multi-ISA plugin loader.
 *
 * Strictly C89 compatible for VS2008 ARMV4I (CE 5.0 / WM 5.0 / WM 6.x)
 * and Win32 desktop.
 *
 * Design guarantees:
 *   1. Never trusts IsProcessorFeaturePresent() alone: always runs plugin's
 *      self_test() inside __try / __except(EXCEPTION_EXECUTE_HANDLER).
 *   2. On any load, ABI, SEH, or self_test failure, immediately calls
 *      FreeLibrary() so zero Slot-0 memory is retained.
 *   3. Checks GetModuleHandleW() for an already-resident positron_accel_*.dll
 *      first so multiple Positron DLLs in one process share a single 64 KiB
 *      Slot-0 mapping and never re-run disk/SEH probes.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "positron_accel_loader.h"

/* WinCE processor feature IDs (define if missing from older/desktop headers). */
#ifndef PF_ARM_V5
#define PF_ARM_V5 19
#endif
#ifndef PF_ARM_V6
#define PF_ARM_V6 20
#endif
#ifndef PF_ARM_V7
#define PF_ARM_V7 21
#endif
#ifndef PF_ARM_VFP_SINGLE_PRECISION
#define PF_ARM_VFP_SINGLE_PRECISION 24
#endif
#ifndef PF_ARM_VFP_DOUBLE_PRECISION
#define PF_ARM_VFP_DOUBLE_PRECISION 25
#endif
#ifndef PF_XMMI64_INSTRUCTIONS_AVAILABLE
#define PF_XMMI64_INSTRUCTIONS_AVAILABLE 10
#endif
#ifndef EXCEPTION_ILLEGAL_INSTRUCTION
#define EXCEPTION_ILLEGAL_INSTRUCTION 0xC000001DL
#endif
#ifndef EXCEPTION_DATATYPE_MISALIGNMENT
#define EXCEPTION_DATATYPE_MISALIGNMENT 0x80000002L
#endif

static LONG g_accel_init_state = 0; /* 0 = uninit, 1 = busy, 2 = ready */
static HMODULE g_accel_module = NULL;
static int g_accel_owns_module = 0;
static HANDLE g_accel_disable_event = NULL;
static PositronAccelVTable g_accel_vtable;
static PositronAccelStatus g_accel_status;

static void accel_format_disable_event_name(WCHAR *buf, size_t cap)
{
    unsigned long pid = (unsigned long) GetCurrentProcessId();
    _snwprintf(buf, cap - 1U, L"PositronAccelOff_%08lX", pid);
    buf[cap - 1U] = L'\0';
}

static int accel_is_process_disabled(void)
{
    WCHAR name[48];
    HANDLE h;
    DWORD err;

    if (g_accel_disable_event != NULL) {
        return 1;
    }
    accel_format_disable_event_name(name, sizeof(name) / sizeof(name[0]));
    h = CreateEventW(NULL, TRUE, FALSE, name);
    err = GetLastError();
    if (h != NULL) {
        CloseHandle(h);
    }
    return (h != NULL && err == ERROR_ALREADY_EXISTS) ? 1 : 0;
}

static void accel_set_process_disabled(int disabled)
{
    WCHAR name[48];

    if (disabled) {
        if (g_accel_disable_event == NULL) {
            accel_format_disable_event_name(name,
                    sizeof(name) / sizeof(name[0]));
            g_accel_disable_event = CreateEventW(NULL, TRUE, FALSE, name);
        }
    } else if (g_accel_disable_event != NULL) {
        CloseHandle(g_accel_disable_event);
        g_accel_disable_event = NULL;
    }
}

static void accel_copy_str(char *dst, size_t cap, const char *src)
{
    size_t len;

    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= cap) {
        len = cap - 1U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void accel_set_loaded_dll_w(const WCHAR *path)
{
    const WCHAR *base;
    const WCHAR *slash;
    size_t i;

    if (path == NULL || path[0] == L'\0') {
        accel_copy_str(g_accel_status.loaded_dll,
                sizeof(g_accel_status.loaded_dll), "(built-in)");
        return;
    }
    slash = wcsrchr(path, L'\\');
    base = (slash != NULL) ? (slash + 1) : path;
    for (i = 0; i < sizeof(g_accel_status.loaded_dll) - 1U && base[i] != L'\0';
            ++i) {
        g_accel_status.loaded_dll[i] =
                (base[i] < 128) ? (char) base[i] : '?';
    }
    g_accel_status.loaded_dll[i] = '\0';
}

static void accel_probe_os_features(void)
{
    unsigned int mask = 0U;

#ifdef _WIN32_WCE
    if (IsProcessorFeaturePresent(PF_ARM_V5)) {
        mask |= POSITRON_CPU_FEAT_ARMV5TE;
    }
    if (IsProcessorFeaturePresent(PF_ARM_V6)) {
        mask |= POSITRON_CPU_FEAT_ARMV6;
    }
    if (IsProcessorFeaturePresent(PF_ARM_V7)) {
        mask |= POSITRON_CPU_FEAT_ARMV7;
    }
    if (IsProcessorFeaturePresent(PF_ARM_VFP_SINGLE_PRECISION) ||
            IsProcessorFeaturePresent(PF_ARM_VFP_DOUBLE_PRECISION)) {
        mask |= POSITRON_CPU_FEAT_VFPV2;
    }
#else
    if (IsProcessorFeaturePresent(PF_XMMI64_INSTRUCTIONS_AVAILABLE)) {
        mask |= POSITRON_CPU_FEAT_X86_SSE2;
    }
#endif
    g_accel_status.os_reported_mask = mask;
}

static void accel_reset_to_baseline(const char *reason)
{
    if (g_accel_module != NULL && g_accel_owns_module) {
        FreeLibrary(g_accel_module);
    }
    g_accel_module = NULL;
    g_accel_owns_module = 0;
    memset(&g_accel_vtable, 0, sizeof(g_accel_vtable));
    g_accel_vtable.abi_version = POSITRON_ACCEL_ABI_VERSION;
    g_accel_vtable.struct_size = (unsigned int) sizeof(PositronAccelVTable);
    g_accel_status.plugin_loaded = 0;
    g_accel_status.active_features = 0U;
    accel_copy_str(g_accel_status.backend_name,
            sizeof(g_accel_status.backend_name),
#ifdef _WIN32_WCE
            "built-in-armv4i"
#else
            "built-in-x86"
#endif
            );
    accel_copy_str(g_accel_status.loaded_dll,
            sizeof(g_accel_status.loaded_dll), "(built-in)");
    if (reason != NULL) {
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), reason);
    }
}

typedef struct AccelSehInfo {
    DWORD code;
    unsigned long pc;
    unsigned long va;
    int stage; /* 1=query, 2=self_test */
} AccelSehInfo;

static int accel_seh_filter(EXCEPTION_POINTERS *ep, AccelSehInfo *info)
{
    if (ep != NULL && ep->ExceptionRecord != NULL && info != NULL) {
        info->code = ep->ExceptionRecord->ExceptionCode;
        info->pc = (unsigned long) (size_t) ep->ExceptionRecord->ExceptionAddress;
        info->va = (ep->ExceptionRecord->NumberParameters >= 2U) ?
                (unsigned long) ep->ExceptionRecord->ExceptionInformation[1] : 0UL;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static int accel_seh_query(positron_accel_query_fn fn,
        PositronAccelPluginInfo *info, AccelSehInfo *seh)
{
    int rc = 0;

    if (seh != NULL) {
        memset(seh, 0, sizeof(*seh));
        seh->stage = 1;
    }
    if (fn == NULL || info == NULL) {
        return 0;
    }
#ifdef _MSC_VER
    __try {
        rc = fn(info);
    } __except (accel_seh_filter(GetExceptionInformation(), seh)) {
        rc = -1;
    }
#else
    rc = fn(info);
#endif
    return rc;
}

static int accel_seh_self_test(positron_accel_self_test_fn fn, AccelSehInfo *seh)
{
    int rc = 0;

    if (seh != NULL) {
        memset(seh, 0, sizeof(*seh));
        seh->stage = 2;
    }
    if (fn == NULL) {
        return 0;
    }
#ifdef _MSC_VER
    __try {
        rc = fn();
    } __except (accel_seh_filter(GetExceptionInformation(), seh)) {
        rc = -1;
    }
#else
    rc = fn();
#endif
    return rc;
}

static void accel_append_probe(const WCHAR *dll_name, const char *reason)
{
    const char *tag = "dll";
    size_t cur;
    int n;

    if (dll_name != NULL) {
        if (wcsstr(dll_name, L"armv7") != NULL) tag = "v7";
        else if (wcsstr(dll_name, L"armv6_vfp") != NULL) tag = "v6vfp";
        else if (wcsstr(dll_name, L"armv6") != NULL) tag = "v6";
        else if (wcsstr(dll_name, L"armv5te") != NULL) tag = "v5";
        else if (wcsstr(dll_name, L"vfpv2") != NULL) tag = "vfp2";
        else if (wcsstr(dll_name, L"x86") != NULL) tag = "x86";
    }
    cur = strlen(g_accel_status.probe_log);
    if (cur + 8U >= sizeof(g_accel_status.probe_log)) {
        return;
    }
    n = _snprintf(g_accel_status.probe_log + cur,
            sizeof(g_accel_status.probe_log) - 1U - cur,
            "%s%s=%s", cur > 0U ? " " : "", tag,
            (reason != NULL && reason[0] != '\0') ? reason : "ERR");
    if (n < 0) {
        g_accel_status.probe_log[sizeof(g_accel_status.probe_log) - 1U] = '\0';
    }
}

static void accel_set_seh_reason(HMODULE mod, const AccelSehInfo *seh,
        const char *fallback)
{
    char buf[64];
    DWORD exc_code = (seh != NULL) ? seh->code : 0UL;
    unsigned long base = (unsigned long) (size_t) mod;
    unsigned long rva = (seh != NULL && seh->pc >= base) ? (seh->pc - base) :
            ((seh != NULL) ? seh->pc : 0UL);
    const char *st = (seh != NULL && seh->stage == 1) ? "Q" : "T";

    if (exc_code == (DWORD) EXCEPTION_ILLEGAL_INSTRUCTION) {
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason),
                "SEH_ILLEGAL_INSTRUCTION");
    } else if (exc_code == (DWORD) EXCEPTION_DATATYPE_MISALIGNMENT) {
        _snprintf(buf, sizeof(buf) - 1U, "SEH_MISALIGN_%s@%lX/%lX",
                st, rva, seh ? seh->va : 0UL);
        buf[sizeof(buf) - 1U] = '\0';
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), buf);
    } else if (exc_code != 0UL) {
        _snprintf(buf, sizeof(buf) - 1U, "SEH_%08lX_%s@%lX/%lX",
                (unsigned long) exc_code, st, rva, seh ? seh->va : 0UL);
        buf[sizeof(buf) - 1U] = '\0';
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), buf);
    } else {
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), fallback);
    }
}

static int accel_activate_module(HMODULE mod, int owns_mod,
        const WCHAR *dll_name)
{
    positron_accel_query_fn query_fn;
    PositronAccelPluginInfo info;
    AccelSehInfo seh;
    int rc;

    if (mod == NULL) {
        return 0;
    }
#ifdef _WIN32_WCE
    query_fn = (positron_accel_query_fn) GetProcAddressW(mod,
            L"positron_accel_query");
#elif defined(GetProcAddress)
    query_fn = (positron_accel_query_fn) GetProcAddress(mod,
            L"positron_accel_query");
#else
    query_fn = (positron_accel_query_fn) GetProcAddress(mod,
            POSITRON_ACCEL_QUERY_EXPORT);
#endif
    if (query_fn == NULL) {
        if (owns_mod) {
            FreeLibrary(mod);
        }
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), "EXPORT_MISSING");
        return 0;
    }

    memset(&info, 0, sizeof(info));
    rc = accel_seh_query(query_fn, &info, &seh);
    if (rc <= 0) {
        if (owns_mod) {
            FreeLibrary(mod);
        }
        if (rc < 0) {
            accel_set_seh_reason(mod, &seh, "SEH_QUERY_EXCEPTION");
        } else {
            accel_copy_str(g_accel_status.last_reason,
                    sizeof(g_accel_status.last_reason), "QUERY_FAILED");
        }
        return 0;
    }

    if (info.abi_version != POSITRON_ACCEL_ABI_VERSION ||
            info.struct_size != (unsigned int) sizeof(PositronAccelPluginInfo) ||
            info.backend_name == NULL || info.backend_name[0] == '\0' ||
            info.self_test == NULL ||
            info.vtable.abi_version != POSITRON_ACCEL_ABI_VERSION ||
            info.vtable.struct_size != (unsigned int) sizeof(PositronAccelVTable)) {
        if (owns_mod) {
            FreeLibrary(mod);
        }
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), "ABI_MISMATCH");
        return 0;
    }

    /* SEH-guarded execution + numerical verification probe. */
    rc = accel_seh_self_test(info.self_test, &seh);
    if (rc != 1) {
        char stbuf[48];

        if (owns_mod) {
            FreeLibrary(mod);
        }
        if (rc < 0) {
            accel_set_seh_reason(mod, &seh, "SEH_SELF_TEST_EXCEPTION");
        } else if (rc == 0) {
            accel_copy_str(g_accel_status.last_reason,
                    sizeof(g_accel_status.last_reason), "ISA_PROBE_FAIL");
        } else {
            _snprintf(stbuf, sizeof(stbuf) - 1U, "SELF_TEST_FAIL_%d", rc);
            stbuf[sizeof(stbuf) - 1U] = '\0';
            accel_copy_str(g_accel_status.last_reason,
                    sizeof(g_accel_status.last_reason), stbuf);
        }
        return 0;
    }

    if (g_accel_module != NULL && g_accel_owns_module &&
            g_accel_module != mod) {
        FreeLibrary(g_accel_module);
    }
    g_accel_module = mod;
    g_accel_owns_module = owns_mod;
    g_accel_vtable = info.vtable;
    g_accel_status.seh_verified_mask |= info.required_features;
    g_accel_status.active_features = info.required_features;
    g_accel_status.plugin_loaded = 1;
    accel_copy_str(g_accel_status.backend_name,
            sizeof(g_accel_status.backend_name), info.backend_name);
    accel_set_loaded_dll_w(dll_name);
    accel_copy_str(g_accel_status.last_reason,
            sizeof(g_accel_status.last_reason), "OK");
    return 1;
}

static int accel_build_sibling_path(const WCHAR *filename, WCHAR *out_path,
        size_t max_chars)
{
    WCHAR *slash;
    DWORD len;

    if (filename == NULL || out_path == NULL || max_chars < 40U) {
        return 0;
    }
    len = GetModuleFileNameW(NULL, out_path, (DWORD) (max_chars - 36U));
    if (len == 0UL || len >= (DWORD) (max_chars - 36U)) {
        return 0;
    }
    out_path[len] = L'\0';
    slash = wcsrchr(out_path, L'\\');
    if (slash == NULL) {
        return 0;
    }
    slash[1] = L'\0';
    if (wcslen(out_path) + wcslen(filename) >= max_chars) {
        return 0;
    }
    wcscat(out_path, filename);
    return 1;
}

static HMODULE accel_pin_resident_module(HMODULE resident, const WCHAR *dll_name)
{
    WCHAR mod_path[MAX_PATH];
    HMODULE pinned;
    DWORD len;

    if (resident == NULL) {
        return NULL;
    }
    len = GetModuleFileNameW(resident, mod_path, MAX_PATH);
    if (len > 0UL && len < MAX_PATH) {
        mod_path[len] = L'\0';
        pinned = LoadLibraryW(mod_path);
        if (pinned != NULL) {
            return pinned;
        }
    }
    if (dll_name != NULL && dll_name[0] != L'\0') {
        pinned = LoadLibraryW(dll_name);
        if (pinned != NULL) {
            return pinned;
        }
    }
    return NULL;
}

static int accel_try_load_named(const WCHAR *dll_name)
{
    WCHAR path[MAX_PATH];
    HMODULE mod;
    DWORD err;
    char reason[48];

    if (dll_name == NULL || dll_name[0] == L'\0') {
        return 0;
    }

    /* Fast path: if another Positron DLL in this process already loaded and
     * verified this exact plugin, pin our own LoadLibrary refcount on it so
     * another module's FreeLibrary can never unmap code under our vtable,
     * while still reusing the single Slot-0 mapping with zero disk I/O. */
    mod = GetModuleHandleW(dll_name);
    if (mod != NULL) {
        HMODULE pinned = accel_pin_resident_module(mod, dll_name);
        int ok = (pinned != NULL) ? accel_activate_module(pinned, 1, dll_name)
                                  : accel_activate_module(mod, 0, dll_name);
        accel_append_probe(dll_name, g_accel_status.last_reason);
        return ok;
    }

    /* First try sibling of process EXE, then standard search path (\Windows). */
    if (accel_build_sibling_path(dll_name, path, MAX_PATH)) {
        if (GetFileAttributesW(path) != 0xFFFFFFFFUL) {
            mod = LoadLibraryW(path);
            if (mod != NULL) {
                int ok = accel_activate_module(mod, 1, dll_name);
                accel_append_probe(dll_name, g_accel_status.last_reason);
                return ok;
            }
            err = GetLastError();
            _snprintf(reason, sizeof(reason) - 1U, "LOADLIB_ERR_%lu",
                    (unsigned long) err);
            reason[sizeof(reason) - 1U] = '\0';
            accel_copy_str(g_accel_status.last_reason,
                    sizeof(g_accel_status.last_reason), reason);
            accel_append_probe(dll_name, g_accel_status.last_reason);
            return 0;
        }
    }

    mod = LoadLibraryW(dll_name);
    if (mod == NULL) {
        err = GetLastError();
        if (err == ERROR_MOD_NOT_FOUND || err == ERROR_FILE_NOT_FOUND ||
                err == ERROR_PATH_NOT_FOUND) {
            accel_copy_str(g_accel_status.last_reason,
                    sizeof(g_accel_status.last_reason), "DLL_NOT_FOUND");
        } else {
            _snprintf(reason, sizeof(reason) - 1U, "LOADLIB_ERR_%lu",
                    (unsigned long) err);
            reason[sizeof(reason) - 1U] = '\0';
            accel_copy_str(g_accel_status.last_reason,
                    sizeof(g_accel_status.last_reason), reason);
        }
        accel_append_probe(dll_name, g_accel_status.last_reason);
        return 0;
    }
    {
        int ok = accel_activate_module(mod, 1, dll_name);
        accel_append_probe(dll_name, g_accel_status.last_reason);
        return ok;
    }
}

static int accel_try_reuse_any_resident(void)
{
    static const WCHAR * const candidates[] = {
#ifdef _WIN32_WCE
        L"positron_accel_armv7.dll",
        L"positron_accel_armv6_vfp.dll",
        L"positron_accel_armv6.dll",
        L"positron_accel_armv5te.dll"
#else
        L"positron_accel_x86.dll"
#endif
    };
    size_t i;

    for (i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        HMODULE mod = GetModuleHandleW(candidates[i]);
        if (mod != NULL) {
            HMODULE pinned = accel_pin_resident_module(mod, candidates[i]);
            if ((pinned != NULL) ? accel_activate_module(pinned, 1, candidates[i])
                                 : accel_activate_module(mod, 0, candidates[i])) {
                return 1;
            }
        }
    }
    return 0;
}

static void accel_init_internal(void)
{
    memset(&g_accel_status, 0, sizeof(g_accel_status));
    accel_probe_os_features();
    accel_reset_to_baseline("NOT_LOADED");

    if (accel_is_process_disabled()) {
        accel_reset_to_baseline("DISABLED");
        return;
    }
    if (accel_try_reuse_any_resident()) {
        return;
    }
#ifdef _WIN32_WCE
    if (accel_try_load_named(L"positron_accel_armv7.dll")) return;
    if (accel_try_load_named(L"positron_accel_armv6_vfp.dll")) return;
    if (accel_try_load_named(L"positron_accel_armv6.dll")) return;
    if (accel_try_load_named(L"positron_accel_armv5te.dll")) return;
#else
    if (accel_try_load_named(L"positron_accel_x86.dll")) return;
#endif
    /* Stay safely on built-in baseline; preserve last_reason for diagnostics. */
    accel_reset_to_baseline(NULL);
}

void PositronAccel_Init(void)
{
    if (InterlockedCompareExchange(&g_accel_init_state, 0, 0) == 2) {
        return;
    }
    if (InterlockedCompareExchange(&g_accel_init_state, 1, 0) == 0) {
        accel_init_internal();
        InterlockedExchange(&g_accel_init_state, 2);
    } else {
        while (InterlockedCompareExchange(&g_accel_init_state, 0, 0) != 2) {
            Sleep(1);
        }
    }
}

int PositronAccel_ParseMode(const char *name, PositronAccelMode *out_mode)
{
    if (name == NULL || out_mode == NULL) {
        return 0;
    }
    if (_stricmp(name, "auto") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_AUTO;
        return 1;
    }
    if (_stricmp(name, "none") == 0 || _stricmp(name, "off") == 0 ||
            _stricmp(name, "builtin") == 0 || _stricmp(name, "armv4i") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_NONE;
        return 1;
    }
    if (_stricmp(name, "armv7") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_ARMV7;
        return 1;
    }
    if (_stricmp(name, "armv6") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_ARMV6;
        return 1;
    }
    if (_stricmp(name, "armv5te") == 0 || _stricmp(name, "armv5") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_ARMV5TE;
        return 1;
    }
    if (_stricmp(name, "armv6_vfp") == 0 || _stricmp(name, "armv6+vfp") == 0 ||
            _stricmp(name, "armv6vfp") == 0 ||
            _stricmp(name, "vfpv2") == 0 || _stricmp(name, "vfp") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_ARMV6_VFP;
        return 1;
    }
    if (_stricmp(name, "x86") == 0) {
        *out_mode = POSITRON_ACCEL_MODE_X86;
        return 1;
    }
    return 0;
}

int PositronAccel_SelectMode(PositronAccelMode mode)
{
    int ok = 0;

    if (InterlockedCompareExchange(&g_accel_init_state, 0, 0) == 0) {
        memset(&g_accel_status, 0, sizeof(g_accel_status));
        accel_probe_os_features();
        accel_reset_to_baseline("NOT_LOADED");
        InterlockedExchange(&g_accel_init_state, 2);
    }
    if (mode == POSITRON_ACCEL_MODE_NONE) {
        g_accel_status.probe_log[0] = '\0';
        accel_set_process_disabled(1);
        accel_reset_to_baseline("DISABLED");
        return 1;
    }
    accel_set_process_disabled(0);
    g_accel_status.probe_log[0] = '\0';
    if (mode == POSITRON_ACCEL_MODE_AUTO) {
        accel_reset_to_baseline("NOT_LOADED");
#ifdef _WIN32_WCE
        if (accel_try_load_named(L"positron_accel_armv7.dll")) return 1;
        if (accel_try_load_named(L"positron_accel_armv6_vfp.dll")) return 1;
        if (accel_try_load_named(L"positron_accel_armv6.dll")) return 1;
        if (accel_try_load_named(L"positron_accel_armv5te.dll")) return 1;
#else
        if (accel_try_load_named(L"positron_accel_x86.dll")) return 1;
#endif
        accel_reset_to_baseline(NULL);
        return 1;
    }

    accel_reset_to_baseline("NOT_LOADED");
    switch (mode) {
    case POSITRON_ACCEL_MODE_ARMV7:
        ok = accel_try_load_named(L"positron_accel_armv7.dll");
        break;
    case POSITRON_ACCEL_MODE_ARMV6:
        ok = accel_try_load_named(L"positron_accel_armv6.dll");
        break;
    case POSITRON_ACCEL_MODE_ARMV5TE:
        ok = accel_try_load_named(L"positron_accel_armv5te.dll");
        break;
    case POSITRON_ACCEL_MODE_ARMV6_VFP:
        ok = accel_try_load_named(L"positron_accel_armv6_vfp.dll");
        break;
    case POSITRON_ACCEL_MODE_X86:
        ok = accel_try_load_named(L"positron_accel_x86.dll");
        break;
    default:
        ok = 0;
        break;
    }
    if (!ok) {
        accel_reset_to_baseline(NULL);
    }
    return ok;
}

int PositronAccel_TryLoadPath(const unsigned short *wide_path)
{
    const WCHAR *path;
    HMODULE mod;
    DWORD err;
    char reason[48];

    PositronAccel_Init();
    path = (const WCHAR *) wide_path;
    if (path == NULL || path[0] == L'\0') {
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), "INVALID_PATH");
        return 0;
    }
    if (GetFileAttributesW(path) == 0xFFFFFFFFUL) {
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), "DLL_NOT_FOUND");
        return 0;
    }
    mod = LoadLibraryW(path);
    if (mod == NULL) {
        err = GetLastError();
        _snprintf(reason, sizeof(reason) - 1U, "LOADLIB_ERR_%lu",
                (unsigned long) err);
        reason[sizeof(reason) - 1U] = '\0';
        accel_copy_str(g_accel_status.last_reason,
                sizeof(g_accel_status.last_reason), reason);
        return 0;
    }
    return accel_activate_module(mod, 1, path);
}

void PositronAccel_Shutdown(void)
{
    accel_set_process_disabled(0);
    if (InterlockedCompareExchange(&g_accel_init_state, 0, 0) == 0) {
        return;
    }
    accel_reset_to_baseline("SHUTDOWN");
    InterlockedExchange(&g_accel_init_state, 0);
}

const PositronAccelVTable *PositronAccel_GetVTable(void)
{
    if (InterlockedCompareExchange(&g_accel_init_state, 0, 0) != 2) {
        PositronAccel_Init();
    }
    return &g_accel_vtable;
}

int PositronAccel_IsProcessDisabled(void)
{
    return accel_is_process_disabled();
}

void PositronAccel_GetStatus(PositronAccelStatus *out_status)
{
    if (out_status == NULL) {
        return;
    }
    if (InterlockedCompareExchange(&g_accel_init_state, 0, 0) != 2) {
        PositronAccel_Init();
    }
    *out_status = g_accel_status;
}
