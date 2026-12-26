/* Internal bounded in-memory HTTP GET response cache for positron_http.dll. */
#include "p_http_cache.h"
#include <string.h>

typedef struct phttp_cache_entry {
    int                  used;
    char*                url;
    char*                body;
    int                  body_len;
    int                  arena_start_page;
    int                  arena_page_count;
    BOOL                 insecure;
    int                  is_public;
    PHttpCookieJarHandle jar_scope;
    DWORD                stored_tick;
    DWORD                ttl_ms;
    DWORD                lru_stamp;
} phttp_cache_entry;

static CRITICAL_SECTION  g_cache_lock;
static BOOL              g_cache_lock_inited = FALSE;
static phttp_cache_entry g_cache[PHTTP_CACHE_SLOTS];
static size_t            g_cache_total_bytes = 0;
static DWORD             g_cache_lru_clock = 0;
static unsigned char*    g_arena_base = NULL;
static int               g_arena_attempted = 0;
static unsigned char     g_arena_bitmap[PHTTP_CACHE_ARENA_PAGES / 8];

static int pcache_arena_ensure_locked(void)
{
    if (g_arena_base != NULL) {
        return 1;
    }
    if (g_arena_attempted) {
        return 0;
    }
    g_arena_attempted = 1;
    g_arena_base = (unsigned char*)VirtualAlloc(NULL,
            (SIZE_T)PHTTP_CACHE_ARENA_PAGES * (SIZE_T)PHTTP_CACHE_ARENA_PAGE_BYTES,
            MEM_RESERVE, PAGE_NOACCESS);
    memset(g_arena_bitmap, 0, sizeof(g_arena_bitmap));
    return g_arena_base != NULL ? 1 : 0;
}

static unsigned char* pcache_arena_alloc_locked(int need_pages,
        int* out_start_page)
{
    int i;
    int run_start = -1;
    int run_len = 0;
    unsigned char* ptr;

    if (g_arena_base == NULL || need_pages <= 0 ||
            need_pages > PHTTP_CACHE_ARENA_PAGES) {
        return NULL;
    }
    for (i = 0; i < PHTTP_CACHE_ARENA_PAGES; i++) {
        if ((g_arena_bitmap[i >> 3] & (1U << (i & 7))) == 0) {
            if (run_len == 0) {
                run_start = i;
            }
            run_len++;
            if (run_len == need_pages) {
                break;
            }
        } else {
            run_len = 0;
            run_start = -1;
        }
    }
    if (run_len < need_pages || run_start < 0) {
        return NULL;
    }
    ptr = g_arena_base + (size_t)run_start * (size_t)PHTTP_CACHE_ARENA_PAGE_BYTES;
    if (VirtualAlloc(ptr,
            (size_t)need_pages * (size_t)PHTTP_CACHE_ARENA_PAGE_BYTES,
            MEM_COMMIT, PAGE_READWRITE) == NULL) {
        return NULL;
    }
    for (i = run_start; i < run_start + need_pages; i++) {
        g_arena_bitmap[i >> 3] |= (unsigned char)(1U << (i & 7));
    }
    *out_start_page = run_start;
    return ptr;
}

static void pcache_arena_free_locked(int start_page, int page_count)
{
    int i;
    unsigned char* ptr;

    if (g_arena_base == NULL || start_page < 0 || page_count <= 0 ||
            start_page + page_count > PHTTP_CACHE_ARENA_PAGES) {
        return;
    }
    for (i = start_page; i < start_page + page_count; i++) {
        g_arena_bitmap[i >> 3] &= (unsigned char)~(1U << (i & 7));
    }
    ptr = g_arena_base + (size_t)start_page * (size_t)PHTTP_CACHE_ARENA_PAGE_BYTES;
    VirtualFree(ptr, (size_t)page_count * (size_t)PHTTP_CACHE_ARENA_PAGE_BYTES,
            MEM_DECOMMIT);
}

static void pcache_arena_release_locked(void)
{
    if (g_arena_base != NULL) {
        VirtualFree(g_arena_base, 0, MEM_RELEASE);
        g_arena_base = NULL;
    }
    memset(g_arena_bitmap, 0, sizeof(g_arena_bitmap));
    g_arena_attempted = 0;
}

