/*
 * script_arena_tests.c - TEST 1394: positron_script 0x42000000+ arena test
 *
 * Uses WinCE/Win32 VirtualQuery on 0x42000000-0x7E000000 to prove that
 * PScript_CreateEx places the Duktape heap outside 32 MiB Slot-0 into the
 * shared large-memory region (>= 0x42000000), commits pages on demand,
 * enforces memory limits / OOM cleanly, releases 100% of reserved memory on
 * PScript_Destroy (including after OOM), and survives repeated create/churn.
 *
 * C89 only.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "positron_script.h"

#define T1394_LARGE_START 0x42000000UL
#define T1394_LARGE_END   0x7E000000UL
#define T1394_MAX_BASES   1024

static char g_t1394_err[320];
static char g_t1394_summary[320];

const char *test1394_script_arena_last_error(void)
{
    return g_t1394_err;
}

const char *test1394_script_arena_summary(void)
{
    return g_t1394_summary;
}

static void t1394_fail(const char *msg)
{
    _snprintf(g_t1394_err, sizeof(g_t1394_err) - 1, "%s", msg ? msg : "fail");
    g_t1394_err[sizeof(g_t1394_err) - 1] = '\0';
}

typedef struct t1394_region_info {
    DWORD base;
    DWORD commit_bytes;
} t1394_region_info;

typedef struct t1394_snapshot {
    t1394_region_info items[T1394_MAX_BASES];
    int count;
    DWORD total_commit;
} t1394_snapshot;

static void t1394_scan_large(t1394_snapshot *snap)
{
    DWORD addr = T1394_LARGE_START;
    MEMORY_BASIC_INFORMATION mbi;

    memset(snap, 0, sizeof(*snap));
    while (addr < T1394_LARGE_END) {
        DWORD step;
        if (VirtualQuery((LPCVOID) addr, &mbi, sizeof(mbi)) == 0 ||
                mbi.RegionSize == 0) {
            step = 0x10000UL;
        } else {
            if (mbi.State == MEM_COMMIT) {
                DWORD base = (DWORD) mbi.BaseAddress;
                DWORD sz = (DWORD) mbi.RegionSize;
                snap->total_commit += sz;
                if (sz >= (64UL * 1024UL) && snap->count < T1394_MAX_BASES) {
                    snap->items[snap->count].base = base;
                    snap->items[snap->count].commit_bytes = sz;
                    snap->count++;
                }
            }
            step = (DWORD) mbi.RegionSize;
        }
        if (step > T1394_LARGE_END - addr) {
            break;
        }
        addr += step;
    }
}

static int t1394_find_new_base(const t1394_snapshot *before,
        const t1394_snapshot *after, t1394_region_info *out_info)
{
    int i, j;

    for (i = 0; i < after->count; i++) {
        int seen = 0;
        for (j = 0; j < before->count; j++) {
            if (before->items[j].base == after->items[i].base) {
                seen = 1;
                break;
            }
        }
        if (!seen && after->items[i].base >= T1394_LARGE_START &&
                after->items[i].commit_bytes >= (64UL * 1024UL)) {
            if (out_info != NULL) {
                *out_info = after->items[i];
            }
            return 1;
        }
    }
    return 0;
}

static int t1394_query_commit(DWORD base, DWORD *out_commit)
{
    MEMORY_BASIC_INFORMATION mbi;

    if (out_commit != NULL) {
        *out_commit = 0;
    }
    if (base < T1394_LARGE_START || base >= T1394_LARGE_END) {
        return 0;
    }
    if (VirtualQuery((LPCVOID) base, &mbi, sizeof(mbi)) == 0 ||
            mbi.State != MEM_COMMIT) {
        return 0;
    }
    if (out_commit != NULL) {
        *out_commit = (DWORD) mbi.RegionSize;
    }
    return 1;
}

static int t1394_run_4mb_and_oom(t1394_snapshot *s0, t1394_snapshot *s1)
{
    static const char JS_BIG[] =
        "var arr=[]; var s=new Array(257).join('A');"
        "for(var i=0;i<6000;i++){arr.push(s + i);}"
        "arr.length;";
    static const char JS_OOM[] =
        "var x='0123456789abcdef'; while(true){ x = x + x; }";
    HANDLE h_big;
    HANDLE h_oom;
    t1394_region_info big_reg;
    t1394_region_info oom_reg;
    int rc;

    /* Phase 3: 6 MiB JS heap in 0x42000000+ + 200 KiB source (> old 128 KiB cap) */
    t1394_scan_large(s0);
    h_big = PScript_CreateEx(5000, 6UL * 1024UL * 1024UL);
    if (h_big == NULL) {
        t1394_fail("phase3 create 6MiB heap failed");
        return 0;
    }
    t1394_scan_large(s1);
    if (!t1394_find_new_base(s0, s1, &big_reg)) {
        PScript_Destroy(h_big);
        t1394_fail("phase3 6MiB heap not found in 0x42000000+");
        return 0;
    }
    {
        size_t big_src_len = 200UL * 1024UL;
        char *big_src = (char *) malloc(big_src_len + 64);
        if (big_src == NULL) {
            PScript_Destroy(h_big);
            t1394_fail("phase3 malloc 200KiB source failed");
            return 0;
        }
        memcpy(big_src, "/*", 2);
        memset(big_src + 2, 'a', big_src_len - 4);
        memcpy(big_src + big_src_len - 2, "*/(200+1);", 11);
        rc = PScript_Evaluate(h_big, big_src, (int) (big_src_len + 8));
        free(big_src);
        if (rc != PSCRIPT_OK || strcmp(PScript_GetResult(h_big), "201") != 0) {
            PScript_Destroy(h_big);
            t1394_fail("phase3 200KiB JS source eval failed");
            return 0;
        }
    }
    rc = PScript_Evaluate(h_big, JS_BIG, -1);
    if (rc != PSCRIPT_OK || strcmp(PScript_GetResult(h_big), "6000") != 0 ||
            PScript_GetMemoryUsed(h_big) < (1500UL * 1024UL)) {
        PScript_Destroy(h_big);
        t1394_fail("phase3 4MiB heap eval/memory check failed");
        return 0;
    }
    PScript_Destroy(h_big);
    if (t1394_query_commit(big_reg.base, NULL)) {
        t1394_fail("phase3 4MiB arena not released on destroy");
        return 0;
    }

    /* Phase 4: OOM enforcement & 100% release even after memory limit */
    t1394_scan_large(s0);
    h_oom = PScript_CreateEx(5000, 256UL * 1024UL);
    if (h_oom == NULL) {
        t1394_fail("phase4 create 256KiB heap failed");
        return 0;
    }
    t1394_scan_large(s1);
    if (!t1394_find_new_base(s0, s1, &oom_reg)) {
        PScript_Destroy(h_oom);
        t1394_fail("phase4 256KiB heap not found in 0x42000000+");
        return 0;
    }
    rc = PScript_Evaluate(h_oom, JS_OOM, -1);
    PScript_Destroy(h_oom);
    if (rc != PSCRIPT_ERROR_MEMORY_LIMIT) {
        t1394_fail("phase4 expected PSCRIPT_ERROR_MEMORY_LIMIT");
        return 0;
    }
    if (t1394_query_commit(oom_reg.base, NULL)) {
        t1394_fail("phase4 OOM arena leaked after PScript_Destroy");
        return 0;
    }
    return 1;
}

