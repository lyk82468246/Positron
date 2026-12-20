/*
 * pimage_arena.c - WinCE 0x42000000+ 4 KiB-page pool for positron_image.dll.
 *
 * C89 only.
 */

#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "pimage_arena.h"

#define PIMAGE_ARENA_MIN_BYTES    (32U * 1024U)
#define PIMAGE_ARENA_PAGE_BYTES   4096U
#define PIMAGE_ARENA_PAGES        2048 /* 8 MiB in 0x42000000+ */
#define PIMAGE_ARENA_DIRECT_SLOTS 16

static CRITICAL_SECTION g_img_lock;
static LONG g_img_lock_state = 0; /* 0=uninit, 1=initing, 2=ready */
static unsigned char *g_pool_base = NULL;
static int g_pool_attempted = 0;
static unsigned char g_pool_bitmap[PIMAGE_ARENA_PAGES / 8];
static unsigned short g_pool_run_len[PIMAGE_ARENA_PAGES];
static void *g_direct_ptrs[PIMAGE_ARENA_DIRECT_SLOTS];

static void pimg_lock_ensure(void)
{
    if (g_img_lock_state == 2) {
        return;
    }
    if (InterlockedCompareExchange(&g_img_lock_state, 1, 0) == 0) {
        InitializeCriticalSection(&g_img_lock);
        InterlockedExchange(&g_img_lock_state, 2);
    } else {
        while (g_img_lock_state != 2) {
            Sleep(0);
        }
    }
}

static int pimg_pool_ensure_locked(void)
{
    if (g_pool_base != NULL) {
        return 1;
    }
    if (g_pool_attempted) {
        return 0;
    }
    g_pool_attempted = 1;
    g_pool_base = (unsigned char *) VirtualAlloc(NULL,
            (SIZE_T) PIMAGE_ARENA_PAGES * (SIZE_T) PIMAGE_ARENA_PAGE_BYTES,
            MEM_RESERVE, PAGE_NOACCESS);
    memset(g_pool_bitmap, 0, sizeof(g_pool_bitmap));
    memset(g_pool_run_len, 0, sizeof(g_pool_run_len));
    return g_pool_base != NULL ? 1 : 0;
}