static int pcache_lower(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
    return c;
}

static int pcache_ci_eq(const char* a, size_t alen, const char* b)
{
    size_t i;
    size_t blen;
    blen = strlen(b);
    if (alen != blen) return 0;
    for (i = 0; i < alen; i++) {
        if (pcache_lower((unsigned char)a[i]) != pcache_lower((unsigned char)b[i])) {
            return 0;
        }
    }
    return 1;
}

static int pcache_has_token_ci(const char* list, const char* target)
{
    const char* p;
    const char* start;
    const char* end;
    if (list == NULL || target == NULL) return 0;
    p = list;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',') ++p;
        start = p;
        while (*p != '\0' && *p != ',') ++p;
        end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (end > start && pcache_ci_eq(start, (size_t)(end - start), target)) {
            return 1;
        }
    }
    return 0;
}

static void pcache_free_slot_locked(phttp_cache_entry* e)
{
    if (!e->used) return;
    if (e->arena_start_page >= 0 && e->arena_page_count > 0) {
        pcache_arena_free_locked(e->arena_start_page, e->arena_page_count);
    } else {
        if (e->url != NULL) HeapFree(GetProcessHeap(), 0, e->url);
        if (e->body != NULL) HeapFree(GetProcessHeap(), 0, e->body);
    }
    if (g_cache_total_bytes >= (size_t)e->body_len) {
        g_cache_total_bytes -= (size_t)e->body_len;
    } else {
        g_cache_total_bytes = 0;
    }
    memset(e, 0, sizeof(*e));
    e->arena_start_page = -1;
}

void phttp_cache_init(void)
{
    if (!g_cache_lock_inited) {
        InitializeCriticalSection(&g_cache_lock);
        g_cache_lock_inited = TRUE;
    }
}

void phttp_cache_release_arena(void)
{
    int i;
    if (!g_cache_lock_inited) return;
    EnterCriticalSection(&g_cache_lock);
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        pcache_free_slot_locked(&g_cache[i]);
    }
    g_cache_total_bytes = 0;
    pcache_arena_release_locked();
    LeaveCriticalSection(&g_cache_lock);
    phttp_buf_release_idle();
}

void phttp_cache_shutdown(void)
{
    phttp_cache_release_arena();
    if (g_cache_lock_inited) {
        DeleteCriticalSection(&g_cache_lock);
        g_cache_lock_inited = FALSE;
    }
}

void phttp_cache_clear_all(void)
{
    int i;
    if (!g_cache_lock_inited) return;
    EnterCriticalSection(&g_cache_lock);
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        pcache_free_slot_locked(&g_cache[i]);
    }
    g_cache_total_bytes = 0;
    LeaveCriticalSection(&g_cache_lock);
}

void phttp_cache_clear_jar(PHttpCookieJarHandle jar)
{
    int i;
    if (!g_cache_lock_inited || jar == NULL) return;
    EnterCriticalSection(&g_cache_lock);
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        if (g_cache[i].used && g_cache[i].jar_scope == jar) {
            pcache_free_slot_locked(&g_cache[i]);
        }
    }
    LeaveCriticalSection(&g_cache_lock);
}

void phttp_cache_invalidate_url(const char* url)
{
    int i;
    if (!g_cache_lock_inited || url == NULL) return;
    EnterCriticalSection(&g_cache_lock);
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        if (g_cache[i].used && g_cache[i].url != NULL &&
                strcmp(g_cache[i].url, url) == 0) {
            pcache_free_slot_locked(&g_cache[i]);
        }
    }
    LeaveCriticalSection(&g_cache_lock);
}

