/*
 * pcore_css_cache.c - bounded process-wide cross-document parsed CSS cache.
 *
 * C89 only.
 */

#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "pcore_css_cache.h"
#include "pcore_internal.h"

struct pcore_css_cache_entry {
    char *url;
    char *raw_data;
    int raw_len;
    unsigned long raw_hash_a;
    unsigned long raw_hash_b;
    css_stylesheet *sheet;
    size_t parsed_size;
    size_t account_bytes;
    pcore_css_resolve_pair *res_pairs;
    int res_count;
    unsigned long lru_seq;
    unsigned int borrow_refs;
    int in_cache;
};

static pcore_css_cache_entry *g_css_slots[PCORE_CSS_CACHE_MAX_SLOTS];
static int g_css_count = 0;
static size_t g_css_total_bytes = 0;
static unsigned long g_css_lru_clock = 0;

static CRITICAL_SECTION g_css_lock;
static LONG g_css_lock_state = 0; /* 0=uninit, 1=initing, 2=ready */

static void pcss_lock_ensure(void)
{
    if (g_css_lock_state == 2) {
        return;
    }
    if (InterlockedCompareExchange(&g_css_lock_state, 1, 0) == 0) {
        InitializeCriticalSection(&g_css_lock);
        InterlockedExchange(&g_css_lock_state, 2);
    } else {
        while (g_css_lock_state != 2) {
            Sleep(0);
        }
    }
}

static const char *pcss_normalize_url(const char *url)
{
    return (url != NULL && url[0] != '\0') ? url : "http://positron.local/";
}

static void pcss_hash_dual(const char *data, int len,
        pcore_css_cache_hash *hash)
{
    unsigned long a = 2166136261UL;
    unsigned long b = 5381UL;
    int i;

    for (i = 0; i < len; i++) {
        unsigned long byte = (unsigned long) (unsigned char) data[i];
        a = (a ^ byte) * 16777619UL;
        b = ((b << 5) + b) ^ byte;
    }
    hash->a = a;
    hash->b = b;
    hash->valid = 1;
}

static void pcss_entry_destroy(pcore_css_cache_entry *entry)
{
    int i;

    if (entry == NULL) {
        return;
    }
    if (entry->sheet != NULL) {
        css_stylesheet_destroy(entry->sheet);
    }
    if (entry->res_pairs != NULL) {
        for (i = 0; i < entry->res_count; i++) {
            free(entry->res_pairs[i].rel);
            free(entry->res_pairs[i].abs);
        }
        free(entry->res_pairs);
    }
    free(entry->raw_data);
    free(entry->url);
    free(entry);
}

void pcore_css_resolve_recorder_init(pcore_css_resolve_recorder *rec)
{
    if (rec == NULL) {
        return;
    }
    memset(rec, 0, sizeof(*rec));
}

void pcore_css_resolve_recorder_free(pcore_css_resolve_recorder *rec)
{
    int i;

    if (rec == NULL) {
        return;
    }
    for (i = 0; i < rec->count; i++) {
        free(rec->pairs[i].rel);
        free(rec->pairs[i].abs);
        rec->pairs[i].rel = NULL;
        rec->pairs[i].abs = NULL;
    }
    rec->count = 0;
    rec->overflow = 0;
}

void pcore_css_resolve_recorder_add(pcore_css_resolve_recorder *rec,
        const char *rel, size_t rel_len, const char *abs_url, size_t abs_len)
{
    int i;
    char *rel_copy;
    char *abs_copy;

    if (rec == NULL || rec->overflow) {
        return;
    }
    if (rel == NULL || abs_url == NULL ||
            rel_len >= PCORE_CSS_CACHE_MAX_URL_BYTES ||
            abs_len >= PCORE_CSS_CACHE_MAX_URL_BYTES) {
        rec->overflow = 1;
        return;
    }
    for (i = 0; i < rec->count; i++) {
        if (strlen(rec->pairs[i].rel) == rel_len &&
                memcmp(rec->pairs[i].rel, rel, rel_len) == 0) {
            if (strlen(rec->pairs[i].abs) == abs_len &&
                    memcmp(rec->pairs[i].abs, abs_url, abs_len) == 0) {
                return;
            }
            rec->overflow = 1;
            return;
        }
    }
    if (rec->count >= PCORE_CSS_CACHE_MAX_RESOLUTIONS) {
        rec->overflow = 1;
        return;
    }
    rel_copy = (char *) malloc(rel_len + 1);
    abs_copy = (char *) malloc(abs_len + 1);
    if (rel_copy == NULL || abs_copy == NULL) {
        free(rel_copy);
        free(abs_copy);
        rec->overflow = 1;
        return;
    }
    memcpy(rel_copy, rel, rel_len);
    rel_copy[rel_len] = '\0';
    memcpy(abs_copy, abs_url, abs_len);
    abs_copy[abs_len] = '\0';
    rec->pairs[rec->count].rel = rel_copy;
    rec->pairs[rec->count].abs = abs_copy;
    rec->count++;
}