BOOL test1394_script_arena_contract(void)
{
    static const char JS_GROW[] =
        "var a=[]; var pad=new Array(513).join('z');"
        "for(var i=0;i<2200;i++){a.push(pad + i);}"
        "a.length;";
    static const char JS_CHURN[] =
        "var o={}; var a=[];"
        "for(var i=0;i<200;i++){var k='k'+i; o[k]=new Array((i%40)+5).join('x');"
        "a.push(o[k]); if((i%5)===0){delete o['k'+(i-5)];}}"
        "JSON.stringify(a.length);";
    t1394_snapshot *s0 = NULL;
    t1394_snapshot *s1 = NULL;
    t1394_region_info reg;
    HANDLE h = NULL;
    DWORD commit_peak = 0;
    DWORD commit_gc = 0;
    int rc;
    int i;
    DWORD total_commit_init;

    g_t1394_err[0] = '\0';
    g_t1394_summary[0] = '\0';
    s0 = (t1394_snapshot *) malloc(sizeof(*s0));
    s1 = (t1394_snapshot *) malloc(sizeof(*s1));
    if (s0 == NULL || s1 == NULL) {
        free(s0);
        free(s1);
        t1394_fail("malloc snapshot failed");
        return FALSE;
    }

    /* Phase 1: 3 MiB heap lands in 0x42000000+ with small demand-commit */
    t1394_scan_large(s0);
    total_commit_init = s0->total_commit;
    h = PScript_CreateEx(5000, 3UL * 1024UL * 1024UL);
    if (h == NULL) {
        t1394_fail("phase1 PScript_CreateEx(3MiB) failed");
        goto fail;
    }
    t1394_scan_large(s1);
    if (!t1394_find_new_base(s0, s1, &reg)) {
        void *probe = VirtualAlloc(NULL, 2UL * 1024UL * 1024UL,
                MEM_RESERVE, PAGE_NOACCESS);
        DWORD probe_addr = (DWORD) probe;
        MEMORY_BASIC_INFORMATION pmbi;
        SIZE_T pq = 0;
        memset(&pmbi, 0, sizeof(pmbi));
        if (probe != NULL) {
            pq = VirtualQuery(probe, &pmbi, sizeof(pmbi));
            VirtualFree(probe, 0, MEM_RELEASE);
        }
        _snprintf(g_t1394_err, sizeof(g_t1394_err) - 1,
                "phase1 3MiB not found (s0=%d s1=%d probe=0x%08lX pq=%lu "
                "base=0x%08lX st=0x%lX rsz=%lu)",
                s0->count, s1->count, (unsigned long) probe_addr,
                (unsigned long) pq, (unsigned long) pmbi.AllocationBase,
                (unsigned long) pmbi.State, (unsigned long) pmbi.RegionSize);
        g_t1394_err[sizeof(g_t1394_err) - 1] = '\0';
        goto fail;
    }
    if (reg.commit_bytes == 0 ||
            reg.commit_bytes > (512UL * 1024UL)) {
        t1394_fail("phase1 unexpected initial demand-commit");
        goto fail;
    }

    /* Phase 2: grow JS heap on demand, then GC */
    rc = PScript_Evaluate(h, JS_GROW, -1);
    if (rc != PSCRIPT_OK || strcmp(PScript_GetResult(h), "2200") != 0 ||
            PScript_GetMemoryUsed(h) < (1024UL * 1024UL)) {
        t1394_fail("phase2 JS grow eval failed");
        goto fail;
    }
    if (!t1394_query_commit(reg.base, &commit_peak) ||
            commit_peak <= reg.commit_bytes) {
        t1394_fail("phase2 demand-commit did not grow inside 0x42000000+");
        goto fail;
    }
    if (PScript_Evaluate(h, "a = null; 'ok';", -1) != PSCRIPT_OK ||
            PScript_CollectGarbage(h) != PSCRIPT_OK ||
            PScript_GetMemoryUsed(h) > (400UL * 1024UL) ||
            !t1394_query_commit(reg.base, &commit_gc) ||
            commit_gc > commit_peak) {
        t1394_fail("phase2 GC shrink check failed");
        goto fail;
    }

    /* Phase 3 & 4: 4 MiB heap + OOM release */
    if (!t1394_run_4mb_and_oom(s0, s1)) {
        goto fail;
    }

    /* Phase 5: destroy primary arena + 15x create/churn/destroy */
    PScript_Destroy(h);
    h = NULL;
    if (t1394_query_commit(reg.base, NULL)) {
        t1394_fail("phase5 primary arena not released on destroy");
        goto fail;
    }
    for (i = 0; i < 15; i++) {
        HANDLE hc = PScript_CreateEx(5000, 1024UL * 1024UL);
        if (hc == NULL ||
                PScript_Evaluate(hc, JS_CHURN, -1) != PSCRIPT_OK ||
                strcmp(PScript_GetResult(hc), "200") != 0 ||
                PScript_CollectGarbage(hc) != PSCRIPT_OK) {
            if (hc != NULL) PScript_Destroy(hc);
            t1394_fail("phase5 15x churn failed");
            goto fail;
        }
        PScript_Destroy(hc);
    }
    t1394_scan_large(s1);
    if (s1->total_commit > total_commit_init) {
        t1394_fail("phase5 leaked 0x42000000+ committed bytes after destroy");
        goto fail;
    }

    _snprintf(g_t1394_summary, sizeof(g_t1394_summary) - 1,
            "Script 0x42000000+ arena OK (base=0x%08lX commit=%luK->%luK->%luK, "
            "4MiB/OOM/15x churn zero-leak)",
            (unsigned long) reg.base,
            (unsigned long) (reg.commit_bytes / 1024UL),
            (unsigned long) (commit_peak / 1024UL),
            (unsigned long) (commit_gc / 1024UL));
    g_t1394_summary[sizeof(g_t1394_summary) - 1] = '\0';
    free(s0);
    free(s1);
    return TRUE;

fail:
    if (h != NULL) {
        PScript_Destroy(h);
    }
    free(s0);
    free(s1);
    return FALSE;
}
