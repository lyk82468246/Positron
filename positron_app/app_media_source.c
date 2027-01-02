/*
 * app_media_source.c - Host media source adapters (local file & HTTP Range)
 * and P3A playback power/storage guards for positron.exe.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "app_media_source.h"
#include "../positron_http/positron_http.h"

#define APP_MEDIA_SOURCE_KIND_FILE 1
#define APP_MEDIA_SOURCE_KIND_HTTP 2

#define APP_MEDIA_PROBE_CHUNK_BYTES (64UL * 1024UL)
#define APP_MEDIA_DEFAULT_TIMEOUT_MS 30000UL
#define APP_MEDIA_KEEP_AWAKE_INTERVAL_MS 10000UL

static DWORD g_last_keep_awake_tick = 0;
static int g_keep_awake_primed = 0;

void AppMediaPower_KeepAwake(int active)
{
    DWORD now;
#ifdef _WIN32_WCE
    typedef void (WINAPI *pfn_SystemIdleTimerReset_t)(void);
    static int resolved = 0;
    static pfn_SystemIdleTimerReset_t pReset = NULL;
    HMODULE coredll;
#endif

    if (!active) {
        g_keep_awake_primed = 0;
        return;
    }
    now = GetTickCount();
    if (g_keep_awake_primed &&
            (DWORD)(now - g_last_keep_awake_tick) < APP_MEDIA_KEEP_AWAKE_INTERVAL_MS) {
        return;
    }
    g_last_keep_awake_tick = now;
    g_keep_awake_primed = 1;

#ifdef _WIN32_WCE
    if (!resolved) {
        resolved = 1;
        coredll = GetModuleHandleW(L"coredll.dll");
        if (coredll != NULL) {
            pReset = (pfn_SystemIdleTimerReset_t)GetProcAddress(
                    coredll, L"SystemIdleTimerReset");
        }
    }
    if (pReset != NULL) {
        pReset();
    }
#endif
}

int AppMediaStorage_HasFreeSpace(const WCHAR *path, ULONGLONG min_free_bytes)
{
    WCHAR dir[MAX_PATH];
    ULARGE_INTEGER avail;
    ULARGE_INTEGER total;
    ULARGE_INTEGER free_bytes;
    size_t len;
    WCHAR *sep;

    if (path == NULL || path[0] == L'\0') {
        return 0;
    }
    len = wcslen(path);
    if (len >= MAX_PATH) {
        len = MAX_PATH - 1;
    }
    memcpy(dir, path, len * sizeof(WCHAR));
    dir[len] = L'\0';

    /* If path is not already an existing directory, probe its parent dir. */
    if (GetFileAttributesW(dir) == 0xFFFFFFFF ||
            (GetFileAttributesW(dir) & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        sep = wcsrchr(dir, L'\\');
        if (sep != NULL) {
            if (sep == dir) {
                dir[1] = L'\0';
            } else if (sep > dir && sep[-1] == L':') {
                sep[1] = L'\0';
            } else {
                *sep = L'\0';
            }
        }
    }

    avail.QuadPart = 0;
    total.QuadPart = 0;
    free_bytes.QuadPart = 0;
    if (!GetDiskFreeSpaceExW(dir, &avail, &total, &free_bytes)) {
        return 0;
    }
    return avail.QuadPart >= min_free_bytes ? 1 : 0;
}

struct AppMediaSource {
    int kind;
    int seekable;
    int cancelled;
    pm_position position;
    pm_position total_size; /* -1 if unknown */

    /* Local file mode */
    HANDLE file_handle;

    /* HTTP Range / sequential fallback mode */
    CRITICAL_SECTION lock;
    HANDLE active_http;
    char url[PHTTP_URL_MAX];
    unsigned long timeout_ms;
    int range_supported;
    int last_http_status;
    int last_http_result;

    /* Fixed 256 KiB memory sliding window (allocated via VirtualAlloc) */
    unsigned char *window_buf;
    unsigned long window_cap;
    pm_position window_offset;
    unsigned long window_len;

