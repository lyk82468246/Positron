/*
 * p_script_arena.c - segregated boundary-tag arena over WinCE >= 2 MiB
 * VirtualAlloc (0x42000000+ large-memory region).
 *
 * Invariant: whenever frontier > 0, the physically last block (last_block)
 * is ALWAYS allocated (USED). Freeing the last block immediately coalesces
 * backward and retreats frontier, optionally decommitting idle tail chunks.
 *
 * C89 only.
 */

#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "p_script_arena.h"

#define PARENA_MIN_RESERVE    (2UL * 1024UL * 1024UL)
#define PARENA_MAX_RESERVE    (16UL * 1024UL * 1024UL)
#define PARENA_CHUNK_BYTES    (64UL * 1024UL)
#define PARENA_DECOMMIT_SLACK (128UL * 1024UL)

#define PARENA_FLAG_USED  1UL
#define PARENA_FLAG_LAST  2UL
#define PARENA_SIZE_MASK  (~7UL)
#define PARENA_NUM_BINS   24

typedef struct parena_hdr {
    unsigned long size_flags;
    unsigned long prev_size;
} parena_hdr;

typedef struct parena_free_node {
    parena_hdr hdr;
    struct parena_free_node *prev;
    struct parena_free_node *next;
} parena_free_node;

#define PARENA_HDR_SIZE  ((sizeof(parena_hdr) + 7U) & ~(size_t)7U)
#define PARENA_MIN_BLOCK ((sizeof(parena_free_node) + 7U) & ~(size_t)7U)

struct pscript_arena {
    unsigned char *base;
    size_t reserve_size;
    size_t committed;
    size_t frontier;
    parena_hdr *last_block;
    parena_free_node *bins[PARENA_NUM_BINS];
    unsigned long bin_mask;
};

static size_t parena_blk_size(const parena_hdr *b)
{
    return (size_t) (b->size_flags & PARENA_SIZE_MASK);
}

static int parena_blk_used(const parena_hdr *b)
{
    return (b->size_flags & PARENA_FLAG_USED) != 0;
}

static int parena_blk_last(const parena_hdr *b)
{
    return (b->size_flags & PARENA_FLAG_LAST) != 0;
}

static parena_hdr *parena_next_blk(parena_hdr *b)
{
    return (parena_hdr *) (((unsigned char *) b) + parena_blk_size(b));
}

static parena_hdr *parena_prev_blk(parena_hdr *b)
{
    return (parena_hdr *) (((unsigned char *) b) - (size_t) b->prev_size);
}

static size_t parena_req_block_size(size_t payload)
{
    size_t need;

    if (payload > (size_t) -1 - PARENA_HDR_SIZE - 7U) {
        return 0;
    }
    need = (PARENA_HDR_SIZE + payload + 7U) & ~(size_t) 7U;
    if (need < PARENA_MIN_BLOCK) {
        need = PARENA_MIN_BLOCK;
    }
    return need;
}

static int parena_bin_for_size(size_t sz)
{
    if (sz <= 136U) {
        return (sz <= 16U) ? 0 : (int) ((sz - 16U) >> 3);
    }
    if (sz <= 256U) return 16;
    if (sz <= 512U) return 17;
    if (sz <= 1024U) return 18;
    if (sz <= 2048U) return 19;
    if (sz <= 4096U) return 20;
    if (sz <= 8192U) return 21;
    if (sz <= 32768U) return 22;
    return 23;
}

static void parena_bin_push(pscript_arena *a, parena_hdr *b)
{
    int bin = parena_bin_for_size(parena_blk_size(b));
    parena_free_node *n = (parena_free_node *) b;
    parena_free_node *head = a->bins[bin];

    n->prev = NULL;
    n->next = head;
    if (head != NULL) {
        head->prev = n;
    }
    a->bins[bin] = n;
    a->bin_mask |= (1UL << bin);
}

static void parena_bin_unlink(pscript_arena *a, parena_hdr *b)
{
    int bin = parena_bin_for_size(parena_blk_size(b));
    parena_free_node *n = (parena_free_node *) b;

    if (n->prev != NULL) {
        n->prev->next = n->next;
    } else {
        a->bins[bin] = n->next;
    }
    if (n->next != NULL) {
        n->next->prev = n->prev;
    }
    n->prev = NULL;
    n->next = NULL;
    if (a->bins[bin] == NULL) {
        a->bin_mask &= ~(1UL << bin);
    }
}

static int parena_commit_to(pscript_arena *a, size_t need_end)
{
    size_t target;

    if (need_end > a->reserve_size) {
        return 0;
    }
    if (need_end <= a->committed) {
        return 1;
    }
    target = (need_end + PARENA_CHUNK_BYTES - 1U) & ~(size_t) (PARENA_CHUNK_BYTES - 1U);
    if (target > a->reserve_size || target < need_end) {
        target = a->reserve_size;
    }
    if (VirtualAlloc(a->base + a->committed, target - a->committed,
            MEM_COMMIT, PAGE_READWRITE) == NULL) {
        return 0;
    }
    a->committed = target;
    return 1;
}

