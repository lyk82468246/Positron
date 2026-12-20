/* Internal bounded in-memory HTTP GET response cache for positron_http.dll.
 * RFC 9111 Cache-Control max-age subset; zero public ABI changes. */
#ifndef P_HTTP_CACHE_H
#define P_HTTP_CACHE_H

#include <windows.h>
#include "positron_http.h"

#define PHTTP_CACHE_SLOTS                64
#define PHTTP_CACHE_MAX_ENTRY_BYTES      (512 * 1024)
#define PHTTP_CACHE_MAX_TOTAL_BYTES      (4 * 1024 * 1024)
#define PHTTP_CACHE_FALLBACK_ENTRY_BYTES (256 * 1024)
#define PHTTP_CACHE_FALLBACK_TOTAL_BYTES (1536 * 1024)
#define PHTTP_CACHE_ARENA_PAGE_BYTES     4096U
#define PHTTP_CACHE_ARENA_PAGES          1536
#define PHTTP_CACHE_MAX_TTL_MS           3600000UL

typedef struct phttp_cache_policy {
    int cacheable;
    int is_public;
    DWORD ttl_ms;
} phttp_cache_policy;

void phttp_cache_init(void);
void phttp_cache_shutdown(void);
void phttp_cache_clear_all(void);
void phttp_cache_release_arena(void);
void phttp_cache_clear_jar(PHttpCookieJarHandle jar);
void phttp_cache_invalidate_url(const char* url);

int  phttp_cache_request_allows_lookup(const char** headers);
void phttp_cache_parse_headers(const char* cache_control, const char* vary,
        int has_set_cookie, int cookie_sent, PHttpCookieJarHandle jar,
        phttp_cache_policy* out_policy);
void phttp_cache_parse_raw_headers(const char* raw_headers, size_t hdr_len,
        int cookie_sent, PHttpCookieJarHandle jar,
        phttp_cache_policy* out_policy);

int  phttp_cache_lookup(const char* url, BOOL insecure,
        PHttpCookieJarHandle jar, int cookie_sent,
        char** out_body, int* out_len);
void phttp_cache_store(const char* url, BOOL insecure,
        PHttpCookieJarHandle jar, const phttp_cache_policy* policy,
        const char* body, int body_len);

/* WinCE 0x42000000+ large-buffer allocator for HTTP response bodies >= 64 KiB.
 * Keeps multi-megabyte response and gzip buffers out of 32 MiB Slot 0. */
void* phttp_buf_alloc(size_t size);
void* phttp_buf_realloc(void* ptr, size_t copy_bytes, size_t new_size);
void  phttp_buf_free(void* ptr);
void  phttp_buf_release_idle(void);

#endif /* P_HTTP_CACHE_H */
