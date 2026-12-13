/*
 * pimage_arena.h - WinCE 0x42000000+ large-buffer pool for positron_image.dll.
 *
 * Routes image decode/pixel/raster buffers >= 32 KiB into a lazily reserved
 * 8 MiB VirtualAlloc page pool (0x42000000+) with exact 4 KiB MEM_COMMIT on
 * alloc and immediate MEM_DECOMMIT on free, keeping 32 MiB Slot-0 free.
 *
 * Internal to positron_image.dll. C89 only.
 */

#ifndef PIMAGE_ARENA_H
#define PIMAGE_ARENA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *pimage_large_alloc(size_t size);
void *pimage_large_calloc(size_t size);
void  pimage_large_free(void *ptr);
void  pimage_large_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* PIMAGE_ARENA_H */
