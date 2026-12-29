/*
 * positron_http.c - HTTP/1.1 client over positron_tls.
 *
 * Lives on top of positron_tls (linked directly via .lib import).
 * Plain HTTP uses WM WinInet; modern HTTPS uses positron_tls.
 * No keep-alive in this phase (Connection: close).
 *
 * C89 only: no slash-slash comments, no mid-block declarations.
 */

#include <windows.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <wininet.h>   /* WM6 built-in HTTP: used for plaintext http:// */

#include "positron_tls.h"
#include "positron_http.h"
#include "miniz_tinfl.h"
#include "p_http_cookie.h"
#include "p_http_cache.h"
#include "../compat/positron_accel_loader.h"

#define MAX_RESP_BODY    (4 * 1024 * 1024)   /* 4 MB cap (large bodies in 0x42000000+ pool) */
#define INITIAL_BUFCAP   8192
#define MAX_REDIRECTS    5                    /* 3xx Location follow limit */

#define PHTTP_BODY_OK          0
#define PHTTP_BODY_READ_ERROR -1
#define PHTTP_BODY_TOO_LARGE  -2
#define PHTTP_BODY_NO_MEMORY  -3
#define PHTTP_CHUNK_BUFFER_MAX (MAX_RESP_BODY + 4096)
#define PHTTP_POOL_SLOTS       6
#define PHTTP_POOL_IDLE_TTL_MS 30000UL

static BOOL g_initialized = FALSE;
static BOOL g_insecure    = FALSE;   /* default: verify chain + hostname */

typedef struct phttp_pool_entry {
    int    used;
    char   host[256];
    int    port;
    BOOL   insecure;
    HANDLE conn;
    DWORD  stored_tick;
    DWORD  lru_stamp;
} phttp_pool_entry;

static CRITICAL_SECTION g_pool_lock;
static BOOL             g_pool_lock_ready = FALSE;
static phttp_pool_entry g_pool[PHTTP_POOL_SLOTS];
static DWORD            g_pool_lru_counter = 0;

typedef struct phttp_observer_state {
    PHttpObserverCallback callback;
    void*                 user_data;
    int                   terminal;
    int                   last_phase;
    int                   status_code;
    int                   last_received;
    int                   last_total;
    int                   redirect_hop;
    int                   port;
    unsigned int          flags;
    char                  scheme[PHTTP_OBSERVER_SCHEME_CAPACITY];
    char                  host[PHTTP_OBSERVER_HOST_CAPACITY];
    char                  failure_code[PHTTP_OBSERVER_ERROR_CODE_CAPACITY];
} phttp_observer_state;

static void phttp_observer_copy(char* destination, int capacity,
                                const char* source)
{
    int i;

    if (destination == NULL || capacity <= 0) {
        return;
    }
    if (source == NULL) {
        destination[0] = '\0';
        return;
    }
    for (i = 0; i + 1 < capacity && source[i] != '\0'; i++) {
        destination[i] = source[i];
    }
    destination[i] = '\0';
}

static int phttp_observer_init(phttp_observer_state* state,
                               const PHttpObserver* observer)
{
    memset(state, 0, sizeof(*state));
    state->status_code = -1;
    state->last_received = -1;
    state->last_total = -1;
    state->port = -1;
    if (observer == NULL) {
        return 1;
    }
    if (observer->size < sizeof(PHttpObserver) ||
            observer->version != PHTTP_OBSERVER_VERSION ||
            observer->callback == NULL) {
        return 0;
    }
    state->callback = observer->callback;
    state->user_data = observer->user_data;
    return 1;
}

static void phttp_observer_set_target(phttp_observer_state* state,
                                      int scheme, const char* host, int port,
                                      int redirect_hop)
{
    if (state == NULL) {
        return;
    }
    state->scheme[0] = '\0';
    if (scheme == PHTTP_SCHEME_HTTP) {
        phttp_observer_copy(state->scheme, sizeof(state->scheme), "http");
    } else if (scheme == PHTTP_SCHEME_HTTPS) {
        phttp_observer_copy(state->scheme, sizeof(state->scheme), "https");
    }
    phttp_observer_copy(state->host, sizeof(state->host), host);
    state->port = port;
    state->redirect_hop = redirect_hop;
    state->status_code = -1;
    state->last_phase = PHTTP_PHASE_NONE;
    state->last_received = -1;
    state->last_total = -1;
    state->flags = 0;
}

static void phttp_observer_emit(phttp_observer_state* state, int phase,
                                int received, int total,
                                unsigned int flags)
{
    PHttpObserverEvent event;

    if (state == NULL || state->callback == NULL || state->terminal) {
        return;
    }
    state->last_phase = phase;
    state->last_received = received;
    state->last_total = total;
    state->flags = flags;
    memset(&event, 0, sizeof(event));
    event.size = sizeof(event);
    event.version = PHTTP_OBSERVER_VERSION;
    event.phase = phase;
    event.failure_phase = PHTTP_PHASE_NONE;
    event.redirect_hop = state->redirect_hop;
    event.status_code = state->status_code;
    event.received = received;
    event.total = total;
    event.port = state->port;
    event.flags = flags;
    phttp_observer_copy(event.scheme, sizeof(event.scheme), state->scheme);
    phttp_observer_copy(event.host, sizeof(event.host), state->host);
    state->callback(&event, state->user_data);
}

static void phttp_observer_note_failure(phttp_observer_state* state,
                                         const char* code)
{
    if (state == NULL || state->failure_code[0] != '\0') {
        return;
    }
    phttp_observer_copy(state->failure_code, sizeof(state->failure_code),
                        code != NULL ? code : "HTTP_ERROR");
}

static void phttp_observer_terminal(phttp_observer_state* state, int failed,
                                    const char* message)
{
    PHttpObserverEvent event;

    if (state == NULL || state->callback == NULL || state->terminal) {
        return;
    }
    state->terminal = 1;
    memset(&event, 0, sizeof(event));
    event.size = sizeof(event);
    event.version = PHTTP_OBSERVER_VERSION;
    event.phase = failed ? PHTTP_PHASE_FAILED : PHTTP_PHASE_COMPLETE;
    event.failure_phase = failed ? state->last_phase : PHTTP_PHASE_NONE;
    event.redirect_hop = state->redirect_hop;
    event.status_code = state->status_code;
    event.received = state->last_received;
    event.total = state->last_total;
    event.port = state->port;
    event.flags = state->flags;
    phttp_observer_copy(event.scheme, sizeof(event.scheme), state->scheme);
    phttp_observer_copy(event.host, sizeof(event.host), state->host);
    if (failed) {
        phttp_observer_copy(event.error_code,
                            sizeof(event.error_code),
                            state->failure_code[0] != '\0' ?
                            state->failure_code : "HTTP_ERROR");
        phttp_observer_copy(event.error_message,
                            sizeof(event.error_message), message);
    }
    state->callback(&event, state->user_data);
}

static void phttp_tls_observer_callback(const PTlsConnectObserverEvent* event,
                                        void* user_data)
{
    phttp_observer_state* state;
    int phase;

    state = (phttp_observer_state*)user_data;
    if (event == NULL || state == NULL) {
        return;
    }
    phase = PHTTP_PHASE_NONE;
    if (event->phase == PTLS_CONNECT_PHASE_RESOLVING_NAME) {
        phase = PHTTP_PHASE_RESOLVING_NAME;
    } else if (event->phase == PTLS_CONNECT_PHASE_CONNECTING) {
        phase = PHTTP_PHASE_CONNECTING;
    } else if (event->phase == PTLS_CONNECT_PHASE_TLS_HANDSHAKE) {
        phase = PHTTP_PHASE_TLS_HANDSHAKE;
    }
    if (phase != PHTTP_PHASE_NONE) {
        phttp_observer_emit(state, phase, -1, -1, 0);
    }
}

static void report_progress(PHttpProgressCallback progress, void* user_data,
                            int received, int total)
{
    if (progress != NULL) {
        progress(user_data, received, total);
    }
}

/* ------------------------------------------------------------------- */
/* Bounded same-origin HTTPS Keep-Alive pool                            */
/* ------------------------------------------------------------------- */

static int phttp_pool_host_equal(const char* a, const char* b)
{
    size_t i;
    for (i = 0; a[i] != '\0' && b[i] != '\0'; i++) {
        int ca = (unsigned char)a[i];
        int cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) {
            return 0;
        }
    }
    return a[i] == '\0' && b[i] == '\0';
}

static void phttp_pool_clear_all(void)
{
    HANDLE to_close[PHTTP_POOL_SLOTS];
    int    close_count;
    int    i;

    if (!g_pool_lock_ready) {
        return;
    }
    close_count = 0;
    EnterCriticalSection(&g_pool_lock);
    for (i = 0; i < PHTTP_POOL_SLOTS; i++) {
        if (g_pool[i].used && g_pool[i].conn != NULL) {
            to_close[close_count++] = g_pool[i].conn;
        }
        g_pool[i].used = 0;
        g_pool[i].conn = NULL;
        g_pool[i].host[0] = '\0';
    }
    LeaveCriticalSection(&g_pool_lock);
    for (i = 0; i < close_count; i++) {
        PTls_Close(to_close[i]);
    }
}

static HANDLE phttp_pool_take(const char* host, int port, BOOL insecure)
{
    HANDLE to_close[PHTTP_POOL_SLOTS];
    int    close_count;
    HANDLE result;
    DWORD  now;
    DWORD  best_lru;
    int    best_index;
    int    i;

    if (!g_pool_lock_ready || host == NULL || host[0] == '\0') {
        return NULL;
    }
    close_count = 0;
    result = NULL;
    best_index = -1;
    best_lru = 0;
    now = GetTickCount();

    EnterCriticalSection(&g_pool_lock);
    for (i = 0; i < PHTTP_POOL_SLOTS; i++) {
        if (!g_pool[i].used) {
            continue;
        }
        if ((DWORD)(now - g_pool[i].stored_tick) >= PHTTP_POOL_IDLE_TTL_MS) {
            if (g_pool[i].conn != NULL) {
                to_close[close_count++] = g_pool[i].conn;
            }
            g_pool[i].used = 0;
            g_pool[i].conn = NULL;
            g_pool[i].host[0] = '\0';
            continue;
        }
        if (g_pool[i].port == port && g_pool[i].insecure == insecure &&
                phttp_pool_host_equal(g_pool[i].host, host)) {
            if (best_index < 0 ||
                    (DWORD)(g_pool[i].lru_stamp - best_lru) < 0x80000000UL) {
                best_index = i;
                best_lru = g_pool[i].lru_stamp;
            }
        }
    }
    if (best_index >= 0) {
        result = g_pool[best_index].conn;
        g_pool[best_index].used = 0;
        g_pool[best_index].conn = NULL;
        g_pool[best_index].host[0] = '\0';
    }
    LeaveCriticalSection(&g_pool_lock);

    for (i = 0; i < close_count; i++) {
        PTls_Close(to_close[i]);
    }
    return result;
}

static void phttp_pool_put(const char* host, int port, BOOL insecure,
                           HANDLE conn)
{
    HANDLE to_close[PHTTP_POOL_SLOTS];
    int    close_count;
    DWORD  now;
    size_t host_len;
    int    slot;
    int    oldest_slot;
    DWORD  oldest_lru;
    int    i;

    if (conn == NULL) {
        return;
    }
    if (!g_initialized || !g_pool_lock_ready || host == NULL ||
            host[0] == '\0') {
        PTls_Close(conn);
        return;
    }
    host_len = strlen(host);
    if (host_len >= sizeof(g_pool[0].host)) {
        PTls_Close(conn);
        return;
    }

    close_count = 0;
    slot = -1;
    oldest_slot = 0;
    oldest_lru = 0;
    now = GetTickCount();

    EnterCriticalSection(&g_pool_lock);
    for (i = 0; i < PHTTP_POOL_SLOTS; i++) {
        if (g_pool[i].used &&
                (DWORD)(now - g_pool[i].stored_tick) >= PHTTP_POOL_IDLE_TTL_MS) {
            if (g_pool[i].conn != NULL) {
                to_close[close_count++] = g_pool[i].conn;
            }
            g_pool[i].used = 0;
            g_pool[i].conn = NULL;
            g_pool[i].host[0] = '\0';
        }
        if (!g_pool[i].used) {
            if (slot < 0) {
                slot = i;
            }
        } else if (slot < 0) {
            if (oldest_lru == 0 ||
                    (DWORD)(oldest_lru - g_pool[i].lru_stamp) < 0x80000000UL) {
                oldest_slot = i;
                oldest_lru = g_pool[i].lru_stamp;
            }
        }
    }
    if (slot < 0) {
        slot = oldest_slot;
        if (g_pool[slot].used && g_pool[slot].conn != NULL) {
            to_close[close_count++] = g_pool[slot].conn;
        }
    }
    g_pool[slot].used = 1;
    memcpy(g_pool[slot].host, host, host_len + 1);
    g_pool[slot].port = port;
    g_pool[slot].insecure = insecure;
    g_pool[slot].conn = conn;
    g_pool[slot].stored_tick = now;
    g_pool[slot].lru_stamp = ++g_pool_lru_counter;
    LeaveCriticalSection(&g_pool_lock);

    for (i = 0; i < close_count; i++) {
        PTls_Close(to_close[i]);
    }
}

/* ------------------------------------------------------------------- */
/* DllMain                                                              */
/* ------------------------------------------------------------------- */

BOOL WINAPI DllMain(HANDLE hModule, DWORD reason, LPVOID lpReserved)
{
    (void)hModule;
    if (reason == DLL_PROCESS_ATTACH) {
        if (!g_pool_lock_ready) {
            InitializeCriticalSection(&g_pool_lock);
            memset(g_pool, 0, sizeof(g_pool));
            g_pool_lock_ready = TRUE;
        }
        phttp_cache_init();
    } else if (reason == DLL_PROCESS_DETACH) {
        if (lpReserved == NULL) {
            phttp_cache_shutdown();
        }
        if (g_pool_lock_ready) {
            if (lpReserved == NULL) {
                phttp_pool_clear_all();
            }
            DeleteCriticalSection(&g_pool_lock);
            g_pool_lock_ready = FALSE;
        }
    }
    return TRUE;
}

/* ------------------------------------------------------------------- */
/* Init / Cleanup                                                       */
/* ------------------------------------------------------------------- */

PHTTP_API BOOL PHttp_Init(void)
{
    if (g_initialized) {
        return TRUE;
    }
    if (!PTls_Init()) {
        return FALSE;
    }
    g_initialized = TRUE;
    return TRUE;
}

