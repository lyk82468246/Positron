/*
 * app_media_loader.c - Lazy dynamic LoadLibraryW("positron_media.dll") loader.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#include <windows.h>
#include <string.h>
#include <wchar.h>
#include "app_media_loader.h"

typedef struct AppMediaLoaderState {
    HMODULE module;
    AppMediaApi api;
    int refcount;
    int loaded;
} AppMediaLoaderState;

static AppMediaLoaderState g_media_loader;

static FARPROC app_media_proc(HMODULE mod, const char *name)
{
    WCHAR wname[64];
    int i;
    for (i = 0; i < 63 && name[i] != '\0'; i++) {
        wname[i] = (WCHAR)(unsigned char)name[i];
    }
    wname[i] = L'\0';
    return GetProcAddress(mod, wname);
}

static HMODULE app_media_load_module(void)
{
    WCHAR exe_path[MAX_PATH];
    WCHAR dll_path[MAX_PATH];
    WCHAR *slash;
    HMODULE mod;

    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH) > 0) {
        slash = wcsrchr(exe_path, L'\\');
        if (slash != NULL && (size_t)(slash - exe_path) + 22 < MAX_PATH) {
            size_t dir_len;
            dir_len = (size_t)(slash - exe_path) + 1;
            memcpy(dll_path, exe_path, dir_len * sizeof(WCHAR));
            wcscpy(dll_path + dir_len, L"positron_media.dll");
            mod = LoadLibraryW(dll_path);
            if (mod != NULL) {
                return mod;
            }
        }
    }
    return LoadLibraryW(L"positron_media.dll");
}

static int app_media_bind_exports(HMODULE mod, AppMediaApi *api)
{
    memset(api, 0, sizeof(*api));
    api->pm_abi_version = (unsigned long (*)(void))app_media_proc(mod, "pm_abi_version");
    api->pm_probe = (int (*)(const pm_source_callbacks *, pm_probe_info *))app_media_proc(mod, "pm_probe");
    api->pm_probe_ex = (int (*)(const pm_source_callbacks *, unsigned long, pm_probe_info *))app_media_proc(mod, "pm_probe_ex");
    api->pm_open = (int (*)(const pm_source_callbacks *, const pm_open_options *, const pm_output_callbacks *, pm_session *))app_media_proc(mod, "pm_open");
    api->pm_close = (int (*)(pm_session))app_media_proc(mod, "pm_close");
    api->pm_pump = (int (*)(pm_session, pm_position, int))app_media_proc(mod, "pm_pump");
    api->pm_pause = (int (*)(pm_session))app_media_proc(mod, "pm_pause");
    api->pm_resume = (int (*)(pm_session))app_media_proc(mod, "pm_resume");
    api->pm_stop = (int (*)(pm_session))app_media_proc(mod, "pm_stop");
    api->pm_seek = (int (*)(pm_session, pm_position))app_media_proc(mod, "pm_seek");
    api->pm_get_stream_info = (int (*)(pm_session, pm_stream_info *))app_media_proc(mod, "pm_get_stream_info");
    api->pm_get_capabilities = (int (*)(pm_session, pm_capabilities *))app_media_proc(mod, "pm_get_capabilities");
    api->pm_get_backend = (int (*)(pm_session))app_media_proc(mod, "pm_get_backend");
    api->pm_last_error = (const char *(*)(pm_session))app_media_proc(mod, "pm_last_error");
    api->pm_set_volume = (int (*)(pm_session, int))app_media_proc(mod, "pm_set_volume");
    api->pm_get_volume = (int (*)(pm_session, int *))app_media_proc(mod, "pm_get_volume");
    api->pm_set_muted = (int (*)(pm_session, int))app_media_proc(mod, "pm_set_muted");
    api->pm_get_muted = (int (*)(pm_session, int *))app_media_proc(mod, "pm_get_muted");
    api->pm_get_playback_clock_us = (int (*)(pm_session, pm_position *))app_media_proc(mod, "pm_get_playback_clock_us");
    api->pm_convert_video_rgb565 = (int (*)(const pm_video_frame *, unsigned short *, int))app_media_proc(mod, "pm_convert_video_rgb565");
    api->pm_get_sync_stats = (int (*)(pm_session, pm_sync_stats *))app_media_proc(mod, "pm_get_sync_stats");

    if (api->pm_abi_version == NULL || api->pm_probe == NULL ||
            api->pm_probe_ex == NULL || api->pm_open == NULL ||
            api->pm_close == NULL || api->pm_pump == NULL ||
            api->pm_pause == NULL || api->pm_resume == NULL ||
            api->pm_stop == NULL || api->pm_seek == NULL ||
            api->pm_get_stream_info == NULL || api->pm_get_capabilities == NULL ||
            api->pm_get_backend == NULL || api->pm_last_error == NULL ||
            api->pm_set_volume == NULL || api->pm_get_volume == NULL ||
            api->pm_set_muted == NULL || api->pm_get_muted == NULL ||
            api->pm_get_playback_clock_us == NULL ||
            api->pm_convert_video_rgb565 == NULL ||
            api->pm_get_sync_stats == NULL) {
        return 0;
    }
    if (api->pm_abi_version() < APP_MEDIA_MIN_ABI_VERSION) {
        return 0;
    }
    return 1;
}

const AppMediaApi *AppMediaLoader_Acquire(void)
{
    HMODULE mod;

    if (g_media_loader.loaded) {
        g_media_loader.refcount++;
        return &g_media_loader.api;
    }
    mod = app_media_load_module();
    if (mod == NULL) {
        return NULL;
    }
    if (!app_media_bind_exports(mod, &g_media_loader.api)) {
        FreeLibrary(mod);
        memset(&g_media_loader.api, 0, sizeof(g_media_loader.api));
        return NULL;
    }
    g_media_loader.module = mod;
    g_media_loader.loaded = 1;
    g_media_loader.refcount = 1;
    return &g_media_loader.api;
}

void AppMediaLoader_Release(void)
{
    if (g_media_loader.refcount > 0) {
        g_media_loader.refcount--;
    }
}

void AppMediaLoader_UnloadIfIdle(void)
{
    if (g_media_loader.loaded && g_media_loader.refcount == 0) {
        if (g_media_loader.module != NULL) {
            FreeLibrary(g_media_loader.module);
        }
        memset(&g_media_loader, 0, sizeof(g_media_loader));
    }
}

void AppMediaLoader_Shutdown(void)
{
    g_media_loader.refcount = 0;
    AppMediaLoader_UnloadIfIdle();
}

int AppMediaLoader_IsLoaded(void)
{
    return g_media_loader.loaded ? 1 : 0;
}

static int app_media_ci_eq_n(const char *a, const char *b, size_t n)
{
    size_t i;
    int ca;
    int cb;
    for (i = 0; i < n; i++) {
        ca = (unsigned char)a[i];
        cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') { ca += 32; }
        if (cb >= 'A' && cb <= 'Z') { cb += 32; }
        if (ca != cb) { return 0; }
    }
    return 1;
}

int AppMediaLoader_IsMediaUrl(const char *url)
{
    static const char *EXTS[] = {
        ".mp4", ".m4v", ".m4a", ".mov", ".avi", ".flv",
        ".mpg", ".mpeg", ".ts", ".mp3", ".mp2", ".aac",
        ".wav", ".amr"
    };
    const char *end;
    const char *dot;
    const char *slash;
    size_t ext_len;
    size_t i;

    if (url == NULL || url[0] == '\0') {
        return 0;
    }
    end = url;
    while (*end != '\0' && *end != '?' && *end != '#') {
        end++;
    }
    slash = end;
    while (slash > url && slash[-1] != '/' && slash[-1] != '\\') {
        slash--;
    }
    dot = end;
    while (dot > slash && *dot != '.') {
        dot--;
    }
    if (dot <= slash || *dot != '.') {
        return 0;
    }
    ext_len = (size_t)(end - dot);
    for (i = 0; i < sizeof(EXTS) / sizeof(EXTS[0]); i++) {
        if (strlen(EXTS[i]) == ext_len && app_media_ci_eq_n(dot, EXTS[i], ext_len)) {
            return 1;
        }
    }
    return 0;
}

int AppMediaLoader_IsMediaMime(const char *content_type)
{
    if (content_type == NULL) {
        return 0;
    }
    while (*content_type == ' ' || *content_type == '\t') {
        content_type++;
    }
    return app_media_ci_eq_n(content_type, "audio/", 6) ||
           app_media_ci_eq_n(content_type, "video/", 6);
}