int phttp_cache_request_allows_lookup(const char** headers)
{
    int i;
    const char* colon;
    const char* val;
    if (headers == NULL) return 1;
    for (i = 0; headers[i] != NULL; i++) {
        colon = strchr(headers[i], ':');
        if (colon == NULL) continue;
        val = colon + 1;
        while (*val == ' ' || *val == '\t') ++val;
        if (pcache_ci_eq(headers[i], (size_t)(colon - headers[i]), "Authorization")) {
            return 0;
        }
        if (pcache_ci_eq(headers[i], (size_t)(colon - headers[i]), "Cache-Control")) {
            if (pcache_has_token_ci(val, "no-cache") ||
                    pcache_has_token_ci(val, "no-store") ||
                    pcache_has_token_ci(val, "max-age=0")) {
                return 0;
            }
        }
        if (pcache_ci_eq(headers[i], (size_t)(colon - headers[i]), "Pragma")) {
            if (pcache_has_token_ci(val, "no-cache")) {
                return 0;
            }
        }
    }
    return 1;
}

void phttp_cache_parse_headers(const char* cache_control, const char* vary,
        int has_set_cookie, int cookie_sent, PHttpCookieJarHandle jar,
        phttp_cache_policy* out_policy)
{
    const char* p;
    const char* start;
    const char* end;
    const char* eq;
    int has_public;
    int has_private;
    int has_max_age;
    unsigned long max_age_sec;

    memset(out_policy, 0, sizeof(*out_policy));
    if (has_set_cookie || cache_control == NULL || cache_control[0] == '\0') {
        return;
    }
    if (vary != NULL && vary[0] != '\0') {
        if (pcache_has_token_ci(vary, "*") ||
                pcache_has_token_ci(vary, "Cookie") ||
                pcache_has_token_ci(vary, "Authorization")) {
            return;
        }
    }
    has_public = 0;
    has_private = 0;
    has_max_age = 0;
    max_age_sec = 0;
    p = cache_control;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',') ++p;
        start = p;
        while (*p != '\0' && *p != ',') ++p;
        end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (end <= start) continue;
        eq = NULL;
        {
            const char* q;
            for (q = start; q < end; ++q) {
                if (*q == '=') { eq = q; break; }
            }
        }
        if (eq == NULL) {
            size_t len = (size_t)(end - start);
            if (pcache_ci_eq(start, len, "no-store") ||
                    pcache_ci_eq(start, len, "no-cache")) {
                return;
            }
            if (pcache_ci_eq(start, len, "public")) has_public = 1;
            else if (pcache_ci_eq(start, len, "private")) has_private = 1;
        } else {
            size_t klen = (size_t)(eq - start);
            const char* v = eq + 1;
            while (v < end && (*v == ' ' || *v == '\t' || *v == '\"')) ++v;
            while (end > v && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\"')) --end;
            if (pcache_ci_eq(start, klen, "max-age")) {
                unsigned long acc = 0;
                const char* d;
                if (v >= end) return;
                for (d = v; d < end; ++d) {
                    if (*d < '0' || *d > '9') return;
                    if (acc < 3600000UL) acc = acc * 10UL + (unsigned long)(*d - '0');
                }
                if (!has_max_age || acc < max_age_sec) {
                    max_age_sec = acc;
                }
                has_max_age = 1;
            }
        }
    }
    if (!has_max_age || max_age_sec == 0) return;
    if (has_private && jar == NULL) return;
    if (cookie_sent && !has_public && jar == NULL) return;
    out_policy->cacheable = 1;
    out_policy->is_public = has_public || (!has_private && !cookie_sent);
    out_policy->ttl_ms = (max_age_sec >= 3600UL) ?
            PHTTP_CACHE_MAX_TTL_MS : (DWORD)(max_age_sec * 1000UL);
}

static void pcache_append_hdr(char* dst, size_t dst_cap, const char* src, size_t len)
{
    size_t cur;
    cur = strlen(dst);
    if (cur > 0 && cur + 2 < dst_cap) {
        dst[cur++] = ',';
        dst[cur] = '\0';
    }
    if (cur + 1 >= dst_cap) return;
    if (len > dst_cap - 1 - cur) len = dst_cap - 1 - cur;
    memcpy(dst + cur, src, len);
    dst[cur + len] = '\0';
}