static void parena_maybe_decommit(pscript_arena *a)
{
    size_t keep;

    keep = (a->frontier + PARENA_CHUNK_BYTES - 1U) & ~(size_t) (PARENA_CHUNK_BYTES - 1U);
    if (keep < PARENA_CHUNK_BYTES) {
        keep = PARENA_CHUNK_BYTES;
    }
    if (a->committed >= keep + PARENA_DECOMMIT_SLACK) {
        if (VirtualFree(a->base + keep, a->committed - keep, MEM_DECOMMIT)) {
            a->committed = keep;
        }
    }
}

pscript_arena *pscript_arena_create(unsigned long memory_limit_bytes)
{
    pscript_arena *a;
    unsigned long reserve;
    unsigned char *base;

    if (memory_limit_bytes > PARENA_MAX_RESERVE) {
        reserve = PARENA_MAX_RESERVE;
    } else {
        reserve = memory_limit_bytes + (memory_limit_bytes >> 1) +
                (512UL * 1024UL);
        if (reserve < memory_limit_bytes || reserve > PARENA_MAX_RESERVE) {
            reserve = PARENA_MAX_RESERVE;
        }
    }
    if (reserve < PARENA_MIN_RESERVE) {
        reserve = PARENA_MIN_RESERVE;
    }
    reserve = (reserve + PARENA_CHUNK_BYTES - 1UL) &
            ~(PARENA_CHUNK_BYTES - 1UL);

    base = (unsigned char *) VirtualAlloc(NULL, (SIZE_T) reserve,
            MEM_RESERVE, PAGE_NOACCESS);
    if (base == NULL) {
        return NULL;
    }
    a = (pscript_arena *) calloc(1, sizeof(*a));
    if (a == NULL) {
        VirtualFree(base, 0, MEM_RELEASE);
        return NULL;
    }
    a->base = base;
    a->reserve_size = (size_t) reserve;
    return a;
}

void pscript_arena_destroy(pscript_arena *a)
{
    if (a == NULL) {
        return;
    }
    if (a->base != NULL) {
        VirtualFree(a->base, 0, MEM_RELEASE);
        a->base = NULL;
    }
    free(a);
}

static parena_hdr *parena_find_free(pscript_arena *a, size_t need)
{
    int bin = parena_bin_for_size(need);
    parena_free_node *n;
    int steps;

    n = a->bins[bin];
    if (n != NULL) {
        if (bin < 16) {
            return &n->hdr;
        }
        steps = 0;
        while (n != NULL && (bin == PARENA_NUM_BINS - 1 || steps < 16)) {
            if (parena_blk_size(&n->hdr) >= need) {
                return &n->hdr;
            }
            n = n->next;
            steps++;
        }
    }
    if (bin + 1 < PARENA_NUM_BINS) {
        unsigned long mask = a->bin_mask & (~0UL << (bin + 1));
        if (mask != 0) {
            int b = bin + 1;
            while (b < PARENA_NUM_BINS && (mask & (1UL << b)) == 0) {
                b++;
            }
            if (b < PARENA_NUM_BINS && a->bins[b] != NULL) {
                return &a->bins[b]->hdr;
            }
        }
    }
    return NULL;
}

void *pscript_arena_alloc(pscript_arena *a, size_t size)
{
    size_t need;
    parena_hdr *b;

    if (a == NULL || size == 0) {
        return NULL;
    }
    need = parena_req_block_size(size);
    if (need == 0) {
        return NULL;
    }
    b = parena_find_free(a, need);
    if (b != NULL) {
        size_t bsz = parena_blk_size(b);
        size_t rem = bsz - need;

        parena_bin_unlink(a, b);
        if (rem >= PARENA_MIN_BLOCK) {
            parena_hdr *tail = (parena_hdr *) (((unsigned char *) b) + need);
            b->size_flags = (unsigned long) need | PARENA_FLAG_USED;
            tail->size_flags = (unsigned long) rem;
            tail->prev_size = (unsigned long) need;
            parena_next_blk(tail)->prev_size = (unsigned long) rem;
            parena_bin_push(a, tail);
        } else {
            b->size_flags = (unsigned long) bsz | PARENA_FLAG_USED;
        }
        return ((unsigned char *) b) + PARENA_HDR_SIZE;
    }
    if (need > a->reserve_size - a->frontier) {
        return NULL;
    }
    if (!parena_commit_to(a, a->frontier + need)) {
        return NULL;
    }
    b = (parena_hdr *) (a->base + a->frontier);
    if (a->last_block != NULL) {
        b->prev_size = (unsigned long) parena_blk_size(a->last_block);
        a->last_block->size_flags &= ~PARENA_FLAG_LAST;
    } else {
        b->prev_size = 0;
    }
    b->size_flags = (unsigned long) need | PARENA_FLAG_USED | PARENA_FLAG_LAST;
    a->last_block = b;
    a->frontier += need;
    return ((unsigned char *) b) + PARENA_HDR_SIZE;
}