PHTTP_API void PHttp_Cleanup(void)
{
    if (g_initialized) {
        phttp_cache_release_arena();
        phttp_pool_clear_all();
        PTls_Cleanup();
        g_initialized = FALSE;
    }
}

PHTTP_API void PHttp_TrimCaches(void)
{
    phttp_cache_clear_all();
    phttp_pool_clear_all();
}

PHTTP_API BOOL PHttp_SetInsecure(BOOL insecure)
{
    BOOL prev = g_insecure;
    BOOL next = insecure ? TRUE : FALSE;
    if (next != prev) {
        phttp_cache_clear_all();
        phttp_pool_clear_all();
    }
    g_insecure = next;
    return prev;
}

/* ------------------------------------------------------------------- */
/* Helpers                                                              */
/* ------------------------------------------------------------------- */

static int ascii_tolower(int c)
{
    if (c >= 'A' && c <= 'Z') {
        return c + 32;
    }
    return c;
}

/* Case-insensitive byte-compare, length-limited.
 * Returns 0 iff first n bytes match (case-insensitive). */
static int ci_memcmp(const char* a, const char* b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        int ca = ascii_tolower((unsigned char)a[i]);
        int cb = ascii_tolower((unsigned char)b[i]);
        if (ca != cb) {
            return ca - cb;
        }
    }
    return 0;
}

/* ---- bytebuf: growable heap byte buffer --------------------------- */

typedef struct {
    char*  data;
    size_t len;
    size_t cap;
} bytebuf;

static int bb_init(bytebuf* b)
{
    b->data = (char*)phttp_buf_alloc(INITIAL_BUFCAP);
    if (b->data == NULL) {
        b->len = 0;
        b->cap = 0;
        return -1;
    }
    b->data[0] = '\0';
    b->len = 0;
    b->cap = INITIAL_BUFCAP;
    return 0;
}

static int bb_reserve(bytebuf* b, size_t needed)
{
    size_t newcap;
    char*  tmp;

    if (b->data == NULL) {
        return -1;
    }
    if (needed + 1 <= b->cap) {
        return 0;
    }
    if (needed + 1 > MAX_RESP_BODY + 65536) {
        return -1;
    }
    newcap = needed + 1;
    tmp = (char*)phttp_buf_realloc(b->data, b->len + 1, newcap);
    if (tmp == NULL) {
        return -1;
    }
    b->data = tmp;
    b->cap = newcap;
    return 0;
}

