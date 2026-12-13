/*
 * p_script_arena.h - WinCE 0x42000000+ large-memory arena allocator for
 * positron_script.dll (Duktape JS heap).
 *
 * On Windows CE 5.x / WM6, VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS)
 * with size >= 2 MiB is placed in the shared large-memory region (0x42000000+)
 * instead of the 32 MiB per-process Slot-0 address space. Physical pages are
 * committed on demand in 64 KiB chunks and decommitted when tail memory shrinks.
 *
 * Internal to positron_script.dll. C89 only.
 */

#ifndef P_SCRIPT_ARENA_H
#define P_SCRIPT_ARENA_H

#include <stddef.h>

typedef struct pscript_arena pscript_arena;

/* Create an arena sized for a JS context with `memory_limit_bytes`.
 * Reserves >= 2 MiB via VirtualAlloc so WinCE places it in 0x42000000+.
 * Returns NULL if reservation fails (caller falls back to CRT heap). */
pscript_arena *pscript_arena_create(unsigned long memory_limit_bytes);

/* Release the entire arena (MEM_RELEASE) in one syscall, including any leaked
 * blocks from a poisoned Duktape heap. Safe with NULL. */
void pscript_arena_destroy(pscript_arena *arena);

/* 8-byte-aligned alloc / realloc / free inside the arena. */
void *pscript_arena_alloc(pscript_arena *arena, size_t size);
void *pscript_arena_realloc(pscript_arena *arena, void *ptr, size_t new_size);
void  pscript_arena_free(pscript_arena *arena, void *ptr);

#endif /* P_SCRIPT_ARENA_H */
