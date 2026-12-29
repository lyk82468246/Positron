/*
 * pcore_css_cache.h - bounded process-wide cross-document parsed CSS cache.
 *
 * Caches finalized (CSS_OK, import-free) libcss stylesheets keyed by exact
 * (url, raw CSS bytes) plus verified url(...) resolution tuples so repeated
 * navigations across documents skip compat preprocessing and libcss parsing
 * without false hits across redirects, runtime apps, or custom resolvers.
 *
 * Internal to positron_core.dll. C89 only.
 */

#ifndef PCORE_CSS_CACHE_H
#define PCORE_CSS_CACHE_H

#include <stddef.h>
#include <libcss/libcss.h>
#include "positron_core.h"

#define PCORE_CSS_CACHE_MAX_SLOTS        16
#define PCORE_CSS_CACHE_MAX_RAW_ENTRY    (512 * 1024)
#define PCORE_CSS_CACHE_MAX_PARSED_ENTRY (1024 * 1024)
#define PCORE_CSS_CACHE_MAX_TOTAL_BYTES  (3072 * 1024)
#define PCORE_CSS_CACHE_MAX_URL_BYTES    2048
#define PCORE_CSS_CACHE_MAX_RESOLUTIONS  64

typedef struct pcore_css_resolve_pair {
    char *rel;
    char *abs;
} pcore_css_resolve_pair;

typedef struct pcore_css_resolve_recorder {
    pcore_css_resolve_pair pairs[PCORE_CSS_CACHE_MAX_RESOLUTIONS];
    int count;
    int overflow;
} pcore_css_resolve_recorder;

typedef struct pcore_css_cache_entry pcore_css_cache_entry;

typedef struct pcore_css_cache_hash {
    unsigned long a;
    unsigned long b;
    int valid;
} pcore_css_cache_hash;

void pcore_css_resolve_recorder_init(pcore_css_resolve_recorder *rec);
void pcore_css_resolve_recorder_free(pcore_css_resolve_recorder *rec);
void pcore_css_resolve_recorder_add(pcore_css_resolve_recorder *rec,
        const char *rel, size_t rel_len, const char *abs_url, size_t abs_len);

/* Look up a cached parsed stylesheet matching (url, data, len) whose recorded
 * url(...) resolutions still match under (resolve, pw). On hit, increments
 * borrow_refs on *out_entry and returns the borrowed css_stylesheet*. Caller
 * must release *out_entry after destroying the css_select_ctx. Optional hash
 * output can be passed to store on a miss for these same immutable bytes. */
css_stylesheet *pcore_css_cache_lookup(const char *url, const char *data,
        int len, PCoreResolveUrlFn resolve, void *pw,
        pcore_css_cache_entry **out_entry, pcore_css_cache_hash *hash);

/* Store a freshly parsed CSS_OK stylesheet into the bounded LRU cache.
 * On return 0: ownership of `sheet` and `rec` strings transfers to the cache,
 * and *out_entry is returned with borrow_refs == 1 (caller must release it).
 * On non-zero return: caller retains ownership of `sheet` and `rec`.
 * A valid hash must come from lookup of the same data/len; NULL recomputes. */
int pcore_css_cache_store(const char *url, const char *data, int len,
        css_stylesheet *sheet, size_t parsed_size,
        pcore_css_resolve_recorder *rec, pcore_css_cache_entry **out_entry,
        const pcore_css_cache_hash *hash);

/* Drop one borrow reference acquired via lookup or store. */
void pcore_css_cache_release(pcore_css_cache_entry *entry);

/* Evict and destroy all unborrowed entries; called from PCore_Shutdown(). */
void pcore_css_cache_shutdown(void);

#endif /* PCORE_CSS_CACHE_H */