static int bb_append(bytebuf* b, const char* src, size_t n)
{
    size_t newcap;
    char*  tmp;
    if (b->data == NULL) {
        return -1;
    }
    if (b->len + n + 1 > b->cap) {
        newcap = b->cap;
        while (newcap < b->len + n + 1) {
            newcap *= 2;
            if (newcap > MAX_RESP_BODY + 65536) {
                newcap = MAX_RESP_BODY + 65536;
                if (newcap < b->len + n + 1) {
                    return -1;
                }
                break;
            }
        }
        tmp = (char*)phttp_buf_realloc(b->data, b->len + 1, newcap);
        if (tmp == NULL) {
            return -1;
        }
        b->data = tmp;
        b->cap = newcap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

/* Keep the response body limit separate from the generic request/header
 * buffer so all response paths fail closed at the same boundary. */
static int phttp_body_append(bytebuf* b, const char* src, size_t n)
{
    if (n > (size_t)MAX_RESP_BODY ||
            b->len > (size_t)MAX_RESP_BODY - n) {
        return PHTTP_BODY_TOO_LARGE;
    }
    if (bb_append(b, src, n) != 0) {
        return PHTTP_BODY_NO_MEMORY;
    }
    return PHTTP_BODY_OK;
}

/* Keep chunk framing bounded independently from the decoded body.  The
 * consumed prefix is compacted before each append, so many small chunks do
 * not accumulate their framing overhead for the lifetime of a response. */
static int phttp_chunk_append(bytebuf* raw, size_t* consumed,
                              const char* src, size_t n)
{
    size_t remaining;

    if (raw == NULL || consumed == NULL || src == NULL) {
        return PHTTP_BODY_READ_ERROR;
    }
    if (*consumed > raw->len) {
        return PHTTP_BODY_READ_ERROR;
    }
    remaining = raw->len - *consumed;
    if (n > (size_t)PHTTP_CHUNK_BUFFER_MAX ||
            remaining > (size_t)PHTTP_CHUNK_BUFFER_MAX - n) {
        return PHTTP_BODY_TOO_LARGE;
    }
    if (*consumed > 0) {
        if (remaining == 0) {
            raw->len = 0;
            if (raw->data != NULL) {
                raw->data[0] = '\0';
            }
            *consumed = 0;
        } else if (raw->len + n + 1 > raw->cap ||
                raw->len + n > (size_t)PHTTP_CHUNK_BUFFER_MAX) {
            memmove(raw->data, raw->data + *consumed, remaining);
            raw->len = remaining;
            if (raw->data != NULL) {
                raw->data[raw->len] = '\0';
            }
            *consumed = 0;
        }
    }
    if (bb_append(raw, src, n) != 0) {
        return PHTTP_BODY_NO_MEMORY;
    }
    return PHTTP_BODY_OK;
}

static void bb_free(bytebuf* b)
{
    if (b->data != NULL) {
        phttp_buf_free(b->data);
        b->data = NULL;
    }
    b->len = 0;
    b->cap = 0;
}

/* ---- response object --------------------------------------------- */

/* The public response is the first member.  Private metadata therefore does
 * not change the published PHttpResponse layout or its ABI. */
typedef struct {
    PHttpResponse public_response;
    char          final_url[PHTTP_URL_MAX];
} phttp_response_private;

static PHttpResponse* resp_new(void)
{
    phttp_response_private* r;
    r = (phttp_response_private*)HeapAlloc(GetProcessHeap(),
                                  HEAP_ZERO_MEMORY,
                                  sizeof(phttp_response_private));
    return r == NULL ? NULL : &r->public_response;
}

static phttp_response_private* resp_private(PHttpResponse* response)
{
    return (phttp_response_private*)response;
}

static void resp_set_final_url(PHttpResponse* response, const char* url)
{
    phttp_response_private* private_response;
    size_t length;

    if (response == NULL) {
        return;
    }
    private_response = resp_private(response);
    private_response->final_url[0] = '\0';
    if (url == NULL) {
        return;
    }
    length = strlen(url);
    if (length >= sizeof(private_response->final_url)) {
        return;
    }
    memcpy(private_response->final_url, url, length + 1);
}

static void resp_set_error(PHttpResponse* r, const char* msg)
{
    if (r == NULL || msg == NULL) {
        return;
    }
    _snprintf(r->error_msg, sizeof(r->error_msg) - 1, "%s", msg);
    r->error_msg[sizeof(r->error_msg) - 1] = '\0';
}

static void resp_set_body_result(PHttpResponse* response, int result)
{
    if (result == PHTTP_BODY_TOO_LARGE) {
        resp_set_error(response, "response body too large");
    } else if (result == PHTTP_BODY_NO_MEMORY) {
        resp_set_error(response, "response body allocation failed");
    } else {
        resp_set_error(response, "response body read failed");
    }
    if (response != NULL) {
        response->status_code = 0;
    }
}

/* ---- request building -------------------------------------------- */

static BOOL phttp_headers_have(const char** headers, const char* name)
{
    size_t name_len;
    int    i;

    if (headers == NULL || name == NULL) {
        return FALSE;
    }
    name_len = strlen(name);
    for (i = 0; headers[i] != NULL; i++) {
        size_t len = strlen(headers[i]);
        if (len > name_len &&
                ci_memcmp(headers[i], name, name_len) == 0 &&
                headers[i][name_len] == ':') {
            return TRUE;
        }
    }
    return FALSE;
}

static char* build_request(const char* method, const char* host,
                           const char* path, const char** headers,
                           const char* body, int body_len)
{
    bytebuf b;
    char    cl_line[48];
    int     i;
    int     cl_len;

    if (bb_init(&b) != 0) {
        return NULL;
    }

    /* request line */
    if (bb_append(&b, method, strlen(method)) != 0) goto fail;
    if (bb_append(&b, " ", 1) != 0) goto fail;
    if (bb_append(&b, path, strlen(path)) != 0) goto fail;
    if (bb_append(&b, " HTTP/1.1\r\n", 11) != 0) goto fail;

    /* Host */
    if (bb_append(&b, "Host: ", 6) != 0) goto fail;
    if (bb_append(&b, host, strlen(host)) != 0) goto fail;
    if (bb_append(&b, "\r\n", 2) != 0) goto fail;

    /* default headers (unless caller explicitly supplied them) */
    if (!phttp_headers_have(headers, "Connection")) {
        if (bb_append(&b, "Connection: keep-alive\r\n", 24) != 0) goto fail;
    }
    if (!phttp_headers_have(headers, "User-Agent")) {
        static const char default_ua[] =
            "User-Agent: " PHTTP_DEFAULT_USER_AGENT "\r\n";
        if (bb_append(&b, default_ua, sizeof(default_ua) - 1) != 0) goto fail;
    }
    if (!phttp_headers_have(headers, "Accept-Encoding")) {
        if (bb_append(&b, "Accept-Encoding: gzip, identity\r\n", 33) != 0) goto fail;
    }

    /* user-supplied headers */
    if (headers != NULL) {
        for (i = 0; headers[i] != NULL; i++) {
            if (bb_append(&b, headers[i], strlen(headers[i])) != 0) goto fail;
            if (bb_append(&b, "\r\n", 2) != 0) goto fail;
        }
    }

    /* Content-Length (POST only; body_len == 0 also legal) */
    if (body != NULL) {
        cl_len = _snprintf(cl_line, sizeof(cl_line),
                           "Content-Length: %d\r\n", body_len);
        if (cl_len < 0) goto fail;
        if (bb_append(&b, cl_line, (size_t)cl_len) != 0) goto fail;
    }

    /* header/body separator */
    if (bb_append(&b, "\r\n", 2) != 0) goto fail;

    /* body */
    if (body != NULL && body_len > 0) {
        if (bb_append(&b, body, (size_t)body_len) != 0) goto fail;
    }

    return b.data;   /* transfer ownership to caller */

fail:
    bb_free(&b);
    return NULL;
}

/* ---- header parsing ---------------------------------------------- */

/* Parse status code from "HTTP/1.1 NNN reason..." */
static int parse_status(const char* line, size_t hlen)
{
    size_t i;
    int    code;
    code = 0;
    for (i = 0; i < hlen; i++) {
        if (line[i] == ' ') {
            i++;
            while (i < hlen && line[i] >= '0' && line[i] <= '9') {
                code = code * 10 + (line[i] - '0');
                i++;
            }
            return code;
        }
    }
    return 0;
}

/* Find header value (case-insensitive). Returns pointer into headers
 * or NULL. Length of value is returned in *out_len. */
static const char* find_header(const char* headers, size_t hlen,
                               const char* name, size_t* out_len)
{
    size_t name_len;
    size_t i;
    size_t line_start;
    size_t value_start;

    name_len = strlen(name);
    *out_len = 0;

    /* skip status line */
    for (i = 0; i + 1 < hlen; i++) {
        if (headers[i] == '\r' && headers[i + 1] == '\n') {
            i += 2;
            break;
        }
    }

    while (i < hlen) {
        line_start = i;
        if (i + name_len + 1 > hlen) {
            break;
        }
        if (ci_memcmp(headers + i, name, name_len) == 0
            && headers[i + name_len] == ':') {
            value_start = i + name_len + 1;
            while (value_start < hlen
                   && (headers[value_start] == ' '
                       || headers[value_start] == '\t')) {
                value_start++;
            }
            i = value_start;
            while (i + 1 < hlen
                   && !(headers[i] == '\r' && headers[i + 1] == '\n')) {
                i++;
            }
            *out_len = i - value_start;
            return headers + value_start;
        }
        /* move to next line */
        while (i + 1 < hlen
               && !(headers[i] == '\r' && headers[i + 1] == '\n')) {
            i++;
        }
        if (i + 1 >= hlen) {
            break;
        }
        i += 2;
        if (i == line_start) {
            break;
        }
    }
    return NULL;
}

static int parse_content_length(const char* headers, size_t hlen)
{
    const char* v;
    size_t      vlen;
    char        tmp[32];

    v = find_header(headers, hlen, "Content-Length", &vlen);
    if (v == NULL || vlen == 0 || vlen >= sizeof(tmp)) {
        return -1;
    }
    memcpy(tmp, v, vlen);
    tmp[vlen] = '\0';
    return (int)strtol(tmp, NULL, 10);
}

static BOOL is_chunked(const char* headers, size_t hlen)
{
    const char* v;
    size_t      vlen;

    v = find_header(headers, hlen, "Transfer-Encoding", &vlen);
    if (v == NULL) {
        return FALSE;
    }
    /* value contains "chunked" (possibly with other codings) */
    if (vlen >= 7 && ci_memcmp(v, "chunked", 7) == 0) {
        return TRUE;
    }
    {
        size_t i;
        for (i = 0; i + 7 <= vlen; i++) {
            if (ci_memcmp(v + i, "chunked", 7) == 0) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOL phttp_header_has_token(const char* value, size_t vlen,
                                   const char* token)
{
    size_t tlen;
    size_t i;

    if (value == NULL || token == NULL) {
        return FALSE;
    }
    tlen = strlen(token);
    if (tlen == 0) {
        return FALSE;
    }
    i = 0;
    while (i < vlen) {
        size_t start;
        size_t end;
        while (i < vlen && (value[i] == ' ' || value[i] == '\t' ||
                value[i] == ',')) {
            i++;
        }
        start = i;
        while (i < vlen && value[i] != ',') {
            i++;
        }
        end = i;
        while (end > start && (value[end - 1] == ' ' ||
                value[end - 1] == '\t')) {
            end--;
        }
        if (end - start == tlen && ci_memcmp(value + start, token, tlen) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL phttp_is_gzip_encoding(const char* headers, size_t hlen)
{
    const char* v;
    size_t      vlen;

    v = find_header(headers, hlen, "Content-Encoding", &vlen);
    if (v == NULL || vlen == 0) {
        return FALSE;
    }
    while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) {
        vlen--;
    }
    if ((vlen == 4 && ci_memcmp(v, "gzip", 4) == 0) ||
            (vlen == 6 && ci_memcmp(v, "x-gzip", 6) == 0)) {
        return TRUE;
    }
    return FALSE;
}

static BOOL phttp_connection_wants_close(const char* headers, size_t hlen)
{
    const char* v;
    size_t      vlen;
    BOOL        is_http10;

    is_http10 = (hlen >= 8 && ci_memcmp(headers, "HTTP/1.0", 8) == 0) ?
                TRUE : FALSE;
    v = find_header(headers, hlen, "Connection", &vlen);
    if (v != NULL && phttp_header_has_token(v, vlen, "close")) {
        return TRUE;
    }
    if (is_http10) {
        if (v == NULL || !phttp_header_has_token(v, vlen, "keep-alive")) {
            return TRUE;
        }
    }
    return FALSE;
}

/* ---- bounded RFC 1952 gzip decompression ------------------------- */

static unsigned long phttp_crc32_update(unsigned long crc,
                                        const unsigned char* data, size_t len)
{
    static const unsigned long k_nibble[16] = {
        0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
        0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
        0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
        0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL
    };
    size_t i;

    crc = ~crc;
    for (i = 0; i < len; i++) {
        crc ^= (unsigned long)data[i];
        crc = (crc >> 4) ^ k_nibble[crc & 0x0FUL];
        crc = (crc >> 4) ^ k_nibble[crc & 0x0FUL];
    }
    return ~crc;
}

static unsigned long phttp_read_le32(const unsigned char* p)
{
    return (unsigned long)p[0]
         | ((unsigned long)p[1] << 8)
         | ((unsigned long)p[2] << 16)
         | ((unsigned long)p[3] << 24);
}

static int phttp_gunzip_bounded(const unsigned char* src, size_t src_len,
                                bytebuf* out, size_t max_out)
{
    tinfl_decompressor* decomp;
    unsigned char*      dict;
    size_t              in_pos;
    size_t              total_out;
    int                 rc;
    const PositronAccelVTable *vt;

    if (src == NULL || out == NULL || src_len < 18) {
        return PHTTP_BODY_READ_ERROR;
    }
    vt = PositronAccel_GetVTable();

    /* Hint initial allocation using trailing ISIZE when within cap. */
    {
        unsigned long hint = phttp_read_le32(src + src_len - 4);
        if (hint > 0 && hint <= (unsigned long)max_out) {
            (void)bb_reserve(out, (size_t)hint);
        }
    }

    decomp = (tinfl_decompressor*)HeapAlloc(GetProcessHeap(), 0,
                                            sizeof(tinfl_decompressor));
    dict = (unsigned char*)HeapAlloc(GetProcessHeap(), 0, TINFL_LZ_DICT_SIZE);
    if (decomp == NULL || dict == NULL) {
        if (decomp != NULL) HeapFree(GetProcessHeap(), 0, decomp);
        if (dict != NULL) HeapFree(GetProcessHeap(), 0, dict);
        return PHTTP_BODY_NO_MEMORY;
    }

    in_pos = 0;
    total_out = 0;
    rc = PHTTP_BODY_OK;

    while (in_pos < src_len) {
        unsigned char flg;
        size_t        dict_ofs;
        size_t        member_out;
        unsigned long crc;
        unsigned long expected_crc;
        unsigned long expected_isize;

        if (src_len - in_pos < 18) {
            rc = PHTTP_BODY_READ_ERROR;
            break;
        }
        if (src[in_pos] != 0x1F || src[in_pos + 1] != 0x8B ||
                src[in_pos + 2] != 8) {
            rc = PHTTP_BODY_READ_ERROR;
            break;
        }
        flg = src[in_pos + 3];
        if ((flg & 0xE0) != 0) {
            rc = PHTTP_BODY_READ_ERROR;
            break;
        }
        in_pos += 10;

        if ((flg & 0x04) != 0) {
            unsigned int xlen;
            if (src_len - in_pos < 10) {
                rc = PHTTP_BODY_READ_ERROR;
                break;
            }
            xlen = (unsigned int)src[in_pos] |
                   ((unsigned int)src[in_pos + 1] << 8);
            in_pos += 2;
            if (src_len - in_pos < (size_t)xlen + 8) {
                rc = PHTTP_BODY_READ_ERROR;
                break;
            }
            in_pos += (size_t)xlen;
        }
        if ((flg & 0x08) != 0) {
            while (in_pos < src_len - 8 && src[in_pos] != 0) {
                in_pos++;
            }
            if (in_pos >= src_len - 8) {
                rc = PHTTP_BODY_READ_ERROR;
                break;
            }
            in_pos++;
        }
        if ((flg & 0x10) != 0) {
            while (in_pos < src_len - 8 && src[in_pos] != 0) {
                in_pos++;
            }
            if (in_pos >= src_len - 8) {
                rc = PHTTP_BODY_READ_ERROR;
                break;
            }
            in_pos++;
        }
        if ((flg & 0x02) != 0) {
            if (src_len - in_pos < 10) {
                rc = PHTTP_BODY_READ_ERROR;
                break;
            }
            in_pos += 2;
        }

        tinfl_init(decomp);
        dict_ofs = 0;
        member_out = 0;
        crc = 0;

        for (;;) {
            size_t       in_bytes;
            size_t       out_bytes;
            tinfl_status status;

            in_bytes = src_len - in_pos;
            out_bytes = TINFL_LZ_DICT_SIZE - dict_ofs;
            status = tinfl_decompress(decomp, src + in_pos, &in_bytes,
                                      dict, dict + dict_ofs, &out_bytes, 0);
            in_pos += in_bytes;
            if (out_bytes > 0) {
                int append_rc;
                if (out_bytes > max_out || total_out > max_out - out_bytes) {
                    rc = PHTTP_BODY_TOO_LARGE;
                    break;
                }
                append_rc = phttp_body_append(out,
                        (const char*)(dict + dict_ofs), out_bytes);
                if (append_rc != PHTTP_BODY_OK) {
                    rc = append_rc;
                    break;
                }
                /* Both kernels accept/return the complemented IEEE CRC. */
                if (vt != NULL && vt->crc32_update != NULL && out_bytes >= 64U) {
                    crc = vt->crc32_update((unsigned int) crc,
                            dict + dict_ofs, out_bytes);
                } else {
                    crc = phttp_crc32_update(crc, dict + dict_ofs, out_bytes);
                }
                member_out += out_bytes;
                total_out += out_bytes;
                dict_ofs = (dict_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
            }
            if (status == TINFL_STATUS_DONE) {
                break;
            }
            if (status != TINFL_STATUS_HAS_MORE_OUTPUT) {
                rc = PHTTP_BODY_READ_ERROR;
                break;
            }
        }
        if (rc != PHTTP_BODY_OK) {
            break;
        }
        if (src_len - in_pos < 8) {
            rc = PHTTP_BODY_READ_ERROR;
            break;
        }
        expected_crc = phttp_read_le32(src + in_pos);
        expected_isize = phttp_read_le32(src + in_pos + 4);
        in_pos += 8;
        if (crc != expected_crc ||
                (unsigned long)(member_out & 0xFFFFFFFFUL) != expected_isize) {
            rc = PHTTP_BODY_READ_ERROR;
            break;
        }
    }

    HeapFree(GetProcessHeap(), 0, dict);
    HeapFree(GetProcessHeap(), 0, decomp);
    return rc;
}

/* ---- read helpers ------------------------------------------------ */

/* Read until "\r\n\r\n" sequence found in buf. Returns index of byte
 * AFTER the terminator (i.e. start of body), or -1 on error. */
static int read_until_headers(HANDLE conn, bytebuf* buf,
                              char* tmp, int tmp_cap)
{
    int    n;
    size_t i;
    size_t scan_start = 0;

    while (1) {
        if (buf->len >= 4) {
            for (i = scan_start; i + 3 < buf->len; i++) {
                if (buf->data[i] == '\r' && buf->data[i + 1] == '\n'
                    && buf->data[i + 2] == '\r' && buf->data[i + 3] == '\n') {
                    return (int)(i + 4);
                }
            }
            scan_start = buf->len - 3;
        }
        if (buf->len > 32768) {
            return -1;   /* header block unreasonably large */
        }
        n = PTls_Read(conn, tmp, tmp_cap);
        if (n <= 0) {
            return -1;
        }
        if (bb_append(buf, tmp, (size_t)n) != 0) {
            return -1;
        }
    }
}

/* Decode chunked-encoded body. `prefix`/`prefix_len` is whatever
 * chunked bytes were already present in the receive buffer past the
 * header terminator. Reads further from conn as needed. Appends
 * decoded bytes to out_body. */
static int decode_chunked(HANDLE conn,
                          const char* prefix, int prefix_len,
                          bytebuf* out_body,
                          PHttpProgressCallback progress,
                          void* user_data,
                          phttp_observer_state* observer,
                          int* out_clean_eof,
                          char* tmp, int tmp_cap)
{
    bytebuf raw;
    size_t  pos;
    int     n;
    int     append_result;
    size_t  chunk_size;
    const char* nl;
    size_t  i;
    char    sizebuf[24];

    if (out_clean_eof != NULL) {
        *out_clean_eof = 0;
    }
    if (bb_init(&raw) != 0) {
        return PHTTP_BODY_NO_MEMORY;
    }
    pos = 0;
    if (prefix_len > 0) {
        append_result = phttp_chunk_append(&raw, &pos, prefix,
                (size_t)prefix_len);
        if (append_result != PHTTP_BODY_OK) {
            bb_free(&raw);
            return append_result;
        }
    }

    while (1) {
        /* find \r\n marking end of chunk-size line */
        nl = NULL;
        for (i = pos; i + 1 < raw.len; i++) {
            if (raw.data[i] == '\r' && raw.data[i + 1] == '\n') {
                nl = raw.data + i;
                break;
            }
        }
        if (nl == NULL) {
            n = PTls_Read(conn, tmp, tmp_cap);
            if (n < 0) {
                bb_free(&raw);
                return PHTTP_BODY_READ_ERROR;
            }
            if (n == 0) {
                bb_free(&raw);
                return PHTTP_BODY_READ_ERROR;
            }
            append_result = phttp_chunk_append(&raw, &pos, tmp,
                    (size_t)n);
            if (append_result != PHTTP_BODY_OK) {
                bb_free(&raw);
                return append_result;
            }
            continue;
        }

        /* extract size (hex, possibly with ;ext) */
        {
            size_t size_str_len = (size_t)(nl - (raw.data + pos));
            char* size_end;
            unsigned long parsed_size;
            if (size_str_len >= sizeof(sizebuf)) {
                bb_free(&raw);
                return PHTTP_BODY_READ_ERROR;
            }
            memcpy(sizebuf, raw.data + pos, size_str_len);
            sizebuf[size_str_len] = '\0';
            /* truncate at ';' if chunk-ext present */
            {
                char* semi = strchr(sizebuf, ';');
                if (semi != NULL) {
                    *semi = '\0';
                }
            }
            parsed_size = strtoul(sizebuf, &size_end, 16);
            if (size_end == sizebuf || *size_end != '\0') {
                bb_free(&raw);
                return PHTTP_BODY_READ_ERROR;
            }
            if (parsed_size > (unsigned long)MAX_RESP_BODY) {
                bb_free(&raw);
                return PHTTP_BODY_TOO_LARGE;
            }
            chunk_size = (size_t)parsed_size;
        }
        pos = (size_t)(nl - raw.data) + 2;

        if (chunk_size == 0) {
            /* Consume terminating trailer section so keep-alive sockets stay
             * cleanly aligned on the next response boundary. */
            if (out_clean_eof != NULL) {
                size_t trailer_read = 0;
                for (;;) {
                    while (raw.len - pos < 2 && trailer_read < 4096) {
                        n = PTls_Read(conn, tmp, tmp_cap);
                        if (n <= 0) {
                            break;
                        }
                        trailer_read += (size_t)n;
                        append_result = phttp_chunk_append(&raw, &pos, tmp,
                                (size_t)n);
                        if (append_result != PHTTP_BODY_OK) {
                            break;
                        }
                    }
                    if (raw.len - pos < 2) {
                        break;
                    }
                    if (raw.data[pos] == '\r' && raw.data[pos + 1] == '\n') {
                        pos += 2;
                        if (pos == raw.len) {
                            *out_clean_eof = 1;
                        }
                        break;
                    }
                    nl = NULL;
                    for (i = pos; i + 1 < raw.len; i++) {
                        if (raw.data[i] == '\r' && raw.data[i + 1] == '\n') {
                            nl = raw.data + i;
                            break;
                        }
                    }
                    if (nl != NULL) {
                        pos = (size_t)(nl - raw.data) + 2;
                        continue;
                    }
                    if (trailer_read >= 4096) {
                        break;
                    }
                    n = PTls_Read(conn, tmp, tmp_cap);
                    if (n <= 0) {
                        break;
                    }
                    trailer_read += (size_t)n;
                    append_result = phttp_chunk_append(&raw, &pos, tmp,
                            (size_t)n);
                    if (append_result != PHTTP_BODY_OK) {
                        break;
                    }
                }
            }
            bb_free(&raw);
            return 0;
        }

        if (out_body->len + chunk_size > MAX_RESP_BODY) {
            bb_free(&raw);
            return PHTTP_BODY_TOO_LARGE;
        }

        /* ensure we have chunk_size + 2 (trailing \r\n) bytes past pos */
        while (raw.len - pos < chunk_size + 2) {
            n = PTls_Read(conn, tmp, tmp_cap);
            if (n < 0) {
                bb_free(&raw);
                return PHTTP_BODY_READ_ERROR;
            }
            if (n == 0) {
                bb_free(&raw);
                return PHTTP_BODY_READ_ERROR;
            }
            append_result = phttp_chunk_append(&raw, &pos, tmp,
                    (size_t)n);
            if (append_result != PHTTP_BODY_OK) {
                bb_free(&raw);
                return append_result;
            }
        }

        if (raw.data[pos + chunk_size] != '\r' ||
                raw.data[pos + chunk_size + 1] != '\n') {
            bb_free(&raw);
            return PHTTP_BODY_READ_ERROR;
        }
        n = phttp_body_append(out_body, raw.data + pos, chunk_size);
        if (n != PHTTP_BODY_OK) {
            bb_free(&raw);
            return n;
        }
        phttp_observer_emit(observer, PHTTP_PHASE_RECEIVING_BODY,
                            (int)out_body->len, -1, 0);
        report_progress(progress, user_data, (int)out_body->len, -1);
        pos += chunk_size + 2;   /* skip data + trailing \r\n */
    }
}

/* ---- redirect handling ------------------------------------------- */

static int is_redirect_code(int c)
{
    return (c == 301 || c == 302 || c == 303 || c == 307 || c == 308);
}

/* Bounded NUL-terminated copy. */
static void cstrcpy(char* d, int cap, const char* s)
{
    int n = 0;
    if (cap <= 0) {
        return;
    }
    while (s[n] != '\0' && n < cap - 1) {
        d[n] = s[n];
        n++;
    }
    d[n] = '\0';
}

static int phttp_is_ascii_space(int c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\f' || c == '\v';
}

static int phttp_is_control(int c)
{
    return c < 0x20 || c == 0x7f;
}

static int phttp_starts_with_ci(const char* value, const char* prefix)
{
    size_t i;
    size_t n;

    if (value == NULL || prefix == NULL) {
        return 0;
    }
    n = strlen(prefix);
    for (i = 0; i < n; i++) {
        if (value[i] == '\0' || ascii_tolower((unsigned char)value[i]) !=
                ascii_tolower((unsigned char)prefix[i])) {
            return 0;
        }
    }
    return 1;
}

static int phttp_trim_reference(const char* source, char* destination,
                                int capacity)
{
    const char* start;
    const char* end;
    size_t length;
    const char* scan;

    if (source == NULL || destination == NULL || capacity <= 1) {
        return 1;
    }
    for (scan = source; *scan != '\0'; scan++) {
        if (phttp_is_control((unsigned char)*scan)) {
            destination[0] = '\0';
            return 1;
        }
    }
    start = source;
    while (*start == ' ') {
        start++;
    }
    end = start + strlen(start);
    while (end > start && end[-1] == ' ') {
        end--;
    }
    length = (size_t)(end - start);
    if (length >= (size_t)capacity) {
        destination[0] = '\0';
        return 1;
    }
    memcpy(destination, start, length);
    destination[length] = '\0';
    return 0;
}

static const char* phttp_scheme_name(int scheme)
{
    return scheme == PHTTP_SCHEME_HTTP ? "http" : "https";
}

static int phttp_default_port(int scheme)
{
    return scheme == PHTTP_SCHEME_HTTP ? 80 : 443;
}

static int phttp_document_url(int scheme, const char* host, int port,
                              const char* path, char* url, int capacity)
{
    int default_port;
    int n;

    if ((scheme != PHTTP_SCHEME_HTTP && scheme != PHTTP_SCHEME_HTTPS) ||
            host == NULL || host[0] == '\0' || path == NULL ||
            path[0] != '/' || url == NULL || capacity <= 1 || port <= 0 ||
            port > 65535) {
        return 1;
    }
    default_port = port == phttp_default_port(scheme);
    if (default_port) {
        n = _snprintf(url, capacity - 1, "%s://%s%s",
                phttp_scheme_name(scheme), host, path);
    } else {
        n = _snprintf(url, capacity - 1, "%s://%s:%d%s",
                phttp_scheme_name(scheme), host, port, path);
    }
    url[capacity - 1] = '\0';
    return n < 0 || n >= capacity - 1 ? 1 : 0;
}

static int phttp_normalize_path(const char* source, char* path, int capacity)
{
    int segment_start[128];
    int segment_count;
    int segment_length;
    int n;
    int ended_with_slash;
    const char* p;
    const char* segment;

    if (source == NULL || path == NULL || capacity <= 1 || source[0] != '/') {
        return 1;
    }
    path[0] = '\0';
    n = 1;
    path[0] = '/';
    segment_count = 0;
    ended_with_slash = 1;
    p = source + 1;
    while (*p != '\0' && *p != '?' && *p != '#') {
        segment = p;
        segment_length = 0;
        while (*p != '\0' && *p != '/' && *p != '?' && *p != '#') {
            if (phttp_is_control((unsigned char)*p)) {
                path[0] = '\0';
                return 1;
            }
            p++;
            segment_length++;
        }
        if (segment_length == 0) {
            ended_with_slash = 1;
        } else if (segment_length == 1 && segment[0] == '.') {
            ended_with_slash = 0;
        } else if (segment_length == 2 && segment[0] == '.' &&
                segment[1] == '.') {
            if (segment_count > 0) {
                n = segment_start[segment_count - 1];
                segment_count--;
            }
            ended_with_slash = 0;
        } else {
            if (segment_count >=
                    (int)(sizeof(segment_start) / sizeof(segment_start[0]))) {
                path[0] = '\0';
                return 1;
            }
            if (n > 1 && path[n - 1] != '/') {
                if (n >= capacity - 1) {
                    path[0] = '\0';
                    return 1;
                }
                path[n++] = '/';
            }
            segment_start[segment_count++] = n;
            if (n + segment_length >= capacity) {
                path[0] = '\0';
                return 1;
            }
            memcpy(path + n, segment, (size_t)segment_length);
            n += segment_length;
            ended_with_slash = 0;
        }
        if (*p == '/') {
            p++;
            ended_with_slash = 1;
        }
    }
    if (ended_with_slash && n > 1) {
        if (n >= capacity - 1) {
            path[0] = '\0';
            return 1;
        }
        path[n++] = '/';
    }
    if (*p == '?') {
        while (*p != '\0' && *p != '#') {
            if (phttp_is_control((unsigned char)*p) || n >= capacity - 1) {
                path[0] = '\0';
                return 1;
            }
            path[n++] = *p++;
        }
    }
    path[n] = '\0';
    return 0;
}

static int phttp_merge_reference_path(const char* base_path,
                                      const char* reference, char* output,
                                      int capacity)
{
    const char* query;
    const char* slash;
    int base_length;
    int prefix_length;
    int reference_length;
    int n;

    if (base_path == NULL || base_path[0] != '/' || reference == NULL ||
            output == NULL || capacity <= 1) {
        return 1;
    }
    query = strchr(base_path, '?');
    base_length = query == NULL ? (int)strlen(base_path) :
            (int)(query - base_path);
    if (reference[0] == '\0' || reference[0] == '#') {
        if (base_length + (query == NULL ? 0 : (int)strlen(query)) >=
                capacity) {
            return 1;
        }
        cstrcpy(output, capacity, base_path);
        return 0;
    }
    if (reference[0] == '?') {
        reference_length = (int)strlen(reference);
        if (base_length + reference_length >= capacity) {
            return 1;
        }
        memcpy(output, base_path, (size_t)base_length);
        memcpy(output + base_length, reference, (size_t)reference_length);
        output[base_length + reference_length] = '\0';
        return 0;
    }
    if (reference[0] == '/') {
        if ((int)strlen(reference) >= capacity) {
            return 1;
        }
        cstrcpy(output, capacity, reference);
        return 0;
    }
    slash = base_path + base_length;
    while (slash > base_path && slash[-1] != '/') {
        slash--;
    }
    prefix_length = (int)(slash - base_path);
    reference_length = (int)strlen(reference);
    n = prefix_length + reference_length;
    if (n >= capacity) {
        return 1;
    }
    memcpy(output, base_path, (size_t)prefix_length);
    memcpy(output + prefix_length, reference, (size_t)reference_length);
    output[n] = '\0';
    return 0;
}

static int phttp_parse_resolved_url(const char* url, char* host, int hostcap,
                                    char* path, int pathcap, int* out_port,
                                    int* out_scheme)
{
    const char* p;
    const char* authority_end;
    const char* host_end;
    const char* colon;
    const char* q;
    int scheme;
    int port;
    int digits;
    int n;
    size_t suffix_length;
    char path_source[PHTTP_URL_MAX];

    if (url == NULL || host == NULL || hostcap <= 1 || path == NULL ||
            pathcap <= 1 || out_port == NULL || out_scheme == NULL) {
        return 1;
    }
    host[0] = '\0';
    path[0] = '\0';
    *out_port = 0;
    *out_scheme = 0;
    if (phttp_starts_with_ci(url, "http://")) {
        p = url + 7;
        scheme = PHTTP_SCHEME_HTTP;
    } else if (phttp_starts_with_ci(url, "https://")) {
        p = url + 8;
        scheme = PHTTP_SCHEME_HTTPS;
    } else {
        return 1;
    }
    authority_end = p;
    while (*authority_end != '\0' && *authority_end != '/' &&
            *authority_end != '?' && *authority_end != '#') {
        authority_end++;
    }
    if (authority_end == p) {
        return 1;
    }
    host_end = authority_end;
    colon = NULL;
    for (q = p; q < authority_end; q++) {
        if (*q == '@' || *q == '[' || *q == ']' ||
                phttp_is_ascii_space((unsigned char)*q) ||
                phttp_is_control((unsigned char)*q)) {
            return 1;
        }
        if (*q == ':') {
            if (colon != NULL) {
                return 1;
            }
            colon = q;
        }
    }
    if (colon != NULL) {
        host_end = colon;
    }
    n = (int)(host_end - p);
    if (n <= 0 || n >= hostcap) {
        return 1;
    }
    memcpy(host, p, (size_t)n);
    host[n] = '\0';
    port = phttp_default_port(scheme);
    if (colon != NULL) {
        port = 0;
        digits = 0;
        for (q = colon + 1; q < authority_end; q++) {
            if (*q < '0' || *q > '9' || port > 6553 ||
                    (port == 6553 && *q > '5')) {
                host[0] = '\0';
                path[0] = '\0';
                *out_port = 0;
                *out_scheme = 0;
                return 1;
            }
            port = port * 10 + (*q - '0');
            digits++;
        }
        if (digits == 0 || port <= 0 || port > 65535) {
            host[0] = '\0';
            path[0] = '\0';
            *out_port = 0;
            *out_scheme = 0;
            return 1;
        }
    }
    /* A URL authority may be followed directly by a query or fragment.  The
     * path normalizer intentionally requires a leading slash, so provide the
     * implicit root path before handing those forms to it. */
    if (*authority_end == '\0' || *authority_end == '#') {
        if (phttp_normalize_path("/", path, pathcap) != 0) {
            host[0] = '\0';
            path[0] = '\0';
            *out_port = 0;
            *out_scheme = 0;
            return 1;
        }
    } else if (*authority_end == '?') {
        suffix_length = strlen(authority_end);
        if (suffix_length >= sizeof(path_source) - 1) {
            host[0] = '\0';
            path[0] = '\0';
            *out_port = 0;
            *out_scheme = 0;
            return 1;
        }
        path_source[0] = '/';
        memcpy(path_source + 1, authority_end, suffix_length + 1);
        if (phttp_normalize_path(path_source, path, pathcap) != 0) {
            host[0] = '\0';
            path[0] = '\0';
            *out_port = 0;
            *out_scheme = 0;
            return 1;
        }
    } else if (phttp_normalize_path(authority_end, path, pathcap) != 0) {
        host[0] = '\0';
        path[0] = '\0';
        *out_port = 0;
        *out_scheme = 0;
        return 1;
    }
    *out_port = port;
    *out_scheme = scheme;
    return 0;
}

/* Turn a URL-like request into an absolute URL.  An omitted scheme is a
 * deliberate HTTPS default; callers that need plaintext must say http://. */
static int phttp_prepare_absolute_url(const char* source, char* output,
                                      int capacity)
{
    char trimmed[2048];
    int n;

    if (source == NULL || output == NULL || capacity <= 1 ||
            phttp_trim_reference(source, trimmed, sizeof(trimmed)) != 0 ||
            trimmed[0] == '\0') {
        return 1;
    }
    if (phttp_starts_with_ci(trimmed, "http://") ||
            phttp_starts_with_ci(trimmed, "https://")) {
        n = _snprintf(output, capacity - 1, "%s", trimmed);
    } else if (trimmed[0] == '/' && trimmed[1] == '/') {
        n = _snprintf(output, capacity - 1, "https:%s", trimmed);
    } else {
        n = _snprintf(output, capacity - 1, "https://%s", trimmed);
    }
    output[capacity - 1] = '\0';
    return n < 0 || n >= capacity - 1 ? 1 : 0;
}

static int phttp_reference_has_scheme(const char* reference)
{
    const char* p;

    if (reference == NULL ||
            !((reference[0] >= 'A' && reference[0] <= 'Z') ||
            (reference[0] >= 'a' && reference[0] <= 'z'))) {
        return 0;
    }
    p = reference + 1;
    while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            (*p >= '0' && *p <= '9') || *p == '+' || *p == '-' ||
            *p == '.') {
        p++;
    }
    return *p == ':';
}

/* Resolve a URL reference and return a canonical absolute URL. */
static int phttp_resolve_url_text(const char* base_url,
                                  const char* reference, char* out_url,
                                  int out_url_capacity)
{
    char ref[2048];
    char base[2048];
    char combined[2048];
    char base_host[256];
    char base_path[1024];
    char merged_path[2048];
    char normalized_path[1024];
    char host[256];
    char path[1024];
    int base_port;
    int base_scheme;
    int port;
    int scheme;
    int n;

    if (reference == NULL || out_url == NULL || out_url_capacity <= 1 ||
            phttp_trim_reference(reference, ref, sizeof(ref)) != 0) {
        return 1;
    }
    out_url[0] = '\0';
    if (phttp_reference_has_scheme(ref) &&
            !phttp_starts_with_ci(ref, "http://") &&
            !phttp_starts_with_ci(ref, "https://")) {
        return 1;
    }
    if (base_url != NULL && base_url[0] != '\0') {
        if (phttp_prepare_absolute_url(base_url, base, sizeof(base)) != 0) {
            return 1;
        }
        if (phttp_parse_resolved_url(base, base_host, sizeof(base_host),
                base_path, sizeof(base_path), &base_port, &base_scheme) != 0) {
            return 1;
        }
        if (phttp_starts_with_ci(ref, "http://") ||
                phttp_starts_with_ci(ref, "https://")) {
            cstrcpy(combined, sizeof(combined), ref);
            if (phttp_parse_resolved_url(combined, host, sizeof(host), path,
                    sizeof(path), &port, &scheme) != 0) {
                return 1;
            }
            return phttp_document_url(scheme, host, port, path, out_url,
                    out_url_capacity);
        }
        if (ref[0] == '/' && ref[1] == '/') {
            n = _snprintf(combined, sizeof(combined) - 1, "%s:%s",
                    phttp_scheme_name(base_scheme), ref);
            combined[sizeof(combined) - 1] = '\0';
            if (n < 0 || n >= (int)sizeof(combined) - 1 ||
                    phttp_parse_resolved_url(combined, host, sizeof(host),
                    path, sizeof(path), &port, &scheme) != 0) {
                return 1;
            }
            return phttp_document_url(scheme, host, port, path, out_url,
                    out_url_capacity);
        }
        if (phttp_merge_reference_path(base_path, ref, merged_path,
                sizeof(merged_path)) != 0 ||
                phttp_normalize_path(merged_path, normalized_path,
                sizeof(normalized_path)) != 0) {
            return 1;
        }
        return phttp_document_url(base_scheme, base_host, base_port,
                normalized_path, out_url, out_url_capacity);
    } else {
        if (phttp_prepare_absolute_url(ref, combined, sizeof(combined)) != 0) {
            return 1;
        }
        if (phttp_parse_resolved_url(combined, host, sizeof(host), path,
                sizeof(path), &port, &scheme) != 0) {
            return 1;
        }
        return phttp_document_url(scheme, host, port, path, out_url,
                out_url_capacity);
    }
}

PHTTP_API int PHttp_ResolveReference(const char* base_host, int base_port,
                                     const char* base_path,
                                     const char* reference, char* out_host,
                                     int out_host_capacity, char* out_path,
                                     int out_path_capacity, int* out_port)
{
    char ref[2048];
    char base_url[2048];
    char resolved[2048];
    int base_scheme;
    int effective_base_port;
    int scheme;

    if (out_host == NULL || out_host_capacity <= 1 || out_path == NULL ||
            out_path_capacity <= 1 || out_port == NULL || reference == NULL) {
        return 1;
    }
    out_host[0] = '\0';
    out_path[0] = '\0';
    *out_port = 0;
    if (phttp_trim_reference(reference, ref, sizeof(ref)) != 0) {
        return 1;
    }
    if (base_host != NULL && base_host[0] != '\0' && base_path != NULL) {
        effective_base_port = base_port == 0 ? 443 : base_port;
        base_scheme = effective_base_port == 80 ? PHTTP_SCHEME_HTTP :
                PHTTP_SCHEME_HTTPS;
        if (phttp_document_url(base_scheme, base_host, effective_base_port,
                base_path, base_url, sizeof(base_url)) != 0) {
            return 1;
        }
        if (phttp_resolve_url_text(base_url, ref, resolved,
                sizeof(resolved)) != 0) {
            return 1;
        }
    } else {
        if (!(phttp_starts_with_ci(ref, "http://") ||
                phttp_starts_with_ci(ref, "https://") ||
                (ref[0] == '/' && ref[1] == '/'))) {
            return 1;
        }
        if (phttp_resolve_url_text(NULL, ref, resolved,
                sizeof(resolved)) != 0) {
            return 1;
        }
    }
    return phttp_parse_resolved_url(resolved, out_host, out_host_capacity,
            out_path, out_path_capacity, out_port, &scheme);
}

PHTTP_API int PHttp_ResolveReferenceUrl(const char* base_url,
                                         const char* reference,
                                         char* out_url,
                                         int out_url_capacity)
{
    if (out_url == NULL || out_url_capacity <= 1 || reference == NULL) {
        return 1;
    }
    out_url[0] = '\0';
    return phttp_resolve_url_text(base_url, reference, out_url,
            out_url_capacity);
}

/* Resolve a counted Location header against the current absolute URL. */
static int resolve_redirect_url(const char* loc, size_t loclen,
                               const char* cur_url, char* out_url,
                               int out_capacity)
{
    char location[2048];

    if (loc == NULL || cur_url == NULL || out_url == NULL ||
            loclen >= sizeof(location)) {
        return 0;
    }
    memcpy(location, loc, loclen);
    location[loclen] = '\0';
    return PHttp_ResolveReferenceUrl(cur_url, location, out_url,
            out_capacity) == 0;
}

/* Do not let a secure URL silently cross onto plaintext through a redirect.
 * The policy is enforced after resolution, so relative and network-path
 * Locations are covered as well as absolute URLs. */
static int phttp_redirect_allowed(int current_scheme, const char* next_url)
{
    char host[256];
    char path[1024];
    int port;
    int next_scheme;

    if (current_scheme != PHTTP_SCHEME_HTTPS) {
        return 1;
    }
    if (phttp_parse_resolved_url(next_url, host, sizeof(host), path,
            sizeof(path), &port, &next_scheme) != 0) {
        return 0;
    }
    return next_scheme != PHTTP_SCHEME_HTTP;
}

/* ---- plaintext HTTP via WinInet (WM5/WM6/CE5 built-in, dynamically loaded on WinCE) ---- */

#ifdef _WIN32_WCE
typedef HINTERNET (WINAPI *pfn_InternetOpenW_t)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef HINTERNET (WINAPI *pfn_InternetConnectW_t)(HINTERNET, LPCWSTR, INTERNET_PORT, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD_PTR);
typedef BOOL (WINAPI *pfn_InternetSetOptionW_t)(HINTERNET, DWORD, LPVOID, DWORD);
typedef HINTERNET (WINAPI *pfn_HttpOpenRequestW_t)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR*, DWORD, DWORD_PTR);
typedef BOOL (WINAPI *pfn_HttpAddRequestHeadersW_t)(HINTERNET, LPCWSTR, DWORD, DWORD);
typedef BOOL (WINAPI *pfn_HttpSendRequestW_t)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD);
typedef BOOL (WINAPI *pfn_HttpQueryInfoW_t)(HINTERNET, DWORD, LPVOID, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *pfn_InternetReadFile_t)(HINTERNET, LPVOID, DWORD, LPDWORD);
typedef BOOL (WINAPI *pfn_InternetCloseHandle_t)(HINTERNET);

typedef struct phttp_wininet_api {
    LONG loaded;
    HMODULE module;
    pfn_InternetOpenW_t pInternetOpenW;
    pfn_InternetConnectW_t pInternetConnectW;
    pfn_InternetSetOptionW_t pInternetSetOptionW;
    pfn_HttpOpenRequestW_t pHttpOpenRequestW;
    pfn_HttpAddRequestHeadersW_t pHttpAddRequestHeadersW;
    pfn_HttpSendRequestW_t pHttpSendRequestW;
    pfn_HttpQueryInfoW_t pHttpQueryInfoW;
    pfn_InternetReadFile_t pInternetReadFile;
    pfn_InternetCloseHandle_t pInternetCloseHandle;
} phttp_wininet_api;

static phttp_wininet_api g_wininet;

static int phttp_wininet_ensure(void)
{
    if (InterlockedCompareExchange(&g_wininet.loaded, 0, 0) == 2) {
        return g_wininet.pInternetOpenW != NULL ? 1 : 0;
    }
    if (InterlockedCompareExchange(&g_wininet.loaded, 1, 0) == 0) {
        HMODULE mod = LoadLibraryW(L"wininet.dll");
        if (mod != NULL) {
            pfn_InternetOpenW_t fn_open = (pfn_InternetOpenW_t) GetProcAddress(mod, L"InternetOpenW");
            pfn_InternetConnectW_t fn_conn = (pfn_InternetConnectW_t) GetProcAddress(mod, L"InternetConnectW");
            pfn_InternetSetOptionW_t fn_setopt = (pfn_InternetSetOptionW_t) GetProcAddress(mod, L"InternetSetOptionW");
            pfn_HttpOpenRequestW_t fn_req = (pfn_HttpOpenRequestW_t) GetProcAddress(mod, L"HttpOpenRequestW");
            pfn_HttpAddRequestHeadersW_t fn_addhdr = (pfn_HttpAddRequestHeadersW_t) GetProcAddress(mod, L"HttpAddRequestHeadersW");
            pfn_HttpSendRequestW_t fn_send = (pfn_HttpSendRequestW_t) GetProcAddress(mod, L"HttpSendRequestW");
            pfn_HttpQueryInfoW_t fn_qinfo = (pfn_HttpQueryInfoW_t) GetProcAddress(mod, L"HttpQueryInfoW");
            pfn_InternetReadFile_t fn_read = (pfn_InternetReadFile_t) GetProcAddress(mod, L"InternetReadFile");
            pfn_InternetCloseHandle_t fn_close = (pfn_InternetCloseHandle_t) GetProcAddress(mod, L"InternetCloseHandle");
            if (fn_open && fn_conn && fn_setopt && fn_req && fn_addhdr &&
                    fn_send && fn_qinfo && fn_read && fn_close) {
                g_wininet.module = mod;
                g_wininet.pInternetOpenW = fn_open;
                g_wininet.pInternetConnectW = fn_conn;
                g_wininet.pInternetSetOptionW = fn_setopt;
                g_wininet.pHttpOpenRequestW = fn_req;
                g_wininet.pHttpAddRequestHeadersW = fn_addhdr;
                g_wininet.pHttpSendRequestW = fn_send;
                g_wininet.pHttpQueryInfoW = fn_qinfo;
                g_wininet.pInternetReadFile = fn_read;
                g_wininet.pInternetCloseHandle = fn_close;
            } else {
                FreeLibrary(mod);
            }
        }
        InterlockedExchange(&g_wininet.loaded, 2);
    } else {
        while (InterlockedCompareExchange(&g_wininet.loaded, 0, 0) != 2) {
            Sleep(1);
        }
    }
    return g_wininet.pInternetOpenW != NULL ? 1 : 0;
}

#define PHTTP_WI_OPEN            g_wininet.pInternetOpenW
#define PHTTP_WI_CONNECT         g_wininet.pInternetConnectW
#define PHTTP_WI_SETOPTION       g_wininet.pInternetSetOptionW
#define PHTTP_WI_OPENREQUEST     g_wininet.pHttpOpenRequestW
#define PHTTP_WI_ADDHEADERS      g_wininet.pHttpAddRequestHeadersW
#define PHTTP_WI_SENDREQUEST     g_wininet.pHttpSendRequestW
#define PHTTP_WI_QUERYINFO       g_wininet.pHttpQueryInfoW
#define PHTTP_WI_READFILE        g_wininet.pInternetReadFile
#define PHTTP_WI_CLOSE           g_wininet.pInternetCloseHandle
#else
static int phttp_wininet_ensure(void) { return 1; }
#define PHTTP_WI_OPEN            InternetOpenW
#define PHTTP_WI_CONNECT         InternetConnectW
#define PHTTP_WI_SETOPTION       InternetSetOptionW
#define PHTTP_WI_OPENREQUEST     HttpOpenRequestW
#define PHTTP_WI_ADDHEADERS      HttpAddRequestHeadersW
#define PHTTP_WI_SENDREQUEST     HttpSendRequestW
#define PHTTP_WI_QUERYINFO       HttpQueryInfoW
#define PHTTP_WI_READFILE        InternetReadFile
#define PHTTP_WI_CLOSE           InternetCloseHandle
#endif

/* Fetch a plain http:// resource using WM6's own WinInet stack rather than a
 * hand-rolled socket/HTTP path (Positron patches WM6, it does not reinvent its
 * networking). HTTPS stays on mbedTLS: WinInet's SChannel is stuck on
 * SSL3/TLS1.0 + old ciphers and cannot reach modern sites, which is the gap
 * positron_tls exists to fill. Auto-redirect is disabled so the caller's loop
 * keeps control of cross-scheme redirects (an http->https hop must switch back
 * to mbedTLS). Writes *out_status, the Location header (UTF-8) into out_loc,
 * and appends the body to *outbody. Returns 0 on success, non-zero on a
 * transport error (with resp's error_msg set). */
static void wininet_read_cache_policy(HINTERNET hReq, int cookie_sent,
        PHttpCookieJarHandle jar, phttp_cache_policy* out_policy)
{
    WCHAR wbuf[256];
    char cc[512];
    char vary[256];
    DWORD sz;
    DWORD idx;
    int has_sc;

    memset(out_policy, 0, sizeof(*out_policy));
    cc[0] = '\0';
    vary[0] = '\0';
    has_sc = 0;
    idx = 0;
    sz = sizeof(wbuf);
    if (PHTTP_WI_QUERYINFO(hReq, HTTP_QUERY_SET_COOKIE, wbuf, &sz, &idx) ||
            GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        has_sc = 1;
    }
    if (!has_sc) {
        idx = 0;
        for (;;) {
            char tmp[256];
            sz = sizeof(wbuf);
            if (!PHTTP_WI_QUERYINFO(hReq, HTTP_QUERY_CACHE_CONTROL, wbuf, &sz, &idx)) {
                break;
            }
            if (WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, tmp, sizeof(tmp), NULL, NULL) > 1) {
                if (cc[0] != '\0' && strlen(cc) + 2 < sizeof(cc)) {
                    strcat(cc, ",");
                }
                if (strlen(cc) + strlen(tmp) < sizeof(cc)) {
                    strcat(cc, tmp);
                }
            }
        }
        idx = 0;
        sz = sizeof(wbuf);
        if (PHTTP_WI_QUERYINFO(hReq, HTTP_QUERY_VARY, wbuf, &sz, &idx)) {
            WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, vary, sizeof(vary), NULL, NULL);
            vary[sizeof(vary) - 1] = '\0';
        }
    }
    phttp_cache_parse_headers(cc, vary, has_sc, cookie_sent, jar, out_policy);
}

static int wininet_fetch(const char* method, const char* host, int port,
                         const char* path, const char** headers,
                         const char* body, int body_len,
                         int* out_status, char* out_loc, int loc_cap,
                         bytebuf* outbody, PHttpResponse* resp,
                         PHttpProgressCallback progress, void* user_data,
                         phttp_observer_state* observer, PHttpCookieJarHandle jar,
                         const PHttpCookieContext* cookie_context,
                         int cookie_sent, phttp_cache_policy* out_cache_policy)
{
    HINTERNET hInet = NULL;
    HINTERNET hConn = NULL;
    HINTERNET hReq  = NULL;
    WCHAR     whost[256];
    WCHAR     wpath[1024];
    WCHAR     wmethod[8];
    DWORD     flags;
    DWORD     code;
    DWORD     sz;
    DWORD     content_length;
    int       total;
    int       rc = 1;

    out_loc[0] = '\0';
    *out_status = 0;

    if (!phttp_wininet_ensure()) {
        resp_set_error(resp, "WinInet unavailable on this device");
        phttp_observer_note_failure(observer, "WININET");
        return 1;
    }

    MultiByteToWideChar(CP_UTF8, 0, host, -1, whost, 256);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024);
    MultiByteToWideChar(CP_UTF8, 0, method, -1, wmethod, 8);

    hInet = PHTTP_WI_OPEN(PHTTP_DEFAULT_USER_AGENT_W,
                          jar ? INTERNET_OPEN_TYPE_DIRECT : INTERNET_OPEN_TYPE_PRECONFIG,
                          NULL, NULL, 0);
    if (hInet == NULL) {
        resp_set_error(resp, "InternetOpen failed");
        phttp_observer_note_failure(observer, "WININET");
        goto wdone;
    }

    /* WinInet hides DNS, proxy selection and the socket connect boundary.
     * Report the single observable transport operation and mark it merged;
     * never claim that a DNS or TCP sub-stage completed separately. */
    phttp_observer_emit(observer, PHTTP_PHASE_CONNECTING, -1, -1,
                        PHTTP_OBSERVER_FLAG_PHASE_MERGED);
    hConn = PHTTP_WI_CONNECT(hInet, whost, (INTERNET_PORT)port, NULL, NULL,
                             INTERNET_SERVICE_HTTP, 0, 0);
    if (hConn == NULL) {
        char eb[160];
        _snprintf(eb, sizeof(eb) - 1, "%s:%d (http): InternetConnect err=%lu",
                  host, port, (unsigned long)GetLastError());
        eb[sizeof(eb) - 1] = '\0';
        resp_set_error(resp, eb);
        phttp_observer_note_failure(observer, "WININET");
        goto wdone;
    }

    flags = INTERNET_FLAG_NO_AUTO_REDIRECT | INTERNET_FLAG_NO_CACHE_WRITE |
            INTERNET_FLAG_RELOAD;
    if (jar) {
        DWORD timeout = 30000;
        flags |= INTERNET_FLAG_NO_COOKIES | INTERNET_FLAG_NO_AUTH | INTERNET_FLAG_NO_UI;
        PHTTP_WI_SETOPTION(hInet, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
        PHTTP_WI_SETOPTION(hInet, INTERNET_OPTION_SEND_TIMEOUT, &timeout, sizeof(timeout));
        PHTTP_WI_SETOPTION(hInet, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
    }
    hReq = PHTTP_WI_OPENREQUEST(hConn, wmethod, wpath, NULL, NULL, NULL, flags, 0);
    if (hReq == NULL) {
        resp_set_error(resp, "HttpOpenRequest failed");
        phttp_observer_note_failure(observer, "WININET");
        goto wdone;
    }

    if (headers != NULL) {
        int i;
        for (i = 0; headers[i] != NULL; i++) {
            WCHAR wh[512];
            int wlen;
            if (jar) {
                WCHAR* wh;
                int added;
                unsigned int capacity = (unsigned int)strlen(headers[i]) + 1;
                if (capacity > PHTTP_COOKIE_HEADER_CAPACITY + 8) {
                    resp_set_error(resp, "request header too large"); goto wdone;
                }
                wh = (WCHAR*)HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(WCHAR));
                if (!wh) { resp_set_error(resp, "header allocation failed"); goto wdone; }
                wlen = MultiByteToWideChar(CP_UTF8, 0, headers[i], -1, wh, capacity);
                added = wlen > 0 && PHTTP_WI_ADDHEADERS(hReq, wh, (DWORD)-1,
                        HTTP_ADDREQ_FLAG_ADD | HTTP_ADDREQ_FLAG_REPLACE);
                HeapFree(GetProcessHeap(), 0, wh);
                if (!added) {
                    resp_set_error(resp, "invalid request header");
                    phttp_observer_note_failure(observer, "INVALID_ARGUMENT");
                    goto wdone;
                }
                continue;
            }
            wlen = MultiByteToWideChar(CP_UTF8, 0, headers[i], -1, wh, 512);
            if (wlen <= 0 || !PHTTP_WI_ADDHEADERS(hReq, wh, (DWORD)-1,
                    HTTP_ADDREQ_FLAG_ADD | HTTP_ADDREQ_FLAG_REPLACE)) {
                resp_set_error(resp, "invalid request header");
                phttp_observer_note_failure(observer, "INVALID_ARGUMENT");
                goto wdone;
            }
        }
    }

    phttp_observer_emit(observer, PHTTP_PHASE_SENDING_REQUEST, -1, -1, 0);
    if (!PHTTP_WI_SENDREQUEST(hReq, NULL, 0, (LPVOID)body,
                              (DWORD)(body != NULL ? body_len : 0))) {
        char eb[160];
        _snprintf(eb, sizeof(eb) - 1, "%s:%d (http): HttpSendRequest err=%lu",
                  host, port, (unsigned long)GetLastError());
        eb[sizeof(eb) - 1] = '\0';
        resp_set_error(resp, eb);
        phttp_observer_note_failure(observer, "WININET");
        goto wdone;
    }

    /* The WinInet send call may have waited for the first response bytes;
     * expose that provider boundary explicitly rather than inventing a
     * finer-grained socket event. */
    phttp_observer_emit(observer, PHTTP_PHASE_WAITING_RESPONSE, -1, -1,
                        PHTTP_OBSERVER_FLAG_PHASE_MERGED);
    phttp_observer_emit(observer, PHTTP_PHASE_RECEIVING_HEADERS, -1, -1, 0);
    code = 0;
    sz = sizeof(code);
    if (!PHTTP_WI_QUERYINFO(hReq,
            HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
            &code, &sz, NULL)) {
        resp_set_error(resp, "HttpQueryInfo status failed");
        phttp_observer_note_failure(observer, "HTTP_HEADERS");
        goto wdone;
    }
    *out_status = (int)code;
    if (observer != NULL) {
        observer->status_code = (int)code;
    }

    {
        WCHAR wloc[1024];
        DWORD lsz = sizeof(wloc);
        if (PHTTP_WI_QUERYINFO(hReq, HTTP_QUERY_LOCATION, wloc, &lsz, NULL)) {
            WideCharToMultiByte(CP_UTF8, 0, wloc, -1, out_loc, loc_cap,
                                NULL, NULL);
            out_loc[loc_cap - 1] = '\0';
        }
    }

    if (jar && code >= 200) {
        WCHAR* wide_cookie = (WCHAR*)HeapAlloc(GetProcessHeap(), 0, 4097 * sizeof(WCHAR));
        char* cookie = (char*)HeapAlloc(GetProcessHeap(), 0, 4097);
        DWORD index = 0, length;
        unsigned int count;
        if (!wide_cookie || !cookie) {
            if (wide_cookie) HeapFree(GetProcessHeap(), 0, wide_cookie);
            if (cookie) HeapFree(GetProcessHeap(), 0, cookie);
            resp_set_error(resp, "cookie header allocation failed"); goto wdone;
        }
        for (count = 0; count < 64; ++count) {
            int bytes;
            length = 4097 * sizeof(WCHAR);
            if (!PHTTP_WI_QUERYINFO(hReq, HTTP_QUERY_SET_COOKIE, wide_cookie, &length, &index)) break;
            if (length >= 4097 * sizeof(WCHAR) || length % sizeof(WCHAR)) continue;
            wide_cookie[length / sizeof(WCHAR)] = 0;
            bytes = WideCharToMultiByte(CP_UTF8, 0, wide_cookie, -1, cookie, 4097, NULL, NULL);
            if (bytes > 1) PHttp_CookieJarSet(jar, cookie_context, cookie, (unsigned int)bytes - 1);
        }
        HeapFree(GetProcessHeap(), 0, wide_cookie);
        HeapFree(GetProcessHeap(), 0, cookie);
    }
    if (out_cache_policy != NULL) {
        memset(out_cache_policy, 0, sizeof(*out_cache_policy));
        if (code == 200) {
            wininet_read_cache_policy(hReq, cookie_sent, jar, out_cache_policy);
        }
    }
    content_length = 0;
    sz = sizeof(content_length);
    total = -1;
    if (PHTTP_WI_QUERYINFO(hReq,
            HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER,
            &content_length, &sz, NULL)) {
        total = (content_length <= 0x7fffffffUL) ?
                (int)content_length : -1;
    }
    if (total > MAX_RESP_BODY) {
        *out_status = 0;
        resp_set_error(resp, "response body too large");
        phttp_observer_note_failure(observer, "BODY_LIMIT");
        goto wdone;
    }
    phttp_observer_emit(observer, PHTTP_PHASE_RECEIVING_BODY, 0, total, 0);
    report_progress(progress, user_data, 0, total);

    {
        char  tmp[2048];
        DWORD got;
        for (;;) {
            if (!PHTTP_WI_READFILE(hReq, tmp, sizeof(tmp), &got)) {
                *out_status = 0;
                resp_set_error(resp, "response body read failed");
                phttp_observer_note_failure(observer, "HTTP_BODY");
                goto wdone;
            }
            if (got == 0) {
                break;
            }
            {
                int append_result = phttp_body_append(outbody, tmp,
                        (size_t)got);
                if (append_result != PHTTP_BODY_OK) {
                    *out_status = 0;
                    resp_set_error(resp, append_result ==
                            PHTTP_BODY_TOO_LARGE ?
                            "response body too large" :
                            "response body allocation failed");
                    phttp_observer_note_failure(observer,
                            append_result == PHTTP_BODY_TOO_LARGE ?
                            "BODY_LIMIT" : "MEMORY");
                    goto wdone;
                }
            }
            phttp_observer_emit(observer, PHTTP_PHASE_RECEIVING_BODY,
                                (int)outbody->len, total, 0);
            report_progress(progress, user_data, (int)outbody->len, total);
        }
    }

    if (total >= 0 && outbody->len != (size_t)total) {
        *out_status = 0;
        resp_set_error(resp, "response body truncated");
        phttp_observer_note_failure(observer, "HTTP_BODY");
        goto wdone;
    }

    rc = 0;

wdone:
    if (hReq != NULL) {
        PHTTP_WI_CLOSE(hReq);
    }
    if (hConn != NULL) {
        PHTTP_WI_CLOSE(hConn);
    }
    if (hInet != NULL) {
        PHTTP_WI_CLOSE(hInet);
    }
    return rc;
}

/* ---- worker ------------------------------------------------------ */

typedef struct phttp_req_scratch {
    char cur_url[2048];
    char cur_host[256];
    char cur_path[1024];
    char location[1024];
    char next_url[2048];
    char read_tmp[8192];
    char cookie_header[PHTTP_COOKIE_HEADER_CAPACITY + 8];
    const char* cookie_headers[34];
} phttp_req_scratch;

static int phttp_cookie_same_site(const char* before, const char* after)
{
    char a[256], b[256], path[1024];
    int ap, bp, as, bs;
    if (phttp_parse_resolved_url(before, a, sizeof(a), path, sizeof(path), &ap, &as) ||
            phttp_parse_resolved_url(after, b, sizeof(b), path, sizeof(path), &bp, &bs)) return 0;
    return strlen(a) == strlen(b) && ci_memcmp(a, b, strlen(a)) == 0 && as == bs;
}

static int phttp_cookie_redirect_headers(const char** headers, const char* before, const char* after)
{
    char a[256], b[256], path[1024];
    int ap, bp, as, bs;
    if (!phttp_headers_have(headers, "Authorization")) return 1;
    if (phttp_parse_resolved_url(before, a, sizeof(a), path, sizeof(path), &ap, &as) ||
            phttp_parse_resolved_url(after, b, sizeof(b), path, sizeof(path), &bp, &bs)) return 0;
    return !strcmp(a, b) && ap == bp && as == bs;
}

static PHttpResponse* http_request_url(const char* method, const char* url,
                                       const char** headers,
                                       const char* body, int body_len,
                                       PHttpProgressCallback progress,
                                       void* user_data,
                                       const PHttpObserver* observer_config,
                                       PHttpCookieJarHandle jar, const PHttpCookieContext* cookie_context)
{
    PHttpResponse* resp;
    phttp_observer_state observer;
    phttp_req_scratch* scratch;
    HANDLE         conn;
    char*          request;
    bytebuf        recvbuf;
    bytebuf        bodybuf;
    int            body_start;
    int            req_len;
    int            wrote;
    int            cl;
    int            redirects;
    int            follow;
    unsigned int   cookie_taint = cookie_context ? cookie_context->redirect_cross_site : 0;
    BOOL           request_insecure = jar ? FALSE : g_insecure;

    scratch = NULL;
    conn = NULL;
    request = NULL;
    recvbuf.data = NULL;
    bodybuf.data = NULL;
    redirects = 0;
    follow = (method != NULL && strcmp(method, "GET") == 0) ? 1 : 0;
    if (!phttp_observer_init(&observer, observer_config)) {
        resp = resp_new();
        if (resp == NULL) {
            return NULL;
        }
        resp_set_error(resp, "invalid HTTP observer");
        return resp;
    }
    resp = resp_new();
    if (resp == NULL) {
        phttp_observer_note_failure(&observer, "MEMORY");
        phttp_observer_terminal(&observer, 1, "response allocation failed");
        return NULL;
    }

    if (!g_initialized) {
        resp_set_error(resp, "PHttp_Init not called");
        phttp_observer_note_failure(&observer, "NOT_INITIALIZED");
        phttp_observer_terminal(&observer, 1, resp->error_msg);
        return resp;
    }
    if (method == NULL || url == NULL) {
        resp_set_error(resp, "invalid arguments");
        phttp_observer_note_failure(&observer, "INVALID_ARGUMENT");
        phttp_observer_terminal(&observer, 1, resp->error_msg);
        return resp;
    }
    if (body != NULL && body_len < 0) {
        body_len = (int)strlen(body);
    }
    scratch = (phttp_req_scratch*)HeapAlloc(GetProcessHeap(), 0,
            sizeof(phttp_req_scratch));
    if (scratch == NULL) {
        resp_set_error(resp, "OOM request scratch");
        phttp_observer_note_failure(&observer, "MEMORY");
        phttp_observer_terminal(&observer, 1, resp->error_msg);
        return resp;
    }
    if (phttp_resolve_url_text(NULL, url, scratch->cur_url,
            sizeof(scratch->cur_url)) != 0) {
        HeapFree(GetProcessHeap(), 0, scratch);
        resp_set_error(resp, "invalid HTTP(S) URL");
        phttp_observer_note_failure(&observer, "INVALID_URL");
        phttp_observer_terminal(&observer, 1, resp->error_msg);
        return resp;
    }
    resp_set_final_url(resp, scratch->cur_url);
    if (bb_init(&bodybuf) != 0) {
        HeapFree(GetProcessHeap(), 0, scratch);
        resp_set_error(resp, "OOM body buffer");
        phttp_observer_note_failure(&observer, "MEMORY");
        phttp_observer_terminal(&observer, 1, resp->error_msg);
        return resp;
    }

    for (;;) {
        const char* loc;
        size_t      loclen;
        int         cur_port;
        int         cur_scheme;
        int         status;
        PTlsConnectObserver tls_observer;
        const PTlsConnectObserver* tls_observer_ptr;
        const char** hop_headers = headers;
        PHttpCookieContext hop_cookie;
        phttp_cache_policy hop_cache_policy;
        int hi, cookie_rc, cookie_sent;

        scratch->cur_host[0] = '\0';
        scratch->cur_path[0] = '\0';
        scratch->location[0] = '\0';
        scratch->next_url[0] = '\0';
        loc = NULL;
        loclen = 0;
        if (phttp_parse_resolved_url(scratch->cur_url, scratch->cur_host, sizeof(scratch->cur_host),
                scratch->cur_path, sizeof(scratch->cur_path), &cur_port, &cur_scheme) != 0) {
            resp_set_error(resp, "invalid resolved URL");
            phttp_observer_note_failure(&observer, "INVALID_URL");
            goto done;
        }
        if (jar) {
            hop_cookie = *cookie_context; hop_cookie.url = scratch->cur_url;
            hop_cookie.redirect_cross_site = cookie_taint;
            hop_cookie.safe_method = strcmp(method, "GET") == 0;
            strcpy(scratch->cookie_header, "Cookie: ");
            cookie_rc = PHttp_CookieJarGet(jar, &hop_cookie, scratch->cookie_header + 8,
                    PHTTP_COOKIE_HEADER_CAPACITY);
            if (cookie_rc != PHTTP_COOKIE_OK) {
                resp_set_error(resp, "cookie selection failed");
                phttp_observer_note_failure(&observer, "COOKIE_LIMIT");
                goto done;
            }
            for (hi = 0; headers && headers[hi]; ++hi) scratch->cookie_headers[hi] = headers[hi];
            if (scratch->cookie_header[8]) scratch->cookie_headers[hi++] = scratch->cookie_header;
            scratch->cookie_headers[hi] = NULL; hop_headers = scratch->cookie_headers;
        }
        resp_set_final_url(resp, scratch->cur_url);
        phttp_observer_set_target(&observer, cur_scheme, scratch->cur_host, cur_port,
                                  redirects);
        cookie_sent = (jar && scratch->cookie_header[8] != '\0') ||
                phttp_headers_have(headers, "Cookie");
        if (redirects == 0) {
            if (strcmp(method, "GET") != 0) {
                phttp_cache_invalidate_url(scratch->cur_url);
            } else if (phttp_cache_request_allows_lookup(headers)) {
                char* cached_body = NULL;
                int cached_len = 0;
                if (phttp_cache_lookup(scratch->cur_url, request_insecure,
                        jar, cookie_sent, &cached_body, &cached_len)) {
                    resp->status_code = 200;
                    observer.status_code = 200;
                    resp->body = cached_body;
                    resp->body_len = cached_len;
                    phttp_observer_emit(&observer, PHTTP_PHASE_RECEIVING_BODY,
                            cached_len, cached_len, 0);
                    report_progress(progress, user_data, cached_len, cached_len);
                    goto done;
                }
            }
        }
        tls_observer_ptr = NULL;
        if (observer.callback != NULL) {
            memset(&tls_observer, 0, sizeof(tls_observer));
            tls_observer.size = sizeof(tls_observer);
            tls_observer.version = PTLS_CONNECT_OBSERVER_VERSION;
            tls_observer.callback = phttp_tls_observer_callback;
            tls_observer.user_data = &observer;
            tls_observer_ptr = &tls_observer;
        }

        if (cur_scheme == PHTTP_SCHEME_HTTP) {
            memset(&hop_cache_policy, 0, sizeof(hop_cache_policy));
            if (wininet_fetch(method, scratch->cur_host, cur_port, scratch->cur_path,
                    hop_headers, body, body_len, &status, scratch->location,
                    sizeof(scratch->location), &bodybuf, resp, progress,
                    user_data, &observer, jar, jar ? &hop_cookie : NULL,
                    cookie_sent,
                    (redirects == 0 && strcmp(method, "GET") == 0) ?
                    &hop_cache_policy : NULL) != 0) {
                goto done;
            }
            resp->status_code = status;
            observer.status_code = status;
            if (redirects == 0 && status == 200 && strcmp(method, "GET") == 0 &&
                    hop_cache_policy.cacheable &&
                    phttp_cache_request_allows_lookup(headers)) {
                phttp_cache_store(scratch->cur_url, request_insecure, jar,
                        &hop_cache_policy, bodybuf.data, (int)bodybuf.len);
            }
            if ((follow || (jar && status == 303)) && is_redirect_code(status) &&
                    redirects < MAX_REDIRECTS && scratch->location[0] != '\0' &&
                    resolve_redirect_url(scratch->location, strlen(scratch->location), scratch->cur_url,
                    scratch->next_url, sizeof(scratch->next_url))) {
                phttp_observer_emit(&observer, PHTTP_PHASE_REDIRECTING,
                                    -1, -1, 0);
                if (!phttp_redirect_allowed(cur_scheme, scratch->next_url)) {
                    resp_set_error(resp, "HTTPS redirect to HTTP rejected");
                    phttp_observer_note_failure(&observer, "REDIRECT_POLICY");
                    break;
                }
                if (jar && !phttp_cookie_redirect_headers(headers, scratch->cur_url, scratch->next_url)) {
                    resp_set_error(resp, "credential redirect rejected"); goto done;
                }
                if (jar && status == 303) { method = "GET"; body = NULL; body_len = 0; follow = 1; }
                if (jar && !phttp_cookie_same_site(scratch->cur_url, scratch->next_url)) cookie_taint = 1;
                redirects++;
                cstrcpy(scratch->cur_url, sizeof(scratch->cur_url), scratch->next_url);
                bb_free(&bodybuf);
                if (bb_init(&bodybuf) != 0) {
                    resp_set_error(resp, "OOM body buffer");
                    phttp_observer_note_failure(&observer, "MEMORY");
                    goto done;
                }
                continue;
            }
            break;   /* final response; WinInet already read the body */
        }

        /* ---- TLS https:// via mbedTLS ---- */
        {
            int  attempt;
            int  can_take_pool;
            int  from_pool;
            int  can_keep_alive;
            int  chunk_clean_eof;
            BOOL resp_gzip;
            BOOL caller_set_conn;

            caller_set_conn = phttp_headers_have(headers, "Connection");
            can_take_pool = (follow && observer.callback == NULL &&
                    !caller_set_conn) ? 1 : 0;
            can_keep_alive = 0;
            chunk_clean_eof = 0;
            resp_gzip = FALSE;

            request = build_request(method, scratch->cur_host, scratch->cur_path, hop_headers,
                                    body, body_len);
            if (request == NULL) {
                resp_set_error(resp, "OOM building request");
                phttp_observer_note_failure(&observer, "MEMORY");
                goto done;
            }
            req_len = (int)strlen(request);

            for (attempt = 0; attempt < 2; attempt++) {
                from_pool = 0;
                if (attempt == 0 && can_take_pool) {
                    conn = phttp_pool_take(scratch->cur_host, cur_port, request_insecure);
                    if (conn != NULL) {
                        from_pool = 1;
                    }
                }
                if (conn == NULL) {
                    conn = request_insecure ? PTls_ConnectEx(scratch->cur_host, cur_port,
                                                        tls_observer_ptr)
                                      : PTls_ConnectVerifiedEx(scratch->cur_host,
                                                        cur_port,
                                                        tls_observer_ptr);
                }
                if (conn == NULL) {
                    char eb[320];
                    _snprintf(eb, sizeof(eb) - 1, "%s:%d (hop %d): %s",
                              scratch->cur_host, cur_port, redirects, PTls_LastError());
                    eb[sizeof(eb) - 1] = '\0';
                    resp_set_error(resp, eb);
                    phttp_observer_note_failure(&observer, "TLS_CONNECT");
                    goto done;
                }
                phttp_observer_emit(&observer, PHTTP_PHASE_SENDING_REQUEST,
                                    -1, -1, 0);
                wrote = PTls_Write(conn, request, req_len);
                if (wrote != req_len) {
                    if (from_pool) {
                        PTls_Close(conn);
                        conn = NULL;
                        continue;
                    }
                    resp_set_error(resp, "PTls_Write incomplete");
                    phttp_observer_note_failure(&observer, "HTTP_WRITE");
                    goto done;
                }
                phttp_observer_emit(&observer, PHTTP_PHASE_WAITING_RESPONSE,
                                    -1, -1, 0);
                if (bb_init(&recvbuf) != 0) {
                    resp_set_error(resp, "OOM recv buffer");
                    phttp_observer_note_failure(&observer, "MEMORY");
                    goto done;
                }
                phttp_observer_emit(&observer, PHTTP_PHASE_RECEIVING_HEADERS,
                                    -1, -1, 0);
                body_start = read_until_headers(conn, &recvbuf,
                        scratch->read_tmp, 4096);
                if (body_start <= 0) {
                    if (from_pool && recvbuf.len == 0) {
                        bb_free(&recvbuf);
                        recvbuf.data = NULL;
                        PTls_Close(conn);
                        conn = NULL;
                        continue;
                    }
                    resp_set_error(resp, "header block read failed");
                    phttp_observer_note_failure(&observer, "HTTP_HEADERS");
                    goto done;
                }
                break;
            }

            status = parse_status(recvbuf.data, (size_t)body_start);
            resp->status_code = status;
            observer.status_code = status;
            phttp_observer_emit(&observer, PHTTP_PHASE_RECEIVING_HEADERS,
                                -1, -1, 0);

            if (jar && status >= 200)
                phttp_cookie_receive(jar, &hop_cookie, recvbuf.data, (unsigned int)body_start);
            /* Follow a 3xx Location (GET only) before reading the body. */
            if ((follow || (jar && status == 303)) && is_redirect_code(status) &&
                    redirects < MAX_REDIRECTS) {
                loc = find_header(recvbuf.data, (size_t)body_start,
                                  "Location", &loclen);
                if (loc != NULL && loclen > 0 &&
                        resolve_redirect_url(loc, loclen, scratch->cur_url, scratch->next_url,
                        sizeof(scratch->next_url))) {
                    phttp_observer_emit(&observer, PHTTP_PHASE_REDIRECTING,
                                        -1, -1, 0);
                    if (!phttp_redirect_allowed(cur_scheme, scratch->next_url)) {
                        resp_set_error(resp, "HTTPS redirect to HTTP rejected");
                        phttp_observer_note_failure(&observer, "REDIRECT_POLICY");
                        break;
                    }
                    if (jar && !phttp_cookie_redirect_headers(headers, scratch->cur_url, scratch->next_url)) {
                        resp_set_error(resp, "credential redirect rejected"); goto done;
                    }
                    if (jar && status == 303) {
                        method = "GET"; body = NULL; body_len = 0; follow = 1;
                    }
                    if (jar && !phttp_cookie_same_site(scratch->cur_url, scratch->next_url)) cookie_taint = 1;
                redirects++;
                    cstrcpy(scratch->cur_url, sizeof(scratch->cur_url), scratch->next_url);
                    HeapFree(GetProcessHeap(), 0, request);
                    request = NULL;
                    bb_free(&recvbuf);
                    recvbuf.data = NULL;
                    PTls_Close(conn);
                    conn = NULL;
                    continue;
                }
                /* No usable Location: return the 3xx response as-is. */
            }

            resp_gzip = phttp_is_gzip_encoding(recvbuf.data, (size_t)body_start);
            can_keep_alive = (!caller_set_conn &&
                    !phttp_connection_wants_close(recvbuf.data,
                            (size_t)body_start)) ? 1 : 0;

            /* Final TLS response: read the body into bodybuf. */
            if (is_chunked(recvbuf.data, (size_t)body_start)) {
                const char* prefix;
                int prefix_len;
                int chunk_result;

                prefix = recvbuf.data + body_start;
                prefix_len = (int)recvbuf.len - body_start;
                phttp_observer_emit(&observer, PHTTP_PHASE_RECEIVING_BODY,
                                    0, -1, 0);
                report_progress(progress, user_data, 0, -1);
                chunk_result = decode_chunked(conn, prefix, prefix_len,
                        &bodybuf,
                        resp_gzip ? NULL : progress,
                        resp_gzip ? NULL : user_data,
                        resp_gzip ? NULL : &observer,
                        can_keep_alive ? &chunk_clean_eof : NULL,
                        scratch->read_tmp, (int)sizeof(scratch->read_tmp));
                if (chunk_result != PHTTP_BODY_OK) {
                    resp_set_body_result(resp, chunk_result);
                    phttp_observer_note_failure(&observer,
                            chunk_result == PHTTP_BODY_TOO_LARGE ?
                            "BODY_LIMIT" :
                            chunk_result == PHTTP_BODY_NO_MEMORY ?
                            "MEMORY" : "HTTP_BODY");
                    goto done;
                }
                if (!chunk_clean_eof) {
                    can_keep_alive = 0;
                }
            } else {
                size_t prefix_len;
                int append_result;
                int progress_total;

                cl = parse_content_length(recvbuf.data, (size_t)body_start);
                if (cl > MAX_RESP_BODY) {
                    resp_set_body_result(resp, PHTTP_BODY_TOO_LARGE);
                    phttp_observer_note_failure(&observer, "BODY_LIMIT");
                    goto done;
                }
                if (cl > 0) {
                    (void)bb_reserve(&bodybuf, (size_t)cl);
                }
                progress_total = resp_gzip ? -1 : cl;
                phttp_observer_emit(&observer, PHTTP_PHASE_RECEIVING_BODY,
                                    0, progress_total, 0);
                report_progress(progress, user_data, 0, progress_total);
                prefix_len = 0;
                if (recvbuf.len > (size_t)body_start) {
                    prefix_len = recvbuf.len - (size_t)body_start;
                    if (cl >= 0 && prefix_len > (size_t)cl) {
                        can_keep_alive = 0;
                        prefix_len = (size_t)cl;
                    }
                    append_result = phttp_body_append(&bodybuf,
                            recvbuf.data + body_start, prefix_len);
                    if (append_result != PHTTP_BODY_OK) {
                        resp_set_body_result(resp, append_result);
                        phttp_observer_note_failure(&observer,
                                append_result == PHTTP_BODY_TOO_LARGE ?
                                "BODY_LIMIT" : "MEMORY");
                        goto done;
                    }
                    if (!resp_gzip) {
                        phttp_observer_emit(&observer,
                                            PHTTP_PHASE_RECEIVING_BODY,
                                            (int)bodybuf.len, cl, 0);
                        report_progress(progress, user_data,
                                (int)bodybuf.len, cl);
                    }
                }
                if (cl >= 0) {
                    int  remaining;
                    int  got;
                    int  want;

                    remaining = cl - (int)bodybuf.len;
                    while (remaining > 0) {
                        if (bodybuf.cap >= bodybuf.len + (size_t)remaining + 1) {
                            want = remaining < 16384 ? remaining : 16384;
                            got = PTls_Read(conn, bodybuf.data + bodybuf.len,
                                    want);
                            if (got < 0) {
                                resp_set_body_result(resp,
                                        PHTTP_BODY_READ_ERROR);
                                phttp_observer_note_failure(&observer,
                                        "HTTP_BODY");
                                goto done;
                            }
                            if (got == 0) {
                                resp_set_error(resp, "response body truncated");
                                resp->status_code = 0;
                                phttp_observer_note_failure(&observer,
                                        "HTTP_BODY");
                                goto done;
                            }
                            bodybuf.len += (size_t)got;
                            bodybuf.data[bodybuf.len] = '\0';
                        } else {
                            want = remaining < (int)sizeof(scratch->read_tmp)
                                   ? remaining : (int)sizeof(scratch->read_tmp);
                            got = PTls_Read(conn, scratch->read_tmp, want);
                            if (got < 0) {
                                resp_set_body_result(resp,
                                        PHTTP_BODY_READ_ERROR);
                                phttp_observer_note_failure(&observer,
                                        "HTTP_BODY");
                                goto done;
                            }
                            if (got == 0) {
                                resp_set_error(resp, "response body truncated");
                                resp->status_code = 0;
                                phttp_observer_note_failure(&observer,
                                        "HTTP_BODY");
                                goto done;
                            }
                            append_result = phttp_body_append(&bodybuf,
                                    scratch->read_tmp, (size_t)got);
                            if (append_result != PHTTP_BODY_OK) {
                                resp_set_body_result(resp, append_result);
                                phttp_observer_note_failure(&observer,
                                        append_result == PHTTP_BODY_TOO_LARGE ?
                                        "BODY_LIMIT" : "MEMORY");
                                goto done;
                            }
                        }
                        remaining -= got;
                        if (!resp_gzip) {
                            phttp_observer_emit(&observer,
                                                PHTTP_PHASE_RECEIVING_BODY,
                                                (int)bodybuf.len, cl, 0);
                            report_progress(progress, user_data,
                                    (int)bodybuf.len, cl);
                        }
                    }
                } else {
                    int  got;

                    can_keep_alive = 0;
                    while (1) {
                        got = PTls_Read(conn, scratch->read_tmp,
                                (int)sizeof(scratch->read_tmp));
                        if (got < 0) {
                            resp_set_body_result(resp, PHTTP_BODY_READ_ERROR);
                            phttp_observer_note_failure(&observer, "HTTP_BODY");
                            goto done;
                        }
                        if (got == 0) {
                            break;
                        }
                        append_result = phttp_body_append(&bodybuf,
                                scratch->read_tmp, (size_t)got);
                        if (append_result != PHTTP_BODY_OK) {
                            resp_set_body_result(resp, append_result);
                            phttp_observer_note_failure(&observer,
                                    append_result == PHTTP_BODY_TOO_LARGE ?
                                    "BODY_LIMIT" : "MEMORY");
                            goto done;
                        }
                        if (!resp_gzip) {
                            phttp_observer_emit(&observer,
                                                PHTTP_PHASE_RECEIVING_BODY,
                                                (int)bodybuf.len, -1, 0);
                            report_progress(progress, user_data,
                                    (int)bodybuf.len, -1);
                        }
                    }
                }
            }

            if (resp_gzip) {
                if (bodybuf.len > 0) {
                    bytebuf decoded;
                    int     gunzip_rc;

                    if (bb_init(&decoded) != 0) {
                        resp_set_body_result(resp, PHTTP_BODY_NO_MEMORY);
                        phttp_observer_note_failure(&observer, "MEMORY");
                        goto done;
                    }
                    gunzip_rc = phttp_gunzip_bounded(
                            (const unsigned char*)bodybuf.data,
                            bodybuf.len, &decoded, MAX_RESP_BODY);
                    if (gunzip_rc != PHTTP_BODY_OK) {
                        bb_free(&decoded);
                        resp_set_body_result(resp, gunzip_rc);
                        phttp_observer_note_failure(&observer,
                                gunzip_rc == PHTTP_BODY_TOO_LARGE ?
                                "BODY_LIMIT" :
                                gunzip_rc == PHTTP_BODY_NO_MEMORY ?
                                "MEMORY" : "HTTP_BODY");
                        goto done;
                    }
                    bb_free(&bodybuf);
                    bodybuf = decoded;
                }
                phttp_observer_emit(&observer, PHTTP_PHASE_RECEIVING_BODY,
                                    (int)bodybuf.len, -1, 0);
                report_progress(progress, user_data, (int)bodybuf.len, -1);
            }

            if (conn != NULL && can_keep_alive &&
                    resp->status_code > 0 && resp->error_msg[0] == '\0') {
                phttp_pool_put(scratch->cur_host, cur_port, request_insecure, conn);
                conn = NULL;
            }
            if (redirects == 0 && status == 200 && strcmp(method, "GET") == 0 &&
                    resp->error_msg[0] == '\0' &&
                    phttp_cache_request_allows_lookup(headers)) {
                phttp_cache_parse_raw_headers(recvbuf.data, (size_t)body_start,
                        cookie_sent, jar, &hop_cache_policy);
                if (hop_cache_policy.cacheable) {
                    phttp_cache_store(scratch->cur_url, request_insecure, jar,
                            &hop_cache_policy, bodybuf.data, (int)bodybuf.len);
                }
            }
        }
        break;   /* final TLS response complete */
    }

    /* transfer body ownership into response */
    resp->body = bodybuf.data;
    resp->body_len = (int)bodybuf.len;
    bodybuf.data = NULL;

done:
    phttp_observer_terminal(&observer,
            resp->error_msg[0] != '\0' || resp->status_code == 0,
            resp->error_msg);
    if (request != NULL) {
        HeapFree(GetProcessHeap(), 0, request);
    }
    if (recvbuf.data != NULL) {
        bb_free(&recvbuf);
    }
    if (bodybuf.data != NULL) {
        bb_free(&bodybuf);
    }
    if (conn != NULL) {
        PTls_Close(conn);
    }
    if (scratch != NULL) {
        HeapFree(GetProcessHeap(), 0, scratch);
    }
    return resp;
}

/* Legacy host/port entry point.  It retains the historical port mapping;
 * callers that need an explicit non-default plaintext port should use the
 * URL-aware entry point so the scheme cannot be lost. */
static PHttpResponse* http_request(const char* method, const char* host,
                                   int port, const char* path,
                                   const char** headers,
                                   const char* body, int body_len,
                                   PHttpProgressCallback progress,
                                   void* user_data,
                                   const PHttpObserver* observer)
{
    char url[2048];
    int scheme;
    PHttpResponse* resp;

    if (port == 0) {
        port = 443;
    }
    scheme = port == 80 ? PHTTP_SCHEME_HTTP : PHTTP_SCHEME_HTTPS;
    if (phttp_document_url(scheme, host, port, path, url,
            sizeof(url)) != 0) {
        phttp_observer_state observer_state;
        resp = resp_new();
        if (resp != NULL) {
            resp_set_error(resp, "invalid host/port/path");
            if (phttp_observer_init(&observer_state, observer)) {
                phttp_observer_note_failure(&observer_state,
                        "INVALID_ARGUMENT");
                phttp_observer_terminal(&observer_state, 1,
                        resp->error_msg);
            }
        }
        return resp;
    }
    return http_request_url(method, url, headers, body, body_len,
            progress, user_data, observer, NULL, NULL);
}

/* ------------------------------------------------------------------- */
/* Public API                                                           */
/* ------------------------------------------------------------------- */

PHTTP_API PHttpResponse* PHttp_Get(const char* host, int port,
                                   const char* path,
                                   const char** headers)
{
    return PHttp_GetEx(host, port, path, headers, NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_GetEx(const char* host, int port,
                                     const char* path,
                                     const char** headers,
                                     PHttpProgressCallback progress,
                                     void* user_data)
{
    return http_request("GET", host, port, path, headers, NULL, 0,
                        progress, user_data, NULL);
}

PHTTP_API PHttpResponse* PHttp_GetEx2(const char* host, int port,
                                      const char* path,
                                      const char** headers,
                                      PHttpProgressCallback progress,
                                      void* user_data,
                                      const PHttpObserver* observer)
{
    return http_request("GET", host, port, path, headers, NULL, 0,
                        progress, user_data, observer);
}

PHTTP_API PHttpResponse* PHttp_GetUrl(const char* url,
                                      const char** headers)
{
    return PHttp_GetUrlEx(url, headers, NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_GetUrlEx(const char* url,
                                        const char** headers,
                                        PHttpProgressCallback progress,
                                        void* user_data)
{
    return http_request_url("GET", url, headers, NULL, 0,
            progress, user_data, NULL, NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_GetUrlEx2(const char* url,
                                         const char** headers,
                                         PHttpProgressCallback progress,
                                         void* user_data,
                                         const PHttpObserver* observer)
{
    return http_request_url("GET", url, headers, NULL, 0,
            progress, user_data, observer, NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_Post(const char* host, int port,
                                    const char* path,
                                    const char** headers,
                                    const char* body, int body_len)
{
    return PHttp_PostEx(host, port, path, headers, body, body_len,
                        NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_PostEx(const char* host, int port,
                                      const char* path,
                                      const char** headers,
                                      const char* body, int body_len,
                                      PHttpProgressCallback progress,
                                      void* user_data)
{
    return http_request("POST", host, port, path, headers, body, body_len,
                        progress, user_data, NULL);
}

PHTTP_API PHttpResponse* PHttp_PostEx2(const char* host, int port,
                                       const char* path,
                                       const char** headers,
                                       const char* body, int body_len,
                                       PHttpProgressCallback progress,
                                       void* user_data,
                                       const PHttpObserver* observer)
{
    return http_request("POST", host, port, path, headers, body, body_len,
                        progress, user_data, observer);
}

PHTTP_API PHttpResponse* PHttp_PostUrl(const char* url,
                                       const char** headers,
                                       const char* body, int body_len)
{
    return PHttp_PostUrlEx(url, headers, body, body_len, NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_PostUrlEx(const char* url,
                                         const char** headers,
                                         const char* body, int body_len,
                                         PHttpProgressCallback progress,
                                         void* user_data)
{
    return http_request_url("POST", url, headers, body, body_len,
            progress, user_data, NULL, NULL, NULL);
}

PHTTP_API PHttpResponse* PHttp_PostUrlEx2(const char* url,
                                          const char** headers,
                                          const char* body, int body_len,
                                          PHttpProgressCallback progress,
                                          void* user_data,
                                          const PHttpObserver* observer)
{
    return http_request_url("POST", url, headers, body, body_len,
            progress, user_data, observer, NULL, NULL);
}

int phttp_stream_url_parts(const char* url, char* host, char* path,
        int* port, int* scheme)
{
    return phttp_parse_resolved_url(url, host, 256, path, 1024, port, scheme);
}
int phttp_stream_initialized(void) { return g_initialized != FALSE; }

PHTTP_API int PHttp_ResponseGetFinalUrl(const PHttpResponse* response,
                                        char* out_url,
                                        int out_url_capacity)
{
    const phttp_response_private* private_response;
    size_t length;

    if (out_url == NULL || out_url_capacity <= 1) {
        return 1;
    }
    out_url[0] = '\0';
    if (response == NULL) {
        return 1;
    }
    private_response = (const phttp_response_private*)response;
    if (private_response->final_url[0] == '\0') {
        return 1;
    }
    length = strlen(private_response->final_url);
    if (length >= (size_t)out_url_capacity) {
        return 1;
    }
    memcpy(out_url, private_response->final_url, length + 1);
    return 0;
}

PHTTP_API void PHttp_FreeResponse(PHttpResponse* resp)
{
    if (resp == NULL) {
        return;
    }
    if (resp->body != NULL) {
        phttp_buf_free(resp->body);
    }
    HeapFree(GetProcessHeap(), 0, resp_private(resp));
}


static int phttp_session_headers_valid(const char** headers)
{
    unsigned int count, bytes, total = 0;
    if (!headers) return 1;
    for (count = 0; count < 32 && headers[count]; ++count) {
        const char* h = headers[count];
        const char* cursor = h;
        if (!*cursor) return 0;
        while (*cursor && *cursor != ':') {
            if ((unsigned char)*cursor <= 32 || (unsigned char)*cursor >= 127 ||
                    strchr("()<>@,;\\\"/[]?={}", *cursor)) return 0;
            ++cursor;
        }
        if (cursor == h || *cursor != ':') return 0;
        bytes = (unsigned int)strlen(h);
        if (bytes > 400 || total + bytes > 8192 || !strchr(h, ':') ||
                strchr(h, '\r') || strchr(h, '\n')) return 0;
        total += bytes;
    }
    if (count == 32 && headers[count]) return 0;
    return !phttp_headers_have(headers, "Cookie") && !phttp_headers_have(headers, "Host") &&
        !phttp_headers_have(headers, "Connection") && !phttp_headers_have(headers, "Content-Length") &&
        !phttp_headers_have(headers, "Transfer-Encoding") && !phttp_headers_have(headers, "Proxy-Authorization");
}
static PHttpResponse* phttp_session_request(const char* method, PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, const char** headers, const char* body, int bytes,
        const PHttpObserver* observer)
{
    PHttpResponse* response;
    if (g_insecure || !context || context->script || context->safe_method != (unsigned int)(!strcmp(method, "GET")) ||
            !phttp_session_headers_valid(headers) || bytes < -1 || (!body && bytes > 0) ||
            phttp_cookie_request_pin(jar, 1) != PHTTP_COOKIE_OK) {
        response = resp_new();
        if (response) resp_set_error(response, "invalid cookie session request");
        return response;
    }
    response = http_request_url(method, context->url, headers, body, bytes,
            NULL, NULL, observer, jar, context);
    phttp_cookie_request_pin(jar, 0);
    return response;
}
PHTTP_API PHttpResponse* PHttp_GetSessionUrl(PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, const char** headers, const PHttpObserver* observer)
{
    return phttp_session_request("GET", jar, context, headers, NULL, 0, observer);
}
PHTTP_API PHttpResponse* PHttp_PostSessionUrl(PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, const char** headers,
        const char* body, int bytes, const PHttpObserver* observer)
{
    return phttp_session_request("POST", jar, context, headers, body, bytes, observer);
}