static int pcache_content_type_is_static_asset(const char* ct)
{
    const char* p;
    const char* end;
    size_t len;

    if (ct == NULL || ct[0] == '\0') return 0;
    p = ct;
    while (*p == ' ' || *p == '\t') ++p;
    end = p;
    while (*end != '\0' && *end != ';' && *end != ' ' && *end != '\t') ++end;
    len = (size_t)(end - p);
    if (len == 0) return 0;
    if (pcache_ci_eq(p, len, "text/css") ||
            pcache_ci_eq(p, len, "application/javascript") ||
            pcache_ci_eq(p, len, "text/javascript") ||
            pcache_ci_eq(p, len, "application/x-javascript")) {
        return 1;
    }
    if (len > 6 && pcache_ci_eq(p, 6, "image/")) return 1;
    if (len > 5 && pcache_ci_eq(p, 5, "font/")) return 1;
    return 0;
}

void phttp_cache_parse_raw_headers(const char* raw_headers, size_t hdr_len,
        int cookie_sent, PHttpCookieJarHandle jar,
        phttp_cache_policy* out_policy)
{
    char cc[512];
    char vary[256];
    char content_type[128];
    char pragma[128];
    int has_set_cookie;
    int has_validator;
    size_t pos;
    size_t end;
    size_t colon;
    size_t vstart;
    size_t vend;

    memset(out_policy, 0, sizeof(*out_policy));
    if (raw_headers == NULL || hdr_len == 0) return;
    cc[0] = '\0';
    vary[0] = '\0';
    content_type[0] = '\0';
    pragma[0] = '\0';
    has_set_cookie = 0;
    has_validator = 0;
    pos = 0;
    while (pos < hdr_len) {
        end = pos;
        while (end < hdr_len && raw_headers[end] != '\r' && raw_headers[end] != '\n') ++end;
        colon = pos;
        while (colon < end && raw_headers[colon] != ':') ++colon;
        if (colon < end) {
            vstart = colon + 1;
            while (vstart < end && (raw_headers[vstart] == ' ' || raw_headers[vstart] == '\t')) ++vstart;
            vend = end;
            while (vend > vstart && (raw_headers[vend - 1] == ' ' || raw_headers[vend - 1] == '\t')) --vend;
            if (pcache_ci_eq(raw_headers + pos, colon - pos, "Cache-Control")) {
                pcache_append_hdr(cc, sizeof(cc), raw_headers + vstart, vend - vstart);
            } else if (pcache_ci_eq(raw_headers + pos, colon - pos, "Vary")) {
                pcache_append_hdr(vary, sizeof(vary), raw_headers + vstart, vend - vstart);
            } else if (pcache_ci_eq(raw_headers + pos, colon - pos, "Set-Cookie")) {
                has_set_cookie = 1;
            } else if (pcache_ci_eq(raw_headers + pos, colon - pos, "Content-Type")) {
                if (content_type[0] == '\0') {
                    pcache_append_hdr(content_type, sizeof(content_type),
                            raw_headers + vstart, vend - vstart);
                }
            } else if (pcache_ci_eq(raw_headers + pos, colon - pos, "Pragma")) {
                pcache_append_hdr(pragma, sizeof(pragma), raw_headers + vstart, vend - vstart);
            } else if (pcache_ci_eq(raw_headers + pos, colon - pos, "Last-Modified") ||
                    pcache_ci_eq(raw_headers + pos, colon - pos, "ETag")) {
                if (vend > vstart) has_validator = 1;
            }
        }
        pos = end;
        while (pos < hdr_len && (raw_headers[pos] == '\r' || raw_headers[pos] == '\n')) ++pos;
    }
    phttp_cache_parse_headers(cc, vary, has_set_cookie, cookie_sent, jar, out_policy);
    /* RFC 9111 s4.2.2 conservative heuristic freshness for static assets
     * (JS/CSS/image/font) carrying Last-Modified/ETag without Cache-Control
     * opt-out or cookies (e.g. nginx/Apache default static resources). */
    if (!out_policy->cacheable && !has_set_cookie && !cookie_sent &&
            has_validator && cc[0] == '\0' &&
            !pcache_has_token_ci(pragma, "no-cache") &&
            !(vary[0] != '\0' && (pcache_has_token_ci(vary, "*") ||
                pcache_has_token_ci(vary, "Cookie") ||
                pcache_has_token_ci(vary, "Authorization"))) &&
            pcache_content_type_is_static_asset(content_type)) {
        out_policy->cacheable = 1;
        out_policy->is_public = 1;
        out_policy->ttl_ms = 300000UL;
    }
}