static int pcss_validate_resolutions(const pcore_css_cache_entry *entry,
        PCoreResolveUrlFn resolve, void *pw)
{
    char *buf;
    int i;
    int ok = 1;

    if (entry->res_count == 0) {
        return 1;
    }
    buf = (char *) malloc(PCORE_CSS_CACHE_MAX_URL_BYTES);
    if (buf == NULL) {
        return 0;
    }
    for (i = 0; i < entry->res_count; i++) {
        if (pcore_css_resolve_one(resolve, pw, entry->url,
                entry->res_pairs[i].rel, buf,
                PCORE_CSS_CACHE_MAX_URL_BYTES) != 0 ||
                strcmp(buf, entry->res_pairs[i].abs) != 0) {
            ok = 0;
            break;
        }
    }
    free(buf);
    return ok;
}

/* Caller must hold g_css_lock. Detaches one LRU resident slot and returns it
 * if it should be destroyed after unlocking, or NULL if still borrowed. */
static pcore_css_cache_entry *pcss_evict_lru_locked(void)
{
    int victim = -1;
    int i;
    pcore_css_cache_entry *e;

    for (i = 0; i < PCORE_CSS_CACHE_MAX_SLOTS; i++) {
        if (g_css_slots[i] == NULL) {
            continue;
        }
        if (victim < 0 ||
                g_css_slots[i]->lru_seq < g_css_slots[victim]->lru_seq) {
            victim = i;
        }
    }
    if (victim < 0) {
        return NULL;
    }
    e = g_css_slots[victim];
    g_css_slots[victim] = NULL;
    e->in_cache = 0;
    if (g_css_count > 0) {
        g_css_count--;
    }
    if (g_css_total_bytes >= e->account_bytes) {
        g_css_total_bytes -= e->account_bytes;
    } else {
        g_css_total_bytes = 0;
    }
    return (e->borrow_refs == 0) ? e : NULL;
}

css_stylesheet *pcore_css_cache_lookup(const char *url, const char *data,
        int len, PCoreResolveUrlFn resolve, void *pw,
        pcore_css_cache_entry **out_entry, pcore_css_cache_hash *hash)
{
    const char *eff_url;
    pcore_css_cache_hash local_hash;
    pcore_css_cache_entry *cands[PCORE_CSS_CACHE_MAX_SLOTS];
    int cand_count = 0;
    int i;

    if (hash == NULL) { hash = &local_hash; }
    hash->valid = 0;
    if (out_entry != NULL) {
        *out_entry = NULL;
    }
    if (data == NULL || len <= 0 || len > PCORE_CSS_CACHE_MAX_RAW_ENTRY ||
            out_entry == NULL) {
        return NULL;
    }
    eff_url = pcss_normalize_url(url);
    if (strlen(eff_url) >= PCORE_CSS_CACHE_MAX_URL_BYTES) {
        return NULL;
    }
    pcss_hash_dual(data, len, hash);

    pcss_lock_ensure();
    EnterCriticalSection(&g_css_lock);
    for (i = 0; i < PCORE_CSS_CACHE_MAX_SLOTS; i++) {
        pcore_css_cache_entry *e = g_css_slots[i];

        if (e != NULL && e->raw_len == len && e->raw_hash_a == hash->a &&
                e->raw_hash_b == hash->b && strcmp(e->url, eff_url) == 0 &&
                memcmp(e->raw_data, data, (size_t) len) == 0) {
            e->borrow_refs++;
            cands[cand_count++] = e;
        }
    }
    LeaveCriticalSection(&g_css_lock);

    for (i = 0; i < cand_count; i++) {
        if (pcss_validate_resolutions(cands[i], resolve, pw)) {
            int j;

            EnterCriticalSection(&g_css_lock);
            cands[i]->lru_seq = ++g_css_lru_clock;
            LeaveCriticalSection(&g_css_lock);
            for (j = i + 1; j < cand_count; j++) {
                pcore_css_cache_release(cands[j]);
            }
            *out_entry = cands[i];
            return cands[i]->sheet;
        }
        pcore_css_cache_release(cands[i]);
    }
    return NULL;
}