static void *pimg_pool_alloc_locked(size_t size)
{
    int need_pages;
    int i;
    int run_start = -1;
    int run_len = 0;
    unsigned char *ptr;

    if (!pimg_pool_ensure_locked()) {
        return NULL;
    }
    need_pages = (int) ((size + PIMAGE_ARENA_PAGE_BYTES - 1U) /
            PIMAGE_ARENA_PAGE_BYTES);
    if (need_pages <= 0 || need_pages > PIMAGE_ARENA_PAGES) {
        return NULL;
    }
    for (i = 0; i < PIMAGE_ARENA_PAGES; i++) {
        if ((g_pool_bitmap[i >> 3] & (1U << (i & 7))) == 0) {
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
    ptr = g_pool_base + (size_t) run_start * (size_t) PIMAGE_ARENA_PAGE_BYTES;
    if (VirtualAlloc(ptr,
            (size_t) need_pages * (size_t) PIMAGE_ARENA_PAGE_BYTES,
            MEM_COMMIT, PAGE_READWRITE) == NULL) {
        return NULL;
    }
    for (i = run_start; i < run_start + need_pages; i++) {
        g_pool_bitmap[i >> 3] |= (unsigned char) (1U << (i & 7));
    }
    g_pool_run_len[run_start] = (unsigned short) need_pages;
    return ptr;
}

static void *pimg_alloc_internal(size_t size, int zero_init)
{
    void *ptr = NULL;

    if (size == 0) {
        return NULL;
    }
    if (size >= PIMAGE_ARENA_MIN_BYTES) {
        size_t pool_bytes = (size_t) PIMAGE_ARENA_PAGES *
                (size_t) PIMAGE_ARENA_PAGE_BYTES;
        pimg_lock_ensure();
        EnterCriticalSection(&g_img_lock);
        if (size <= pool_bytes) {
            ptr = pimg_pool_alloc_locked(size);
        }
        if (ptr == NULL && (size > pool_bytes || size >= (2U * 1024U * 1024U))) {
            int i;
            for (i = 0; i < PIMAGE_ARENA_DIRECT_SLOTS; i++) {
                if (g_direct_ptrs[i] == NULL) {
                    void *res = VirtualAlloc(NULL, size, MEM_RESERVE,
                            PAGE_NOACCESS);
                    if (res != NULL) {
                        ptr = VirtualAlloc(res, size, MEM_COMMIT,
                                PAGE_READWRITE);
                        if (ptr != NULL) {
                            g_direct_ptrs[i] = ptr;
                        } else {
                            VirtualFree(res, 0, MEM_RELEASE);
                        }
                    }
                    break;
                }
            }
        }
        LeaveCriticalSection(&g_img_lock);
        if (ptr != NULL) {
            return ptr; /* freshly MEM_COMMITed pages are zero-filled by OS */
        }
    }
    return zero_init ? calloc(1, size) : malloc(size);
}

void *pimage_large_alloc(size_t size)
{
    return pimg_alloc_internal(size, 0);
}

void *pimage_large_calloc(size_t size)
{
    return pimg_alloc_internal(size, 1);
}

void pimage_large_free(void *ptr)
{
    size_t pool_bytes;
    int i;

    if (ptr == NULL) {
        return;
    }
    if (g_img_lock_state == 2) {
        pool_bytes = (size_t) PIMAGE_ARENA_PAGES *
                (size_t) PIMAGE_ARENA_PAGE_BYTES;
        EnterCriticalSection(&g_img_lock);
        if (g_pool_base != NULL &&
                (unsigned char *) ptr >= g_pool_base &&
                (unsigned char *) ptr < g_pool_base + pool_bytes) {
            size_t offset = (size_t) ((unsigned char *) ptr - g_pool_base);
            int start_page = (int) (offset / (size_t) PIMAGE_ARENA_PAGE_BYTES);
            int pages = (int) g_pool_run_len[start_page];
            if (pages > 0 && start_page + pages <= PIMAGE_ARENA_PAGES) {
                g_pool_run_len[start_page] = 0;
                for (i = start_page; i < start_page + pages; i++) {
                    g_pool_bitmap[i >> 3] &= (unsigned char) ~(1U << (i & 7));
                }
                VirtualFree(ptr,
                        (size_t) pages * (size_t) PIMAGE_ARENA_PAGE_BYTES,
                        MEM_DECOMMIT);
            }
            LeaveCriticalSection(&g_img_lock);
            return;
        }
        for (i = 0; i < PIMAGE_ARENA_DIRECT_SLOTS; i++) {
            if (g_direct_ptrs[i] == ptr) {
                g_direct_ptrs[i] = NULL;
                LeaveCriticalSection(&g_img_lock);
                VirtualFree(ptr, 0, MEM_RELEASE);
                return;
            }
        }
        LeaveCriticalSection(&g_img_lock);
    }
    free(ptr);
}

void pimage_large_shutdown(void)
{
    int i;

    if (g_img_lock_state != 2) {
        return;
    }
    EnterCriticalSection(&g_img_lock);
    if (g_pool_base != NULL) {
        VirtualFree(g_pool_base, 0, MEM_RELEASE);
        g_pool_base = NULL;
    }
    memset(g_pool_bitmap, 0, sizeof(g_pool_bitmap));
    memset(g_pool_run_len, 0, sizeof(g_pool_run_len));
    g_pool_attempted = 0;
    for (i = 0; i < PIMAGE_ARENA_DIRECT_SLOTS; i++) {
        if (g_direct_ptrs[i] != NULL) {
            VirtualFree(g_direct_ptrs[i], 0, MEM_RELEASE);
            g_direct_ptrs[i] = NULL;
        }
    }
    LeaveCriticalSection(&g_img_lock);
    DeleteCriticalSection(&g_img_lock);
    g_img_lock_state = 0;
}