int phttp_cache_lookup(const char* url, BOOL insecure,
        PHttpCookieJarHandle jar, int cookie_sent,
        char** out_body, int* out_len)
{
    DWORD now;
    int i;
    char* copy;
    if (!g_cache_lock_inited || url == NULL || out_body == NULL || out_len == NULL) {
        return 0;
    }
    now = GetTickCount();
    EnterCriticalSection(&g_cache_lock);
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        phttp_cache_entry* e = &g_cache[i];
        if (!e->used) continue;
        if ((DWORD)(now - e->stored_tick) >= e->ttl_ms) {
            pcache_free_slot_locked(e);
            continue;
        }
        if (e->insecure != insecure || e->url == NULL || strcmp(e->url, url) != 0) {
            continue;
        }
        if (cookie_sent) {
            if (!e->is_public && e->jar_scope != jar) continue;
        } else {
            if (e->jar_scope != NULL && e->jar_scope != jar) continue;
        }
        copy = (char*)phttp_buf_alloc((size_t)e->body_len + 1);
        if (copy == NULL) {
            LeaveCriticalSection(&g_cache_lock);
            return 0;
        }
        memcpy(copy, e->body, (size_t)e->body_len + 1);
        e->lru_stamp = ++g_cache_lru_clock;
        *out_body = copy;
        *out_len = e->body_len;
        LeaveCriticalSection(&g_cache_lock);
        return 1;
    }
    LeaveCriticalSection(&g_cache_lock);
    return 0;
}

static int pcache_evict_one_lru_locked(void)
{
    int i;
    int victim = -1;
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        if (!g_cache[i].used) continue;
        if (victim < 0 || g_cache[i].lru_stamp < g_cache[victim].lru_stamp) {
            victim = i;
        }
    }
    if (victim < 0) return 0;
    pcache_free_slot_locked(&g_cache[victim]);
    return 1;
}