int pcore_css_cache_store(const char *url, const char *data, int len,
        css_stylesheet *sheet, size_t parsed_size,
        pcore_css_resolve_recorder *rec, pcore_css_cache_entry **out_entry,
        const pcore_css_cache_hash *hash)
{
    const char *eff_url;
    size_t url_len;
    size_t account_bytes;
    pcore_css_cache_entry *entry;
    pcore_css_cache_entry *to_free[PCORE_CSS_CACHE_MAX_SLOTS];
    int to_free_count = 0;
    int slot = -1;
    int i;
    pcore_css_cache_hash local_hash;

    if (out_entry != NULL) {
        *out_entry = NULL;
    }
    if (data == NULL || len <= 0 || len > PCORE_CSS_CACHE_MAX_RAW_ENTRY ||
            sheet == NULL || out_entry == NULL) {
        return 1;
    }
    if (rec != NULL && rec->overflow) {
        return 1;
    }
    if (parsed_size > PCORE_CSS_CACHE_MAX_PARSED_ENTRY ||
            parsed_size > (size_t) -1 - (size_t) len) {
        return 1;
    }
    account_bytes = (size_t) len + parsed_size;
    if (account_bytes > PCORE_CSS_CACHE_MAX_TOTAL_BYTES) {
        return 1;
    }
    eff_url = pcss_normalize_url(url);
    url_len = strlen(eff_url);
    if (url_len >= PCORE_CSS_CACHE_MAX_URL_BYTES) {
        return 1;
    }

    entry = (pcore_css_cache_entry *) calloc(1, sizeof(*entry));
    if (entry == NULL) {
        return 1;
    }
    entry->url = (char *) malloc(url_len + 1);
    entry->raw_data = (char *) malloc((size_t) len);
    if (entry->url == NULL || entry->raw_data == NULL) {
        pcss_entry_destroy(entry);
        return 1;
    }
    if (rec != NULL && rec->count > 0) {
        entry->res_pairs = (pcore_css_resolve_pair *) malloc(
                (size_t) rec->count * sizeof(pcore_css_resolve_pair));
        if (entry->res_pairs == NULL) {
            pcss_entry_destroy(entry);
            return 1;
        }
        for (i = 0; i < rec->count; i++) {
            entry->res_pairs[i] = rec->pairs[i];
            rec->pairs[i].rel = NULL;
            rec->pairs[i].abs = NULL;
        }
        entry->res_count = rec->count;
        rec->count = 0;
    }
    memcpy(entry->url, eff_url, url_len + 1);
    memcpy(entry->raw_data, data, (size_t) len);
    entry->raw_len = len;
    if (hash == NULL || !hash->valid) {
        pcss_hash_dual(data, len, &local_hash);
        hash = &local_hash;
    }
    entry->raw_hash_a = hash->a;
    entry->raw_hash_b = hash->b;
    entry->sheet = sheet;
    entry->parsed_size = parsed_size;
    entry->account_bytes = account_bytes;
    entry->borrow_refs = 1;
    entry->in_cache = 1;

    pcss_lock_ensure();
    EnterCriticalSection(&g_css_lock);
    while ((g_css_count >= PCORE_CSS_CACHE_MAX_SLOTS ||
            g_css_total_bytes + account_bytes >
            PCORE_CSS_CACHE_MAX_TOTAL_BYTES) && g_css_count > 0) {
        pcore_css_cache_entry *evicted = pcss_evict_lru_locked();

        if (evicted != NULL && to_free_count < PCORE_CSS_CACHE_MAX_SLOTS) {
            to_free[to_free_count++] = evicted;
        }
    }
    for (i = 0; i < PCORE_CSS_CACHE_MAX_SLOTS; i++) {
        if (g_css_slots[i] == NULL) {
            slot = i;
            break;
        }
    }
    if (slot >= 0) {
        entry->lru_seq = ++g_css_lru_clock;
        g_css_slots[slot] = entry;
        g_css_count++;
        g_css_total_bytes += account_bytes;
    }
    LeaveCriticalSection(&g_css_lock);

    for (i = 0; i < to_free_count; i++) {
        pcss_entry_destroy(to_free[i]);
    }
    if (slot < 0) {
        entry->sheet = NULL;
        pcss_entry_destroy(entry);
        return 1;
    }
    *out_entry = entry;
    return 0;
}

void pcore_css_cache_release(pcore_css_cache_entry *entry)
{
    int should_destroy = 0;

    if (entry == NULL) {
        return;
    }
    pcss_lock_ensure();
    EnterCriticalSection(&g_css_lock);
    if (entry->borrow_refs > 0) {
        entry->borrow_refs--;
    }
    if (!entry->in_cache && entry->borrow_refs == 0) {
        should_destroy = 1;
    }
    LeaveCriticalSection(&g_css_lock);

    if (should_destroy) {
        pcss_entry_destroy(entry);
    }
}

void pcore_css_cache_shutdown(void)
{
    pcore_css_cache_entry *to_free[PCORE_CSS_CACHE_MAX_SLOTS];
    int to_free_count = 0;
    int i;

    if (g_css_lock_state != 2) {
        return;
    }
    EnterCriticalSection(&g_css_lock);
    for (i = 0; i < PCORE_CSS_CACHE_MAX_SLOTS; i++) {
        pcore_css_cache_entry *e = g_css_slots[i];

        if (e != NULL) {
            g_css_slots[i] = NULL;
            e->in_cache = 0;
            if (e->borrow_refs == 0 &&
                    to_free_count < PCORE_CSS_CACHE_MAX_SLOTS) {
                to_free[to_free_count++] = e;
            }
        }
    }
    g_css_count = 0;
    g_css_total_bytes = 0;
    g_css_lru_clock = 0;
    LeaveCriticalSection(&g_css_lock);

    for (i = 0; i < to_free_count; i++) {
        pcss_entry_destroy(to_free[i]);
    }
}