    /* Optional bounded sequential disk cache (non-Range 200 fallback) */
    HANDLE cache_file;
    WCHAR cache_path[MAX_PATH];
    int owns_cache_file;
    pm_position cache_size;
    int cache_complete;
    int cache_write_failed;
    WCHAR cache_dir[MAX_PATH];
};

static int app_file_seek_abs(HANDLE h, pm_position pos)
{
    LARGE_INTEGER li;
    LONG high;
    DWORD low;

    if (pos < 0) {
        return -1;
    }
    li.QuadPart = pos;
    high = li.HighPart;
    low = SetFilePointer(h, (LONG)li.LowPart, &high, FILE_BEGIN);
    if (low == 0xFFFFFFFF && GetLastError() != NO_ERROR) {
        return -1;
    }
    return 0;
}

static int app_media_file_read(void *context, unsigned char *destination,
                               int capacity, int *out_read)
{
    AppMediaSource *src;
    DWORD got;

    src = (AppMediaSource *)context;
    if (src == NULL || destination == NULL || capacity <= 0 || out_read == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    *out_read = 0;
    if (src->cancelled) {
        return PMEDIA_ERROR_IO;
    }
    if (src->position >= src->total_size) {
        return PMEDIA_EOF;
    }
    got = 0;
    if (!ReadFile(src->file_handle, destination, (DWORD)capacity, &got, NULL)) {
        return PMEDIA_ERROR_IO;
    }
    if (got == 0) {
        return PMEDIA_EOF;
    }
    src->position += (pm_position)got;
    *out_read = (int)got;
    return PMEDIA_OK;
}

static int app_media_file_seek(void *context, pm_position offset,
                               int origin, pm_position *out_position)
{
    AppMediaSource *src;
    pm_position target;

    src = (AppMediaSource *)context;
    if (src == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (origin == PMEDIA_SEEK_SET) {
        target = offset;
    } else if (origin == PMEDIA_SEEK_CUR) {
        target = src->position + offset;
    } else if (origin == PMEDIA_SEEK_END) {
        target = src->total_size + offset;
    } else {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (target < 0 || target > src->total_size) {
        return PMEDIA_ERROR_IO;
    }
    if (app_file_seek_abs(src->file_handle, target) != 0) {
        return PMEDIA_ERROR_IO;
    }
    src->position = target;
    if (out_position != NULL) {
        *out_position = target;
    }
    return PMEDIA_OK;
}

static int app_media_common_tell(void *context, pm_position *out_position)
{
    AppMediaSource *src;

    src = (AppMediaSource *)context;
    if (src == NULL || out_position == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    *out_position = src->position;
    return PMEDIA_OK;
}

static int app_media_common_size(void *context, pm_position *out_size)
{
    AppMediaSource *src;

    src = (AppMediaSource *)context;
    if (src == NULL || out_size == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (src->total_size < 0) {
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    *out_size = src->total_size;
    return PMEDIA_OK;
}

/* ---- HTTP Range fetch helpers ----------------------------------------- */

typedef struct AppRangeFetchState {
    AppMediaSource *src;
    pm_position req_start;
    int is_probe;
    int status_code;
    PHttpRangeInfo range_info;
    int has_range_info;
    unsigned long received;
    int use_disk_cache;
} AppRangeFetchState;

static int app_media_open_cache_file(AppMediaSource *src)
{
    WCHAR candidate[MAX_PATH];
    DWORD tick;
    int attempt;

    if (src->cache_file != INVALID_HANDLE_VALUE) {
        return 1;
    }
    if (src->cache_dir[0] == L'\0') {
        return 0;
    }
    if (!AppMediaStorage_HasFreeSpace(src->cache_dir, APP_MEDIA_MIN_FREE_DISK_BYTES)) {
        return 0;
    }
    tick = GetTickCount();
    for (attempt = 0; attempt < 16; attempt++) {
        _snwprintf(candidate, MAX_PATH - 1, L"%s\\pmedia_%lu_%d.tmp",
                src->cache_dir, (unsigned long)tick, attempt);
        candidate[MAX_PATH - 1] = L'\0';
        src->cache_file = CreateFileW(candidate, GENERIC_READ | GENERIC_WRITE,
                0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, NULL);
        if (src->cache_file != INVALID_HANDLE_VALUE) {
            wcscpy(src->cache_path, candidate);
            src->owns_cache_file = 1;
            src->cache_size = 0;
            src->cache_complete = 0;
            return 1;
        }
    }
    return 0;
}

static int app_range_headers_cb(void *user_data,
                                const PHttpStreamResult *metadata,
                                const char *headers,
                                unsigned long header_bytes)
{
    AppRangeFetchState *st;
    PHttpRangeInfo info;

    st = (AppRangeFetchState *)user_data;
    if (st->src->cancelled) {
        return 1;
    }
    st->status_code = metadata->status_code;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.version = PHTTP_RANGE_VERSION;
    if (PHttp_ParseRangeHeaders(metadata, headers, header_bytes, &info) == PHTTP_STREAM_OK) {
        st->range_info = info;
        st->has_range_info = 1;
    }
    if (metadata->status_code == 206) {
        return 0;
    }
    if (metadata->status_code == 200 && st->is_probe) {
        /* Server ignored Range: prepare sequential fallback (disk cache if
         * directory + >=8 MiB free, else bounded 256 KiB memory window). */
        if (app_media_open_cache_file(st->src)) {
            st->use_disk_cache = 1;
        }
        return 0;
    }
    /* Reject non-206/non-200 bodies (including 416/404/500) before sink. */
    return 1;
}

static int app_range_sink_cb(void *user_data,
                             const unsigned char *block,
                             unsigned long bytes,
                             __int64 received,
                             __int64 total)
{
    AppRangeFetchState *st;
    AppMediaSource *src;
    DWORD written;

    (void)received;
    (void)total;
    st = (AppRangeFetchState *)user_data;
    src = st->src;
    if (src->cancelled) {
        return 1;
    }
    if (st->use_disk_cache) {
        if (src->cache_size + (pm_position)bytes > (pm_position)APP_MEDIA_DISK_CACHE_MAX_BYTES) {
            src->cache_write_failed = 1;
            return 1;
        }
        /* Re-check free disk space every 1 MiB written (P3A safety). */
        if (((src->cache_size >> 20) != ((src->cache_size + (pm_position)bytes) >> 20)) &&
                !AppMediaStorage_HasFreeSpace(src->cache_dir, APP_MEDIA_MIN_FREE_DISK_BYTES)) {
            src->cache_write_failed = 1;
            return 1;
        }
        written = 0;
        if (!WriteFile(src->cache_file, block, bytes, &written, NULL) || written != bytes) {
            src->cache_write_failed = 1;
            return 1;
        }
        src->cache_size += (pm_position)bytes;
        st->received += bytes;
        return 0;
    }
    if (st->received + bytes > src->window_cap) {
        return 1;
    }
    memcpy(src->window_buf + st->received, block, bytes);
    st->received += bytes;
    return 0;
}

static int app_media_http_fetch_window(AppMediaSource *src,
                                       pm_position start,
                                       unsigned long max_bytes,
                                       int is_probe)
{
    PHttpStreamOptions opts;
    PHttpStreamResult res;
    AppRangeFetchState st;
    HANDLE req;
    pm_position req_end;
    int rc;

    if (src->cancelled || max_bytes == 0) {
        return PMEDIA_ERROR_IO;
    }
    if (max_bytes > src->window_cap) {
        max_bytes = src->window_cap;
    }
    req_end = start + (pm_position)max_bytes - 1;
    if (src->total_size >= 0 && req_end >= src->total_size) {
        if (start >= src->total_size) {
            return PMEDIA_EOF;
        }
        req_end = src->total_size - 1;
    }

    memset(&st, 0, sizeof(st));
    st.src = src;
    st.req_start = start;
    st.is_probe = is_probe;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.version = PHTTP_STREAM_VERSION;
    opts.timeout_ms = src->timeout_ms;
    opts.body_limit = is_probe ? APP_MEDIA_DISK_CACHE_MAX_BYTES : src->window_cap;
    opts.headers = app_range_headers_cb;
    opts.sink = app_range_sink_cb;
    opts.user_data = &st;

    req = NULL;
    rc = PHttp_StreamCreateRangeGet(src->url, start, req_end, NULL, &opts, &req);
    if (rc != PHTTP_STREAM_OK) {
        src->last_http_result = rc;
        return PMEDIA_ERROR_IO;
    }

    EnterCriticalSection(&src->lock);
    src->active_http = req;
    if (src->cancelled) {
        PHttp_StreamCancel(req);
    }
    LeaveCriticalSection(&src->lock);

    rc = PHttp_StreamExecute(req);

    EnterCriticalSection(&src->lock);
    src->active_http = NULL;
    LeaveCriticalSection(&src->lock);

    memset(&res, 0, sizeof(res));
    res.size = sizeof(res);
    res.version = PHTTP_STREAM_VERSION;
    if (PHttp_StreamGetResult(req, &res) == PHTTP_STREAM_OK) {
        src->last_http_status = res.status_code;
        if (res.final_url[0] != '\0') {
            strncpy(src->url, res.final_url, sizeof(src->url) - 1);
            src->url[sizeof(src->url) - 1] = '\0';
        }
    }
    src->last_http_result = rc;
    PHttp_StreamClose(req);

    if (src->cancelled || rc == PHTTP_STREAM_CANCELLED) {
        return PMEDIA_ERROR_IO;
    }

    if (st.status_code == 416) {
        if (st.has_range_info && (st.range_info.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN)) {
            src->total_size = st.range_info.total;
            if (start >= src->total_size) {
                return PMEDIA_EOF;
            }
        }
        return PMEDIA_ERROR_IO;
    }

    if (st.status_code == 206 && rc == PHTTP_STREAM_OK && st.has_range_info &&
            (st.range_info.flags & PHTTP_RANGE_FLAG_HAS_RANGE)) {
        src->range_supported = 1;
        src->seekable = 1;
        if (st.range_info.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) {
            src->total_size = st.range_info.total;
        }
        src->window_offset = st.range_info.start;
        src->window_len = st.received;
        return st.received > 0 ? PMEDIA_OK : PMEDIA_EOF;
    }

    if (is_probe && st.status_code == 200 && rc == PHTTP_STREAM_OK) {
        src->range_supported = 0;
        if (st.use_disk_cache) {
            src->cache_complete = 1;
            src->total_size = src->cache_size;
            src->seekable = 1; /* Full entity cached locally within budget */
        } else {
            src->window_offset = 0;
            src->window_len = st.received;
            src->total_size = (pm_position)st.received;
            src->seekable = 1; /* Small entity fits completely in window */
        }
        return PMEDIA_OK;
    }

    return PMEDIA_ERROR_IO;
}

static int app_media_http_read(void *context, unsigned char *destination,
                               int capacity, int *out_read)
{
    AppMediaSource *src;
    pm_position offset_in_win;
    unsigned long avail;
    unsigned long to_copy;
    DWORD got;
    int rc;

    src = (AppMediaSource *)context;
    if (src == NULL || destination == NULL || capacity <= 0 || out_read == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    *out_read = 0;
    if (src->cancelled) {
        return PMEDIA_ERROR_IO;
    }
    if (src->total_size >= 0 && src->position >= src->total_size) {
        return PMEDIA_EOF;
    }

    /* Non-Range 200 disk-cached path */
    if (!src->range_supported && src->cache_file != INVALID_HANDLE_VALUE) {
        if (src->position >= src->cache_size) {
            return PMEDIA_EOF;
        }
        if (app_file_seek_abs(src->cache_file, src->position) != 0) {
            return PMEDIA_ERROR_IO;
        }
        got = 0;
        if (!ReadFile(src->cache_file, destination, (DWORD)capacity, &got, NULL)) {
            return PMEDIA_ERROR_IO;
        }
        if (got == 0) {
            return PMEDIA_EOF;
        }
        src->position += (pm_position)got;
        *out_read = (int)got;
        return PMEDIA_OK;
    }

    /* Check in-memory sliding window hit */
    if (src->window_len > 0 &&
            src->position >= src->window_offset &&
            src->position < src->window_offset + (pm_position)src->window_len) {
        offset_in_win = src->position - src->window_offset;
        avail = src->window_len - (unsigned long)offset_in_win;
        to_copy = (unsigned long)capacity < avail ? (unsigned long)capacity : avail;
        memcpy(destination, src->window_buf + (unsigned long)offset_in_win, to_copy);
        src->position += (pm_position)to_copy;
        *out_read = (int)to_copy;
        return PMEDIA_OK;
    }

    /* Window miss */
    if (!src->range_supported) {
        return PMEDIA_EOF;
    }

    rc = app_media_http_fetch_window(src, src->position,
            APP_MEDIA_HTTP_CHUNK_BYTES, 0);
    if (rc != PMEDIA_OK) {
        return rc;
    }
    if (src->position < src->window_offset ||
            src->position >= src->window_offset + (pm_position)src->window_len) {
        return PMEDIA_ERROR_IO;
    }
    offset_in_win = src->position - src->window_offset;
    avail = src->window_len - (unsigned long)offset_in_win;
    to_copy = (unsigned long)capacity < avail ? (unsigned long)capacity : avail;
    memcpy(destination, src->window_buf + (unsigned long)offset_in_win, to_copy);
    src->position += (pm_position)to_copy;
    *out_read = (int)to_copy;
    return PMEDIA_OK;
}

static int app_media_http_seek(void *context, pm_position offset,
                               int origin, pm_position *out_position)
{
    AppMediaSource *src;
    pm_position target;

    src = (AppMediaSource *)context;
    if (src == NULL) {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (!src->seekable) {
        return PMEDIA_ERROR_NOT_SEEKABLE;
    }
    if (origin == PMEDIA_SEEK_SET) {
        target = offset;
    } else if (origin == PMEDIA_SEEK_CUR) {
        target = src->position + offset;
    } else if (origin == PMEDIA_SEEK_END) {
        if (src->total_size < 0) {
            return PMEDIA_ERROR_NOT_SEEKABLE;
        }
        target = src->total_size + offset;
    } else {
        return PMEDIA_ERROR_ARGUMENT;
    }
    if (target < 0 || (src->total_size >= 0 && target > src->total_size)) {
        return PMEDIA_ERROR_IO;
    }
    src->position = target;
    if (out_position != NULL) {
        *out_position = target;
    }
    return PMEDIA_OK;
}

/* ---- Public constructors & lifecycle ---------------------------------- */

AppMediaSource *AppMediaSource_OpenFile(const WCHAR *path)
{
    AppMediaSource *src;
    HANDLE h;
    DWORD low;
    DWORD high;
    LARGE_INTEGER li;

    if (path == NULL || path[0] == L'\0') {
        return NULL;
    }
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    high = 0;
    low = GetFileSize(h, &high);
    if (low == 0xFFFFFFFF && GetLastError() != NO_ERROR) {
        CloseHandle(h);
        return NULL;
    }
    li.LowPart = low;
    li.HighPart = (LONG)high;

    src = (AppMediaSource *)calloc(1, sizeof(*src));
    if (src == NULL) {
        CloseHandle(h);
        return NULL;
    }
    src->kind = APP_MEDIA_SOURCE_KIND_FILE;
    src->seekable = 1;
    src->file_handle = h;
    src->cache_file = INVALID_HANDLE_VALUE;
    src->total_size = li.QuadPart;
    InitializeCriticalSection(&src->lock);
    return src;
}

AppMediaSource *AppMediaSource_OpenHttp(const char *url,
                                        const WCHAR *cache_dir,
                                        unsigned long timeout_ms)
{
    AppMediaSource *src;
    int rc;

    if (url == NULL || url[0] == '\0' || strlen(url) >= PHTTP_URL_MAX) {
        return NULL;
    }
    src = (AppMediaSource *)calloc(1, sizeof(*src));
    if (src == NULL) {
        return NULL;
    }
    src->kind = APP_MEDIA_SOURCE_KIND_HTTP;
    src->file_handle = INVALID_HANDLE_VALUE;
    src->cache_file = INVALID_HANDLE_VALUE;
    src->total_size = -1;
    src->timeout_ms = timeout_ms == 0 ? APP_MEDIA_DEFAULT_TIMEOUT_MS : timeout_ms;
    strcpy(src->url, url);
    if (cache_dir != NULL && cache_dir[0] != L'\0') {
        wcsncpy(src->cache_dir, cache_dir, MAX_PATH - 1);
        src->cache_dir[MAX_PATH - 1] = L'\0';
    }
    InitializeCriticalSection(&src->lock);

    src->window_cap = APP_MEDIA_HTTP_WINDOW_BYTES;
    src->window_buf = (unsigned char *)VirtualAlloc(NULL, src->window_cap,
            MEM_COMMIT, PAGE_READWRITE);
    if (src->window_buf == NULL) {
        AppMediaSource_Close(src);
        return NULL;
    }

    rc = app_media_http_fetch_window(src, 0, APP_MEDIA_PROBE_CHUNK_BYTES, 1);
    if (rc != PMEDIA_OK) {
        AppMediaSource_Close(src);
        return NULL;
    }
    return src;
}

void AppMediaSource_Cancel(AppMediaSource *source)
{
    if (source == NULL) {
        return;
    }
    EnterCriticalSection(&source->lock);
    source->cancelled = 1;
    if (source->active_http != NULL) {
        PHttp_StreamCancel(source->active_http);
    }
    LeaveCriticalSection(&source->lock);
}

int AppMediaSource_GetCallbacks(AppMediaSource *source,
                                pm_source_callbacks *out_callbacks)
{
    if (source == NULL || out_callbacks == NULL) {
        return -1;
    }
    memset(out_callbacks, 0, sizeof(*out_callbacks));
    out_callbacks->size = sizeof(*out_callbacks);
    out_callbacks->context = source;
    out_callbacks->tell = app_media_common_tell;
    out_callbacks->size_callback = app_media_common_size;
    if (source->kind == APP_MEDIA_SOURCE_KIND_FILE) {
        out_callbacks->read = app_media_file_read;
        out_callbacks->seek = app_media_file_seek;
    } else if (source->kind == APP_MEDIA_SOURCE_KIND_HTTP) {
        out_callbacks->read = app_media_http_read;
        out_callbacks->seek = app_media_http_seek;
    } else {
        return -1;
    }
    return 0;
}

int AppMediaSource_IsSeekable(const AppMediaSource *source)
{
    return source != NULL ? source->seekable : 0;
}

pm_position AppMediaSource_TotalSize(const AppMediaSource *source)
{
    return source != NULL ? source->total_size : -1;
}

int AppMediaSource_LastHttpStatus(const AppMediaSource *source)
{
    return source != NULL ? source->last_http_status : 0;
}

int AppMediaSource_LastHttpResult(const AppMediaSource *source)
{
    return source != NULL ? source->last_http_result : 0;
}

void AppMediaSource_Close(AppMediaSource *source)
{
    if (source == NULL) {
        return;
    }
    AppMediaSource_Cancel(source);
    if (source->file_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(source->file_handle);
        source->file_handle = INVALID_HANDLE_VALUE;
    }
    if (source->cache_file != INVALID_HANDLE_VALUE) {
        CloseHandle(source->cache_file);
        source->cache_file = INVALID_HANDLE_VALUE;
    }
    if (source->owns_cache_file && source->cache_path[0] != L'\0') {
        DeleteFileW(source->cache_path);
        source->owns_cache_file = 0;
    }
    if (source->window_buf != NULL) {
        VirtualFree(source->window_buf, 0, MEM_RELEASE);
        source->window_buf = NULL;
    }
    DeleteCriticalSection(&source->lock);
    free(source);
}