void phttp_cache_store(const char* url, BOOL insecure,
        PHttpCookieJarHandle jar, const phttp_cache_policy* policy,
        const char* body, int body_len)
{
    DWORD now;
    int i;
    int slot;
    int has_arena;
    int max_entry;
    size_t max_total;
    size_t ulen;
    char* url_copy = NULL;
    char* body_copy = NULL;
    int start_page = -1;
    int need_pages = 0;
    PHttpCookieJarHandle scope;

    if (!g_cache_lock_inited || url == NULL || policy == NULL ||
            !policy->cacheable || body == NULL || body_len <= 0 ||
            body_len > PHTTP_CACHE_MAX_ENTRY_BYTES) {
        return;
    }
    ulen = strlen(url);
    if (ulen >= 8192U) {
        return;
    }
    scope = policy->is_public ? NULL : jar;
    now = GetTickCount();

    EnterCriticalSection(&g_cache_lock);
    has_arena = pcache_arena_ensure_locked();
    max_entry = has_arena ? PHTTP_CACHE_MAX_ENTRY_BYTES : PHTTP_CACHE_FALLBACK_ENTRY_BYTES;
    max_total = has_arena ? (size_t)PHTTP_CACHE_MAX_TOTAL_BYTES : (size_t)PHTTP_CACHE_FALLBACK_TOTAL_BYTES;
    if (body_len > max_entry) {
        LeaveCriticalSection(&g_cache_lock);
        return;
    }
    slot = -1;
    for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
        if (g_cache[i].used && (DWORD)(now - g_cache[i].stored_tick) >= g_cache[i].ttl_ms) {
            pcache_free_slot_locked(&g_cache[i]);
        }
        if (g_cache[i].used && g_cache[i].insecure == insecure &&
                g_cache[i].jar_scope == scope && g_cache[i].url != NULL &&
                strcmp(g_cache[i].url, url) == 0) {
            pcache_free_slot_locked(&g_cache[i]);
            slot = i;
        }
    }
    while (g_cache_total_bytes + (size_t)body_len > max_total) {
        if (!pcache_evict_one_lru_locked()) break;
    }
    if (has_arena) {
        size_t total_need = (ulen + 1U) + ((size_t)body_len + 1U);
        unsigned char* buf = NULL;
        need_pages = (int)((total_need + PHTTP_CACHE_ARENA_PAGE_BYTES - 1U) /
                PHTTP_CACHE_ARENA_PAGE_BYTES);
        while ((buf = pcache_arena_alloc_locked(need_pages, &start_page)) == NULL) {
            if (!pcache_evict_one_lru_locked()) break;
        }
        if (buf == NULL) {
            LeaveCriticalSection(&g_cache_lock);
            return;
        }
        url_copy = (char*)buf;
        body_copy = (char*)(buf + ulen + 1U);
    } else {
        url_copy = (char*)HeapAlloc(GetProcessHeap(), 0, ulen + 1U);
        body_copy = (char*)HeapAlloc(GetProcessHeap(), 0, (size_t)body_len + 1U);
        if (url_copy == NULL || body_copy == NULL) {
            if (url_copy != NULL) HeapFree(GetProcessHeap(), 0, url_copy);
            if (body_copy != NULL) HeapFree(GetProcessHeap(), 0, body_copy);
            LeaveCriticalSection(&g_cache_lock);
            return;
        }
    }
    memcpy(url_copy, url, ulen + 1U);
    memcpy(body_copy, body, (size_t)body_len);
    body_copy[body_len] = '\0';

    if (slot < 0) {
        for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
            if (!g_cache[i].used) { slot = i; break; }
        }
    }
    if (slot < 0) {
        pcache_evict_one_lru_locked();
        for (i = 0; i < PHTTP_CACHE_SLOTS; i++) {
            if (!g_cache[i].used) { slot = i; break; }
        }
    }
    if (slot < 0) {
        if (start_page >= 0) pcache_arena_free_locked(start_page, need_pages);
        else { HeapFree(GetProcessHeap(), 0, url_copy); HeapFree(GetProcessHeap(), 0, body_copy); }
        LeaveCriticalSection(&g_cache_lock);
        return;
    }
    g_cache[slot].used = 1;
    g_cache[slot].url = url_copy;
    g_cache[slot].body = body_copy;
    g_cache[slot].body_len = body_len;
    g_cache[slot].arena_start_page = start_page;
    g_cache[slot].arena_page_count = need_pages;
    g_cache[slot].insecure = insecure;
    g_cache[slot].is_public = policy->is_public;
    g_cache[slot].jar_scope = scope;
    g_cache[slot].stored_tick = now;
    g_cache[slot].ttl_ms = policy->ttl_ms;
    g_cache[slot].lru_stamp = ++g_cache_lru_clock;
    g_cache_total_bytes += (size_t)body_len;
    LeaveCriticalSection(&g_cache_lock);
}

/* ---- WinCE 0x42000000+ large-buffer pool for response bodies -------- */

#define PHTTP_BUF_LARGE_MIN_BYTES  (64U * 1024U)
#define PHTTP_BUF_PAGE_BYTES       4096U
#define PHTTP_BUF_POOL_PAGES       3072 /* 12 MiB in WinCE 0x42000000+ */
#define PHTTP_BUF_DIRECT_SLOTS     16

static CRITICAL_SECTION g_buf_lock;
static LONG             g_buf_lock_state = 0; /* 0=uninit, 1=initing, 2=ready */
static unsigned char*   g_buf_pool_base = NULL;
static int              g_buf_pool_attempted = 0;
static int              g_buf_active_allocs = 0;
static unsigned char    g_buf_pool_bitmap[PHTTP_BUF_POOL_PAGES / 8];
static unsigned short   g_buf_pool_run_len[PHTTP_BUF_POOL_PAGES];
static void*            g_buf_direct_ptrs[PHTTP_BUF_DIRECT_SLOTS];

static void pbuf_lock_ensure(void)
{
    if (g_buf_lock_state == 2) {
        return;
    }
    if (InterlockedCompareExchange(&g_buf_lock_state, 1, 0) == 0) {
        InitializeCriticalSection(&g_buf_lock);
        InterlockedExchange(&g_buf_lock_state, 2);
    } else {
        while (g_buf_lock_state != 2) {
            Sleep(0);
        }
    }
}