void pscript_arena_free(pscript_arena *a, void *ptr)
{
    parena_hdr *b;
    size_t bsz;
    int is_last;

    if (a == NULL || ptr == NULL) {
        return;
    }
    b = (parena_hdr *) (((unsigned char *) ptr) - PARENA_HDR_SIZE);
    bsz = parena_blk_size(b);
    is_last = parena_blk_last(b);

    if (!is_last) {
        parena_hdr *next = parena_next_blk(b);
        if (!parena_blk_used(next)) {
            parena_bin_unlink(a, next);
            bsz += parena_blk_size(next);
        }
    }
    if (b->prev_size != 0) {
        parena_hdr *prev = parena_prev_blk(b);
        if (!parena_blk_used(prev)) {
            parena_bin_unlink(a, prev);
            bsz += parena_blk_size(prev);
            b = prev;
        }
    }
    if (is_last) {
        a->frontier = (size_t) (((unsigned char *) b) - a->base);
        if (b->prev_size == 0) {
            a->last_block = NULL;
        } else {
            parena_hdr *prev = parena_prev_blk(b);
            prev->size_flags |= PARENA_FLAG_LAST;
            a->last_block = prev;
        }
        parena_maybe_decommit(a);
    } else {
        b->size_flags = (unsigned long) bsz;
        parena_next_blk(b)->prev_size = (unsigned long) bsz;
        parena_bin_push(a, b);
    }
}

void *pscript_arena_realloc(pscript_arena *a, void *ptr, size_t new_size)
{
    parena_hdr *b;
    size_t need;
    size_t old_sz;
    int is_last;
    void *new_ptr;
    size_t copy_len;

    if (ptr == NULL) {
        return pscript_arena_alloc(a, new_size);
    }
    if (new_size == 0) {
        pscript_arena_free(a, ptr);
        return NULL;
    }
    if (a == NULL) {
        return NULL;
    }
    need = parena_req_block_size(new_size);
    if (need == 0) {
        return NULL;
    }
    b = (parena_hdr *) (((unsigned char *) ptr) - PARENA_HDR_SIZE);
    old_sz = parena_blk_size(b);
    is_last = parena_blk_last(b);

    if (need <= old_sz) {
        size_t rem = old_sz - need;
        if (rem >= PARENA_MIN_BLOCK) {
            if (is_last) {
                b->size_flags = (unsigned long) need |
                        PARENA_FLAG_USED | PARENA_FLAG_LAST;
                a->frontier -= rem;
                parena_maybe_decommit(a);
            } else {
                parena_hdr *next = parena_next_blk(b);
                parena_hdr *tail = (parena_hdr *) (((unsigned char *) b) + need);
                b->size_flags = (unsigned long) need | PARENA_FLAG_USED;
                tail->prev_size = (unsigned long) need;
                if (!parena_blk_used(next)) {
                    parena_bin_unlink(a, next);
                    rem += parena_blk_size(next);
                }
                tail->size_flags = (unsigned long) rem;
                parena_next_blk(tail)->prev_size = (unsigned long) rem;
                parena_bin_push(a, tail);
            }
        }
        return ptr;
    }

    if (is_last) {
        size_t extra = need - old_sz;
        if (extra <= a->reserve_size - a->frontier &&
                parena_commit_to(a, a->frontier + extra)) {
            b->size_flags = (unsigned long) need |
                    PARENA_FLAG_USED | PARENA_FLAG_LAST;
            a->frontier += extra;
            return ptr;
        }
    } else {
        parena_hdr *next = parena_next_blk(b);
        if (!parena_blk_used(next)) {
            size_t combined = old_sz + parena_blk_size(next);
            if (combined >= need) {
                size_t rem = combined - need;
                parena_bin_unlink(a, next);
                if (rem >= PARENA_MIN_BLOCK) {
                    parena_hdr *tail = (parena_hdr *) (((unsigned char *) b) + need);
                    b->size_flags = (unsigned long) need | PARENA_FLAG_USED;
                    tail->size_flags = (unsigned long) rem;
                    tail->prev_size = (unsigned long) need;
                    parena_next_blk(tail)->prev_size = (unsigned long) rem;
                    parena_bin_push(a, tail);
                } else {
                    b->size_flags = (unsigned long) combined | PARENA_FLAG_USED;
                    parena_next_blk(b)->prev_size = (unsigned long) combined;
                }
                return ptr;
            }
        }
    }

    new_ptr = pscript_arena_alloc(a, new_size);
    if (new_ptr == NULL) {
        return NULL;
    }
    copy_len = old_sz - PARENA_HDR_SIZE;
    if (new_size < copy_len) {
        copy_len = new_size;
    }
    memcpy(new_ptr, ptr, copy_len);
    pscript_arena_free(a, ptr);
    return new_ptr;
}