static int pbuf_pool_ensure_locked(void)
{
    if (g_buf_pool_base != NULL) {
        return 1;
    }
    if (g_buf_pool_attempted) {
        return 0;
    }
    g_buf_pool_attempted = 1;
    g_buf_pool_base = (unsigned char*)VirtualAlloc(NULL,
            (SIZE_T)PHTTP_BUF_POOL_PAGES * (SIZE_T)PHTTP_BUF_PAGE_BYTES,
            MEM_RESERVE, PAGE_NOACCESS);
    memset(g_buf_pool_bitmap, 0, sizeof(g_buf_pool_bitmap));
    memset(g_buf_pool_run_len, 0, sizeof(g_buf_pool_run_len));
    return g_buf_pool_base != NULL ? 1 : 0;
}

static void* pbuf_pool_alloc_locked(size_t size)
{
    int need_pages;
    int i;
    int run_start = -1;
    int run_len = 0;
    unsigned char* ptr;

    if (!pbuf_pool_ensure_locked()) {
        return NULL;
    }
    need_pages = (int)((size + PHTTP_BUF_PAGE_BYTES - 1U) /
            PHTTP_BUF_PAGE_BYTES);
    if (need_pages <= 0 || need_pages > PHTTP_BUF_POOL_PAGES) {
        return NULL;
    }
    for (i = 0; i < PHTTP_BUF_POOL_PAGES; i++) {
        if ((g_buf_pool_bitmap[i >> 3] & (1U << (i & 7))) == 0) {
            if (run_len == 0) {
                run_start = i;
            }
            run_len++;
            if (run_len == need_pages) {
                break;
            }
        } else {
            run_len = 0;
            run_start = -1;
        }
    }
    if (run_len < need_pages || run_start < 0) {
        return NULL;
    }
    ptr = g_buf_pool_base + (size_t)run_start * (size_t)PHTTP_BUF_PAGE_BYTES;
    if (VirtualAlloc(ptr,
            (size_t)need_pages * (size_t)PHTTP_BUF_PAGE_BYTES,
            MEM_COMMIT, PAGE_READWRITE) == NULL) {
        return NULL;
    }
    for (i = run_start; i < run_start + need_pages; i++) {
        g_buf_pool_bitmap[i >> 3] |= (unsigned char)(1U << (i & 7));
    }
    g_buf_pool_run_len[run_start] = (unsigned short)need_pages;
    g_buf_active_allocs++;
    return ptr;
}

static int pbuf_is_large_locked(const void* ptr)
{
    size_t pool_bytes;
    int i;

    if (ptr == NULL) {
        return 0;
    }
    pool_bytes = (size_t)PHTTP_BUF_POOL_PAGES * (size_t)PHTTP_BUF_PAGE_BYTES;
    if (g_buf_pool_base != NULL &&
            (const unsigned char*)ptr >= g_buf_pool_base &&
            (const unsigned char*)ptr < g_buf_pool_base + pool_bytes) {
        return 1;
    }
    for (i = 0; i < PHTTP_BUF_DIRECT_SLOTS; i++) {
        if (g_buf_direct_ptrs[i] == ptr) {
            return 1;
        }
    }
    return 0;
}

void* phttp_buf_alloc(size_t size)
{
    void* ptr = NULL;

    if (size == 0) {
        return NULL;
    }
    if (size >= PHTTP_BUF_LARGE_MIN_BYTES) {
        pbuf_lock_ensure();
        EnterCriticalSection(&g_buf_lock);
        ptr = pbuf_pool_alloc_locked(size);
        if (ptr == NULL && size >= (2U * 1024U * 1024U)) {
            int i;
            for (i = 0; i < PHTTP_BUF_DIRECT_SLOTS; i++) {
                if (g_buf_direct_ptrs[i] == NULL) {
                    void* res = VirtualAlloc(NULL, size, MEM_RESERVE,
                            PAGE_NOACCESS);
                    if (res != NULL) {
                        ptr = VirtualAlloc(res, size, MEM_COMMIT,
                                PAGE_READWRITE);
                        if (ptr != NULL) {
                            g_buf_direct_ptrs[i] = ptr;
                        } else {
                            VirtualFree(res, 0, MEM_RELEASE);
                        }
                    }
                    break;
                }
            }
        }
        LeaveCriticalSection(&g_buf_lock);
        if (ptr != NULL) {
            return ptr;
        }
    }
    return HeapAlloc(GetProcessHeap(), 0, size);
}

void* phttp_buf_realloc(void* ptr, size_t copy_bytes, size_t new_size)
{
    int was_large = 0;
    void* next;

    if (ptr == NULL) {
        return phttp_buf_alloc(new_size);
    }
    if (new_size == 0) {
        phttp_buf_free(ptr);
        return NULL;
    }
    if (g_buf_lock_state == 2) {
        EnterCriticalSection(&g_buf_lock);
        was_large = pbuf_is_large_locked(ptr);
        LeaveCriticalSection(&g_buf_lock);
    }
    if (!was_large && new_size < PHTTP_BUF_LARGE_MIN_BYTES) {
        return HeapReAlloc(GetProcessHeap(), 0, ptr, new_size);
    }
    next = phttp_buf_alloc(new_size);
    if (next == NULL) {
        return NULL;
    }
    if (copy_bytes > new_size) {
        copy_bytes = new_size;
    }
    if (copy_bytes > 0) {
        memcpy(next, ptr, copy_bytes);
    }
    phttp_buf_free(ptr);
    return next;
}

void phttp_buf_free(void* ptr)
{
    size_t pool_bytes;
    int i;

    if (ptr == NULL) {
        return;
    }
    if (g_buf_lock_state == 2) {
        pool_bytes = (size_t)PHTTP_BUF_POOL_PAGES *
                (size_t)PHTTP_BUF_PAGE_BYTES;
        EnterCriticalSection(&g_buf_lock);
        if (g_buf_pool_base != NULL &&
                (unsigned char*)ptr >= g_buf_pool_base &&
                (unsigned char*)ptr < g_buf_pool_base + pool_bytes) {
            size_t offset = (size_t)((unsigned char*)ptr - g_buf_pool_base);
            int start_page = (int)(offset / (size_t)PHTTP_BUF_PAGE_BYTES);
            int pages = (int)g_buf_pool_run_len[start_page];
            if (pages > 0 && start_page + pages <= PHTTP_BUF_POOL_PAGES) {
                g_buf_pool_run_len[start_page] = 0;
                for (i = start_page; i < start_page + pages; i++) {
                    g_buf_pool_bitmap[i >> 3] &=
                            (unsigned char)~(1U << (i & 7));
                }
                VirtualFree(ptr,
                        (size_t)pages * (size_t)PHTTP_BUF_PAGE_BYTES,
                        MEM_DECOMMIT);
                if (g_buf_active_allocs > 0) {
                    g_buf_active_allocs--;
                }
            }
            LeaveCriticalSection(&g_buf_lock);
            return;
        }
        for (i = 0; i < PHTTP_BUF_DIRECT_SLOTS; i++) {
            if (g_buf_direct_ptrs[i] == ptr) {
                g_buf_direct_ptrs[i] = NULL;
                LeaveCriticalSection(&g_buf_lock);
                VirtualFree(ptr, 0, MEM_RELEASE);
                return;
            }
        }
        LeaveCriticalSection(&g_buf_lock);
    }
    HeapFree(GetProcessHeap(), 0, ptr);
}

void phttp_buf_release_idle(void)
{
    if (g_buf_lock_state != 2) {
        return;
    }
    EnterCriticalSection(&g_buf_lock);
    if (g_buf_active_allocs == 0 && g_buf_pool_base != NULL) {
        VirtualFree(g_buf_pool_base, 0, MEM_RELEASE);
        g_buf_pool_base = NULL;
        memset(g_buf_pool_bitmap, 0, sizeof(g_buf_pool_bitmap));
        memset(g_buf_pool_run_len, 0, sizeof(g_buf_pool_run_len));
        g_buf_pool_attempted = 0;
    }
    LeaveCriticalSection(&g_buf_lock);
}
