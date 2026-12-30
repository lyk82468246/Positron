/*
 * positron_script.c - Duktape-backed standalone JavaScript service.
 *
 * Duktape's NetSurf custom configuration supplies interrupt checks. The
 * wrapper supplies the WM-friendly deadline callback and keeps all result
 * storage inside the DLL-owned context.
 */

#include <windows.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "positron_script.h"
#include "p_script_arena.h"
#define DUK_COMPILING_DUKTAPE
#include "duktape.h"
#undef DUK_COMPILING_DUKTAPE

#define PSCRIPT_MODULES_GLOBAL "__positron_internal_modules"
#define PSCRIPT_REQUIRE_GLOBAL "__positron_internal_require"
#define PSCRIPT_CONTEXT_STASH "__positron_internal_context"
#define PSCRIPT_NATIVE_NAME_PROP "__positron_native_name"

typedef struct pscript_alloc_header {
    size_t bytes;
    size_t align_pad; /* keep 8-byte payload alignment for DUK_USE_ALIGN_BY=8 */
} pscript_alloc_header;

typedef struct pscript_context pscript_context;

typedef struct pscript_native_function {
    int active;
    char name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    PScriptJsonFunctionFn fn;
    PScriptTypedNativeFn typed_fn;
    void *pw;
    unsigned long result_capacity;
    int large_args;
} pscript_native_function;

struct pscript_context {
    duk_context *duk;
    pscript_arena *arena;
    unsigned long budget_ms;
    unsigned long memory_limit;
    DWORD deadline;
    unsigned long memory_used;
    unsigned long peak_memory_used;
    unsigned long evaluations;
    int timed_out;
    int memory_limited;
    int poisoned;
    unsigned long module_count;
    PScriptModuleSourceFn source_fn;
    PScriptModuleSourceFreeFn source_free_fn;
    void *source_pw;
    pscript_native_function native_functions[PSCRIPT_MAX_NATIVE_FUNCTIONS];
    unsigned long native_count;
    int fatal_jmp_active;
    int native_callback_active;
    jmp_buf fatal_jmp;
    char result[256];
    char error[256];
    PScriptPerformanceInfo performance;
};

static unsigned long pscript_elapsed(DWORD start)
{
    return (unsigned long) (GetTickCount() - start);
}

/* Bounded, process-private trusted bytecode cache. Only bytecode produced by
 * this DLL's own Duktape compiler in the same process is ever stored or
 * loaded; no external bytecode input is exposed through the public ABI.
 * Cache hits verify the process ABI version and exact UTF-8 source bytes.
 * Each context still loads into its own isolated heap and global environment. */
#define PSCRIPT_BC_MIN_SOURCE_BYTES 512UL
#define PSCRIPT_BC_MAX_ENTRIES      64
#define PSCRIPT_BC_MAX_ENTRY_BYTES  (384UL * 1024UL)
#define PSCRIPT_BC_MAX_TOTAL_BYTES  (2048UL * 1024UL)

typedef struct pscript_bc_entry {
    int in_use;
    int refs;
    unsigned long last_used;
    unsigned long abi_version;
    size_t source_len;
    unsigned long hash[4];
    char *source;
    unsigned char *bytecode;
    size_t bytecode_len;
} pscript_bc_entry;

typedef struct pscript_bc_load_args {
    const unsigned char *bytecode;
    size_t bytecode_len;
} pscript_bc_load_args;

typedef struct pscript_bc_dump_args {
    unsigned char *bytecode;
    size_t bytecode_len;
} pscript_bc_dump_args;

static CRITICAL_SECTION g_bc_lock;
static int g_bc_lock_ready = 0;
static pscript_bc_entry g_bc_entries[PSCRIPT_BC_MAX_ENTRIES];
static size_t g_bc_total_bytes = 0;
static unsigned long g_bc_clock = 0;

static void pscript_bc_hash(const char *source, size_t len,
        unsigned long out_hash[4])
{
    unsigned long h0 = 2166136261UL;
    unsigned long h1 = 5381UL;
    unsigned long h2 = 0x9e3779b9UL;
    unsigned long h3 = 0x85ebca6bUL;
    const unsigned char *p = (const unsigned char *) source;
    size_t i;

    for (i = 0; i < len; i++) {
        unsigned long b = (unsigned long) p[i];
        h0 = (h0 ^ b) * 16777619UL;
        h1 = ((h1 << 5) + h1) ^ b;
        h2 = (h2 * 65599UL) + b;
        h3 = ((h3 << 7) | (h3 >> 25)) ^ (b * 2654435761UL);
    }
    out_hash[0] = h0 ^ (unsigned long) len;
    out_hash[1] = h1 ^ ((unsigned long) len * 2654435761UL);
    out_hash[2] = h2;
    out_hash[3] = h3;
}

static int pscript_bc_match(const pscript_bc_entry *entry,
        const char *source, size_t len, const unsigned long hash[4])
{
    if (!entry->in_use || entry->abi_version != PSCRIPT_ABI_VERSION ||
            entry->source_len != len || entry->source == NULL ||
            entry->hash[0] != hash[0] || entry->hash[1] != hash[1] ||
            entry->hash[2] != hash[2] || entry->hash[3] != hash[3]) {
        return 0;
    }
    return memcmp(entry->source, source, len) == 0 ? 1 : 0;
}

static pscript_bc_entry *pscript_bc_acquire(const char *source, size_t len,
        const unsigned long hash[4])
{
    int i;
    pscript_bc_entry *found = NULL;

    if (!g_bc_lock_ready) {
        return NULL;
    }
    EnterCriticalSection(&g_bc_lock);
    for (i = 0; i < PSCRIPT_BC_MAX_ENTRIES; i++) {
        if (pscript_bc_match(&g_bc_entries[i], source, len, hash)) {
            g_bc_entries[i].refs++;
            g_bc_entries[i].last_used = ++g_bc_clock;
            found = &g_bc_entries[i];
            break;
        }
    }
    LeaveCriticalSection(&g_bc_lock);
    return found;
}

static void pscript_bc_release(pscript_bc_entry *entry)
{
    if (entry == NULL || !g_bc_lock_ready) {
        return;
    }
    EnterCriticalSection(&g_bc_lock);
    if (entry->refs > 0) {
        entry->refs--;
    }
    LeaveCriticalSection(&g_bc_lock);
}

static void pscript_bc_store(const char *source, size_t len,
        const unsigned long hash[4], unsigned char *bytecode,
        size_t bytecode_len)
{
    int i;
    int free_slot;
    size_t entry_bytes;
    char *source_copy;

    if (bytecode == NULL) {
        return;
    }
    if (!g_bc_lock_ready || source == NULL || len == 0 || bytecode_len == 0 ||
            len > PSCRIPT_BC_MAX_ENTRY_BYTES ||
            bytecode_len > PSCRIPT_BC_MAX_ENTRY_BYTES - len) {
        free(bytecode);
        return;
    }
    entry_bytes = len + bytecode_len;
    if (entry_bytes > PSCRIPT_BC_MAX_TOTAL_BYTES) {
        free(bytecode);
        return;
    }
    source_copy = (char *) malloc(len);
    if (source_copy == NULL) {
        free(bytecode);
        return;
    }
    memcpy(source_copy, source, len);
    EnterCriticalSection(&g_bc_lock);
    for (i = 0; i < PSCRIPT_BC_MAX_ENTRIES; i++) {
        if (pscript_bc_match(&g_bc_entries[i], source, len, hash)) {
            g_bc_entries[i].last_used = ++g_bc_clock;
            LeaveCriticalSection(&g_bc_lock);
            free(source_copy);
            free(bytecode);
            return;
        }
    }
    while (entry_bytes > PSCRIPT_BC_MAX_TOTAL_BYTES - g_bc_total_bytes) {
        int victim = -1;
        unsigned long oldest = 0;

        for (i = 0; i < PSCRIPT_BC_MAX_ENTRIES; i++) {
            if (g_bc_entries[i].in_use && g_bc_entries[i].refs == 0) {
                if (victim < 0 || g_bc_entries[i].last_used < oldest) {
                    victim = i;
                    oldest = g_bc_entries[i].last_used;
                }
            }
        }
        if (victim < 0) {
            LeaveCriticalSection(&g_bc_lock);
            free(source_copy);
            free(bytecode);
            return;
        }
        free(g_bc_entries[victim].source);
        free(g_bc_entries[victim].bytecode);
        g_bc_total_bytes -= (g_bc_entries[victim].source_len +
                g_bc_entries[victim].bytecode_len);
        memset(&g_bc_entries[victim], 0, sizeof(g_bc_entries[victim]));
    }
    free_slot = -1;
    for (i = 0; i < PSCRIPT_BC_MAX_ENTRIES; i++) {
        if (!g_bc_entries[i].in_use) {
            free_slot = i;
            break;
        }
    }
    if (free_slot < 0) {
        unsigned long oldest = 0;
        for (i = 0; i < PSCRIPT_BC_MAX_ENTRIES; i++) {
            if (g_bc_entries[i].in_use && g_bc_entries[i].refs == 0) {
                if (free_slot < 0 || g_bc_entries[i].last_used < oldest) {
                    free_slot = i;
                    oldest = g_bc_entries[i].last_used;
                }
            }
        }
        if (free_slot < 0) {
            LeaveCriticalSection(&g_bc_lock);
            free(source_copy);
            free(bytecode);
            return;
        }
        free(g_bc_entries[free_slot].source);
        free(g_bc_entries[free_slot].bytecode);
        g_bc_total_bytes -= (g_bc_entries[free_slot].source_len +
                g_bc_entries[free_slot].bytecode_len);
        memset(&g_bc_entries[free_slot], 0, sizeof(g_bc_entries[free_slot]));
    }
    g_bc_entries[free_slot].in_use = 1;
    g_bc_entries[free_slot].refs = 0;
    g_bc_entries[free_slot].last_used = ++g_bc_clock;
    g_bc_entries[free_slot].abi_version = PSCRIPT_ABI_VERSION;
    g_bc_entries[free_slot].source_len = len;
    g_bc_entries[free_slot].hash[0] = hash[0];
    g_bc_entries[free_slot].hash[1] = hash[1];
    g_bc_entries[free_slot].hash[2] = hash[2];
    g_bc_entries[free_slot].hash[3] = hash[3];
    g_bc_entries[free_slot].source = source_copy;
    g_bc_entries[free_slot].bytecode = bytecode;
    g_bc_entries[free_slot].bytecode_len = bytecode_len;
    g_bc_total_bytes += entry_bytes;
    LeaveCriticalSection(&g_bc_lock);
}

static void pscript_bc_shutdown(void)
{
    int i;

    if (!g_bc_lock_ready) {
        return;
    }
    EnterCriticalSection(&g_bc_lock);
    for (i = 0; i < PSCRIPT_BC_MAX_ENTRIES; i++) {
        if (g_bc_entries[i].in_use) {
            if (g_bc_entries[i].source != NULL) {
                free(g_bc_entries[i].source);
            }
            if (g_bc_entries[i].bytecode != NULL) {
                free(g_bc_entries[i].bytecode);
            }
        }
        memset(&g_bc_entries[i], 0, sizeof(g_bc_entries[i]));
    }
    g_bc_total_bytes = 0;
    g_bc_clock = 0;
    LeaveCriticalSection(&g_bc_lock);
    DeleteCriticalSection(&g_bc_lock);
    g_bc_lock_ready = 0;
}

static duk_ret_t pscript_load_bc_safe(duk_context *duk, void *udata)
{
    pscript_bc_load_args *args = (pscript_bc_load_args *) udata;

    duk_push_external_buffer(duk);
    duk_config_buffer(duk, -1, (void *) args->bytecode,
            (duk_size_t) args->bytecode_len);
    duk_load_function(duk);
    return 1;
}

static duk_ret_t pscript_dump_bc_safe(duk_context *duk, void *udata)
{
    pscript_bc_dump_args *args = (pscript_bc_dump_args *) udata;
    void *ptr;
    duk_size_t sz;

    duk_dump_function(duk);
    ptr = duk_get_buffer(duk, -1, &sz);
    if (ptr != NULL && sz > 0 && sz <= PSCRIPT_BC_MAX_ENTRY_BYTES) {
        args->bytecode = (unsigned char *) malloc((size_t) sz);
        if (args->bytecode != NULL) {
            memcpy(args->bytecode, ptr, (size_t) sz);
            args->bytecode_len = (size_t) sz;
        }
    }
    return 0;
}

BOOL WINAPI DllMain(HANDLE hModule, DWORD reason, LPVOID lpReserved)
{
    (void) hModule;
    (void) lpReserved;
    if (reason == DLL_PROCESS_ATTACH) {
        if (!g_bc_lock_ready) {
            memset(g_bc_entries, 0, sizeof(g_bc_entries));
            g_bc_total_bytes = 0;
            g_bc_clock = 0;
            InitializeCriticalSection(&g_bc_lock);
            g_bc_lock_ready = 1;
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        pscript_bc_shutdown();
    }
    return TRUE;
}

static void pscript_performance_evaluated(pscript_context *ctx,
        DWORD start, unsigned long native_calls,
        unsigned long native_ms, unsigned long callback_ms,
        unsigned long compile_ms, unsigned long execute_ms, int result)
{
    PScriptPerformanceInfo *info;

    info = &ctx->performance;
    if (!info->enabled) {
        return;
    }
    info->last_result = result;
    info->last_compile_ms = compile_ms;
    info->last_execute_ms = execute_ms;
    info->last_total_ms = pscript_elapsed(start);
    info->last_native_calls = info->native_calls - native_calls;
    info->last_native_ms = info->native_ms - native_ms;
    info->last_callback_ms = info->callback_ms - callback_ms;
    info->evaluations++;
    if (info->last_total_ms > info->max_sync_ms) {
        info->max_sync_ms = info->last_total_ms;
    }
}

static duk_ret_t pscript_require(duk_context *duk);
static duk_ret_t pscript_native_dispatch(duk_context *duk);
duk_bool_t dukky_check_timeout(void *udata);
static int pscript_module_evaluate(pscript_context *ctx, const char *name,
        const char *source, size_t source_length);

static void pscript_copy(char *out, int capacity, const char *value)
{
    size_t length;

    if (out == NULL || capacity <= 0) {
        return;
    }
    if (value == NULL) {
        out[0] = '\0';
        return;
    }
    length = strlen(value);
    if (length >= (size_t) capacity) {
        length = (size_t) capacity - 1;
    }
    memcpy(out, value, length);
    out[length] = '\0';
}

static int pscript_name_copy(const char *source, int source_len,
        char *destination, size_t destination_size, size_t max_length,
        size_t *out_length)
{
    size_t length;

    if (source == NULL || destination == NULL || destination_size < 2) {
        return 0;
    }
    if (source_len < 0) {
        length = strlen(source);
    } else {
        length = (size_t) source_len;
    }
    if (length == 0 || length >= destination_size ||
            length > max_length) {
        return 0;
    }
    memcpy(destination, source, length);
    destination[length] = '\0';
    if (out_length != NULL) {
        *out_length = length;
    }
    return 1;
}

static int pscript_module_name_copy(const char *source, int source_len,
        char *destination, size_t destination_size, size_t *out_length)
{
    return pscript_name_copy(source, source_len, destination,
            destination_size, PSCRIPT_MAX_MODULE_NAME_BYTES, out_length);
}

static int pscript_global_name_copy(const char *source, int source_len,
        char *destination, size_t destination_size, size_t *out_length)
{
    return pscript_name_copy(source, source_len, destination,
            destination_size, PSCRIPT_MAX_GLOBAL_NAME_BYTES, out_length);
}

static int pscript_native_find(pscript_context *ctx, const char *name)
{
    int i;

    if (ctx == NULL || name == NULL) {
        return -1;
    }
    for (i = 0; i < (int) PSCRIPT_MAX_NATIVE_FUNCTIONS; i++) {
        if (ctx->native_functions[i].active &&
                strcmp(ctx->native_functions[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static int pscript_native_free_slot(pscript_context *ctx)
{
    int i;

    if (ctx == NULL) {
        return -1;
    }
    for (i = 0; i < (int) PSCRIPT_MAX_NATIVE_FUNCTIONS; i++) {
        if (!ctx->native_functions[i].active) {
            return i;
        }
    }
    return -1;
}

static int pscript_context_stash_set(pscript_context *ctx)
{
    duk_context *duk;

    if (ctx == NULL || ctx->duk == NULL) {
        return 0;
    }
    duk = ctx->duk;
    duk_push_heap_stash(duk);
    duk_push_pointer(duk, ctx);
    duk_put_prop_string(duk, -2, PSCRIPT_CONTEXT_STASH);
    duk_pop(duk);
    return 1;
}

static duk_ret_t pscript_typed_reserve_safe(duk_context *duk, void *pw)
{
    duk_push_fixed_buffer(duk, (duk_size_t) *(int *) pw);
    return 1;
}

static char *pscript_typed_reserve(void *pw, int capacity)
{
    duk_context *duk;

    if (capacity <= 0 || (unsigned long) capacity > PSCRIPT_MAX_SOURCE_BYTES + 1) {
        return NULL;
    }
    /* Rooted on this native frame, including error and fatal unwinding. */
    duk = (duk_context *) pw;
    if (duk_safe_call(duk, pscript_typed_reserve_safe, &capacity, 0, 1) !=
            DUK_EXEC_SUCCESS) {
        duk_pop(duk);
        return NULL;
    }
    return (char *) duk_get_buffer_data(duk, -1, NULL);
}

static duk_ret_t pscript_typed_dispatch(duk_context *duk,
        pscript_context *ctx, pscript_native_function *native, int count)
{
    PScriptTypedValue args[PSCRIPT_TYPED_MAX_ARGUMENTS];
    PScriptTypedResult result;
    char buffer[256];
    duk_size_t length;
    unsigned long bytes;
    double number;
    int i;
    int rc;
    DWORD start;
    DWORD callback_start;
    unsigned long callback_ms;

    if (count > PSCRIPT_TYPED_MAX_ARGUMENTS || ctx->native_callback_active) {
        return duk_error(duk, DUK_ERR_ERROR, "typed native argument/reentrancy limit");
    }
    memset(args, 0, sizeof(args));
    bytes = 0;
    for (i = 0; i < count; i++) {
        if (duk_is_null_or_undefined(duk, i)) {
            args[i].type = duk_is_null(duk, i) ? PSCRIPT_TYPED_NULL :
                    PSCRIPT_TYPED_UNDEFINED;
        } else if (duk_is_boolean(duk, i)) {
            args[i].type = PSCRIPT_TYPED_BOOL;
            args[i].integer = duk_get_boolean(duk, i);
        } else if (duk_is_number(duk, i)) {
            number = duk_get_number(duk, i);
            if (!(number >= -2147483648.0 && number <= 2147483647.0) ||
                    number != (double) duk_get_int(duk, i)) {
                return duk_error(duk, DUK_ERR_TYPE_ERROR, "typed native requires int32");
            }
            args[i].type = PSCRIPT_TYPED_INT;
            args[i].integer = duk_get_int(duk, i);
        } else if (duk_is_string(duk, i)) {
            args[i].type = PSCRIPT_TYPED_STRING;
            args[i].string = duk_get_lstring(duk, i, &length);
            if (length > PSCRIPT_MAX_SOURCE_BYTES - bytes) {
                return duk_error(duk, DUK_ERR_ERROR, "typed native string limit");
            }
            bytes += (unsigned long) length;
            args[i].length = (int) length;
        } else {
            return duk_error(duk, DUK_ERR_TYPE_ERROR, "typed native requires scalar arguments");
        }
    }
    memset(&result, 0, sizeof(result));
    result.size = sizeof(result);
    result.version = PSCRIPT_TYPED_NATIVE_VERSION;
    result.buffer = buffer;
    result.capacity = sizeof(buffer);
    result.reserve = pscript_typed_reserve;
    result.buffer_pw = duk;
    start = ctx->performance.enabled ? GetTickCount() : 0;
    callback_start = start;
    ctx->native_callback_active = 1;
    rc = native->typed_fn(native->pw, args, count, &result);
    ctx->native_callback_active = 0;
    if (ctx->performance.enabled) {
        callback_ms = pscript_elapsed(callback_start);
        ctx->performance.callback_ms += callback_ms;
        ctx->performance.native_calls++;
        if (ctx->performance.max_callback_name[0] == '\0' ||
                callback_ms > ctx->performance.max_callback_ms) {
            ctx->performance.max_callback_ms = callback_ms;
            pscript_copy(ctx->performance.max_callback_name,
                    sizeof(ctx->performance.max_callback_name), native->name);
        }
        ctx->performance.native_ms += pscript_elapsed(start);
        start = GetTickCount();
    }
    if (rc != 0 || result.size != sizeof(result) ||
            result.version != PSCRIPT_TYPED_NATIVE_VERSION) {
        return duk_error(duk, DUK_ERR_ERROR, "typed native callback failed");
    }
    if (dukky_check_timeout(ctx)) {
        return duk_error(duk, DUK_ERR_ERROR, "typed native callback timeout");
    }
    switch (result.value.type) {
    case PSCRIPT_TYPED_UNDEFINED: duk_push_undefined(duk); break;
    case PSCRIPT_TYPED_NULL: duk_push_null(duk); break;
    case PSCRIPT_TYPED_BOOL: duk_push_boolean(duk, result.value.integer != 0); break;
    case PSCRIPT_TYPED_INT: duk_push_int(duk, result.value.integer); break;
    case PSCRIPT_TYPED_STRING:
        if (result.value.length < 0 ||
                (unsigned long) result.value.length > PSCRIPT_MAX_SOURCE_BYTES ||
                (result.value.string == NULL && result.value.length != 0)) {
            return duk_error(duk, DUK_ERR_ERROR, "typed native result string limit");
        }
        duk_push_lstring(duk, result.value.string != NULL ? result.value.string : "",
                (duk_size_t) result.value.length);
        break;
    default: return duk_error(duk, DUK_ERR_TYPE_ERROR, "typed native result tag");
    }
    if (ctx->performance.enabled) {
        ctx->performance.native_ms += pscript_elapsed(start);
    }
    return 1;
}

static duk_ret_t pscript_native_dispatch(duk_context *duk)
{
    pscript_context *ctx;
    pscript_native_function *native;
    duk_idx_t base;
    const char *name;
    const char *args_json;
    duk_size_t args_bytes;
    char native_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    char old_output[256];
    char *output;
    int output_capacity;
    int native_index;
    int args_len;
    int out_len;
    int callback_rc;
    int i;
    DWORD dispatch_start;
    DWORD callback_start;
    unsigned long callback_ms;

    if (duk == NULL) {
        return 0;
    }
    base = duk_get_top(duk);
    native_name[0] = '\0';
    duk_push_current_function(duk);
    if (!duk_get_prop_string(duk, -1, PSCRIPT_NATIVE_NAME_PROP) ||
            !duk_is_string(duk, -1)) {
        duk_set_top(duk, base);
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback name is missing");
    }
    name = duk_get_string(duk, -1);
    if (!pscript_global_name_copy(name, -1, native_name,
            sizeof(native_name), NULL)) {
        duk_set_top(duk, base);
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback name is invalid");
    }
    duk_set_top(duk, base);

    duk_push_heap_stash(duk);
    if (!duk_get_prop_string(duk, -1, PSCRIPT_CONTEXT_STASH)) {
        duk_set_top(duk, base);
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback context is missing");
    }
    ctx = (pscript_context *) duk_get_pointer(duk, -1);
    duk_set_top(duk, base);
    if (ctx == NULL || ctx->duk != duk || ctx->poisoned) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback context is invalid");
    }
    native_index = (int) duk_get_current_magic(duk);
    if (native_index < 0 ||
            native_index >= (int) PSCRIPT_MAX_NATIVE_FUNCTIONS ||
            !ctx->native_functions[native_index].active ||
            strcmp(ctx->native_functions[native_index].name, native_name) != 0) {
        native_index = pscript_native_find(ctx, native_name);
    }
    if (native_index < 0) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback is not registered");
    }
    native = &ctx->native_functions[native_index];
    if (native->typed_fn != NULL) {
        return pscript_typed_dispatch(duk, ctx, native, (int) base);
    }
    if (native->fn == NULL) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback is unavailable");
    }

    dispatch_start = ctx->performance.enabled ? GetTickCount() : 0;

    duk_push_array(duk);
    for (i = 0; i < (int) base; i++) {
        duk_dup(duk, i);
        duk_put_prop_index(duk, base, (duk_uarridx_t) i);
    }
    duk_json_encode(duk, base);
    if (!duk_is_string(duk, base)) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback arguments are not JSON");
    }
    args_json = duk_get_lstring(duk, base, &args_bytes);
    if (args_json == NULL) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback arguments are empty");
    }
    if (args_bytes > 2147483647UL ||
            (!native->large_args && args_bytes > PSCRIPT_MAX_SOURCE_BYTES)) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback arguments are too large");
    }
    args_len = (int) args_bytes;

    output_capacity = (int) native->result_capacity;
    output = old_output;
    if (output_capacity > (int) sizeof(old_output)) {
        /* Engine-owned, rooted until native dispatch returns, including
         * callback errors/timeout/fatal unwinding. No CRT leak on longjmp. */
        output = (char *) duk_push_fixed_buffer(duk,
                (duk_size_t) output_capacity);
    }
    output[0] = '\0';
    out_len = -1;
    callback_start = ctx->performance.enabled ? GetTickCount() : 0;
    callback_rc = native->fn(native->pw, args_json, args_len, output,
            output_capacity, &out_len);
    if (ctx->performance.enabled) {
        callback_ms = pscript_elapsed(callback_start);
        ctx->performance.callback_ms += callback_ms;
        ctx->performance.native_calls++;
        if (ctx->performance.max_callback_name[0] == '\0' ||
                callback_ms > ctx->performance.max_callback_ms) {
            ctx->performance.max_callback_ms = callback_ms;
            pscript_copy(ctx->performance.max_callback_name,
                    sizeof(ctx->performance.max_callback_name), native_name);
        }
        /* Include failed callbacks, before Duktape throws out of dispatch. */
        ctx->performance.native_ms += pscript_elapsed(dispatch_start);
        dispatch_start = GetTickCount();
    }
    if (callback_rc != 0) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback '%s' failed", native_name);
    }
    if (out_len < 0 || out_len >= output_capacity) {
        return duk_error(duk, DUK_ERR_ERROR,
                "native callback JSON result is invalid");
    }
    output[out_len] = '\0';
    duk_push_lstring(duk, output, (duk_size_t) out_len);
    duk_json_decode(duk, -1);
    if (ctx->performance.enabled) {
        ctx->performance.native_ms += pscript_elapsed(dispatch_start);
    }
    return 1;
}

static int pscript_module_wrapper(const char *source, size_t source_len,
        char **out_source, size_t *out_length)
{
    static const char prefix[] =
            "(function(module, exports, require) {\n";
    static const char suffix[] = "\n})";
    char *wrapper;
    size_t prefix_len;
    size_t suffix_len;
    size_t total;

    if (source == NULL || out_source == NULL || out_length == NULL) {
        return 0;
    }
    prefix_len = sizeof(prefix) - 1;
    suffix_len = sizeof(suffix) - 1;
    if (source_len > (size_t) -1 - prefix_len ||
            source_len + prefix_len > (size_t) -1 - suffix_len ||
            source_len + prefix_len + suffix_len == (size_t) -1) {
        return 0;
    }
    total = prefix_len + source_len + suffix_len;
    wrapper = (char *) malloc(total + 1);
    if (wrapper == NULL) {
        return 0;
    }
    memcpy(wrapper, prefix, prefix_len);
    memcpy(wrapper + prefix_len, source, source_len);
    memcpy(wrapper + prefix_len + source_len, suffix, suffix_len);
    wrapper[total] = '\0';
    *out_source = wrapper;
    *out_length = total;
    return 1;
}

static int pscript_modules_ensure(pscript_context *ctx)
{
    duk_context *duk;

    if (ctx == NULL || ctx->duk == NULL) {
        return 0;
    }
    duk = ctx->duk;
    duk_set_top(duk, 0);
    duk_get_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    if (duk_is_object(duk, -1)) {
        duk_pop(duk);
        duk_get_global_string(duk, PSCRIPT_REQUIRE_GLOBAL);
        if (!duk_is_callable(duk, -1)) {
            duk_pop(duk);
            duk_push_c_function(duk, pscript_require, 1);
            duk_put_global_string(duk, PSCRIPT_REQUIRE_GLOBAL);
        } else {
            duk_pop(duk);
        }
        duk_push_heap_stash(duk);
        duk_push_pointer(duk, ctx);
        duk_put_prop_string(duk, -2, PSCRIPT_CONTEXT_STASH);
        duk_pop(duk);
        return 1;
    }
    duk_pop(duk);
    duk_push_bare_object(duk);
    duk_put_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    duk_push_c_function(duk, pscript_require, 1);
    duk_put_global_string(duk, PSCRIPT_REQUIRE_GLOBAL);
    duk_push_heap_stash(duk);
    duk_push_pointer(duk, ctx);
    duk_put_prop_string(duk, -2, PSCRIPT_CONTEXT_STASH);
    duk_pop(duk);
    return 1;
}

static void pscript_module_remove_at(pscript_context *ctx, const char *name,
        duk_idx_t base)
{
    duk_context *duk;

    if (ctx == NULL || ctx->duk == NULL || name == NULL) {
        return;
    }
    duk = ctx->duk;
    duk_set_top(duk, base);
    duk_get_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    if (duk_is_object(duk, -1)) {
        duk_del_prop_string(duk, -1, name);
    }
    duk_set_top(duk, base);
    if (ctx->module_count > 0) {
        ctx->module_count--;
    }
}

static int pscript_module_cached_export(pscript_context *ctx,
        const char *name, duk_idx_t base)
{
    duk_context *duk;

    if (ctx == NULL || ctx->duk == NULL || name == NULL) {
        return 0;
    }
    duk = ctx->duk;
    duk_get_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    if (!duk_is_object(duk, -1) ||
            !duk_get_prop_string(duk, -1, name) ||
            !duk_is_object(duk, -1)) {
        duk_set_top(duk, base);
        return 0;
    }
    duk_get_prop_string(duk, -1, "exports");
    duk_remove(duk, base);
    duk_remove(duk, base);
    return 1;
}

static duk_ret_t pscript_require(duk_context *duk)
{
    pscript_context *ctx;
    const char *name;
    char *source;
    int source_len;
    int rc;
    duk_idx_t base;

    if (duk == NULL || !duk_is_string(duk, 0)) {
        return duk_error(duk, DUK_ERR_TYPE_ERROR,
                "module name must be a string");
    }
    name = duk_get_string(duk, 0);
    if (name == NULL || strlen(name) == 0 ||
            strlen(name) > PSCRIPT_MAX_MODULE_NAME_BYTES) {
        return duk_error(duk, DUK_ERR_ERROR, "invalid module name");
    }
    base = duk_get_top(duk);
    duk_get_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    if (duk_is_object(duk, -1) &&
            duk_get_prop_string(duk, -1, name) &&
            duk_is_object(duk, -1)) {
        duk_get_prop_string(duk, -1, "exports");
        duk_remove(duk, base);
        duk_remove(duk, base);
        return 1;
    }
    duk_set_top(duk, base);

    duk_push_heap_stash(duk);
    duk_get_prop_string(duk, -1, PSCRIPT_CONTEXT_STASH);
    ctx = (pscript_context *) duk_get_pointer(duk, -1);
    duk_set_top(duk, base);
    if (ctx == NULL || ctx->source_fn == NULL) {
        return duk_error(duk, DUK_ERR_ERROR,
                "module is not loaded");
    }

    source = NULL;
    source_len = 0;
    rc = ctx->source_fn(ctx->source_pw, name, &source, &source_len);
    if (rc != 0 || source == NULL || source_len < 0) {
        if (source != NULL && ctx->source_free_fn != NULL) {
            ctx->source_free_fn(ctx->source_pw, source);
        }
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module source provider failed");
        return duk_error(duk, DUK_ERR_ERROR,
                "module source unavailable");
    }
    rc = pscript_module_evaluate(ctx, name, source,
            (size_t) source_len);
    if (ctx->source_free_fn != NULL) {
        ctx->source_free_fn(ctx->source_pw, source);
    }
    if (rc != PSCRIPT_OK) {
        return duk_error(duk, DUK_ERR_ERROR, "%s", ctx->error);
    }
    return 1;
}

static int pscript_memory_reserve(pscript_context *ctx, size_t amount)
{
    unsigned long add;

    if (ctx == NULL) {
        return 0;
    }
    add = (amount > 0xffffffffUL) ? 0xffffffffUL : (unsigned long) amount;
    if (amount > 0xffffffffUL ||
            ctx->memory_used > ctx->memory_limit ||
            add > ctx->memory_limit - ctx->memory_used) {
        ctx->memory_limited = 1;
        return 0;
    }
    return 1;
}

static void pscript_add_memory(pscript_context *ctx, size_t amount)
{
    unsigned long add;

    if (ctx == NULL) {
        return;
    }
    add = (amount > 0xffffffffUL) ? 0xffffffffUL : (unsigned long) amount;
    if (ctx->memory_used > 0xffffffffUL - add) {
        ctx->memory_used = 0xffffffffUL;
    } else {
        ctx->memory_used += add;
    }
    if (ctx->memory_used > ctx->peak_memory_used) {
        ctx->peak_memory_used = ctx->memory_used;
    }
}

static void pscript_sub_memory(pscript_context *ctx, size_t amount)
{
    unsigned long sub;

    if (ctx == NULL) {
        return;
    }
    sub = (amount > 0xffffffffUL) ? 0xffffffffUL : (unsigned long) amount;
    if (sub >= ctx->memory_used) {
        ctx->memory_used = 0;
    } else {
        ctx->memory_used -= sub;
    }
}

static void *pscript_alloc(void *udata, duk_size_t size)
{
    pscript_context *ctx;
    pscript_alloc_header *header;
    size_t bytes;
    size_t total;

    ctx = (pscript_context *) udata;
    bytes = (size_t) size;
    if (bytes > (size_t) -1 - sizeof(*header)) {
        return NULL;
    }
    total = sizeof(*header) + bytes;
    if (!pscript_memory_reserve(ctx, sizeof(header->bytes) + bytes)) {
        return NULL;
    }
    header = (ctx != NULL && ctx->arena != NULL) ?
            (pscript_alloc_header *) pscript_arena_alloc(ctx->arena, total) :
            (pscript_alloc_header *) malloc(total);
    if (header == NULL) {
        return NULL;
    }
    header->bytes = bytes;
    pscript_add_memory(ctx, sizeof(header->bytes) + bytes);
    return (void *) (header + 1);
}

static void *pscript_realloc(void *udata, void *ptr, duk_size_t size)
{
    pscript_context *ctx;
    pscript_alloc_header *old_header;
    pscript_alloc_header *new_header;
    size_t old_bytes;
    size_t new_bytes;
    size_t old_total;
    size_t new_total;

    ctx = (pscript_context *) udata;
    if (ptr == NULL) {
        return pscript_alloc(udata, size);
    }
    old_header = ((pscript_alloc_header *) ptr) - 1;
    old_bytes = old_header->bytes;
    new_bytes = (size_t) size;
    if (new_bytes > (size_t) -1 - sizeof(*new_header)) {
        return NULL;
    }
    old_total = sizeof(old_header->bytes) + old_bytes;
    new_total = sizeof(new_header->bytes) + new_bytes;
    if (new_bytes == 0) {
        if (ctx != NULL && ctx->arena != NULL) {
            pscript_arena_free(ctx->arena, old_header);
        } else {
            free(old_header);
        }
        pscript_sub_memory(ctx, old_total);
        return NULL;
    }
    if (new_total > old_total &&
            !pscript_memory_reserve(ctx, new_total - old_total)) {
        return NULL;
    }
    new_header = (ctx != NULL && ctx->arena != NULL) ?
            (pscript_alloc_header *) pscript_arena_realloc(ctx->arena,
                    old_header, sizeof(*new_header) + new_bytes) :
            (pscript_alloc_header *) realloc(old_header,
                    sizeof(*new_header) + new_bytes);
    if (new_header == NULL) {
        return NULL;
    }
    new_header->bytes = new_bytes;
    if (new_total > old_total) {
        pscript_add_memory(ctx, new_total - old_total);
    } else if (old_total > new_total) {
        pscript_sub_memory(ctx, old_total - new_total);
    }
    return (void *) (new_header + 1);
}

static void pscript_free(void *udata, void *ptr)
{
    pscript_context *ctx;
    pscript_alloc_header *header;
    size_t total;

    ctx = (pscript_context *) udata;
    if (ptr == NULL) {
        return;
    }
    header = ((pscript_alloc_header *) ptr) - 1;
    total = sizeof(header->bytes) + header->bytes;
    pscript_sub_memory(ctx, total);
    if (ctx != NULL && ctx->arena != NULL) {
        pscript_arena_free(ctx->arena, header);
    } else {
        free(header);
    }
}

/* Called by Duktape's NetSurf custom configuration at interrupt points. */
duk_bool_t dukky_check_timeout(void *udata)
{
    pscript_context *ctx;

    ctx = (pscript_context *) udata;
    if (ctx == NULL || ctx->budget_ms == 0 || ctx->deadline == 0) {
        return 0;
    }
    if ((LONG) (GetTickCount() - ctx->deadline) >= 0) {
        ctx->timed_out = 1;
        return 1;
    }
    return 0;
}

static void pscript_fatal(void *udata, const char *message)
{
    pscript_context *ctx;

    ctx = (pscript_context *) udata;
    if (ctx != NULL) {
        if (ctx->memory_limited) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "JavaScript memory limit exceeded");
        } else {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    (message != NULL) ? message : "Duktape fatal error");
        }
        if (ctx->fatal_jmp_active) {
            longjmp(ctx->fatal_jmp, 1);
        }
    }
    /* Duktape requires a fatal handler not to return. This path means the
     * wrapper was called outside its protected create/evaluate window. */
    ExitThread(1);
}

PSCRIPT_API unsigned long PScript_AbiVersion(void)
{
    return PSCRIPT_ABI_VERSION;
}

PSCRIPT_API HANDLE PScript_Create(unsigned long budget_ms)
{
    return PScript_CreateEx(budget_ms, 0);
}

PSCRIPT_API HANDLE PScript_CreateEx(unsigned long budget_ms,
        unsigned long memory_limit_bytes)
{
    pscript_context *ctx;
    DWORD start;

    start = GetTickCount();
    ctx = (pscript_context *) malloc(sizeof(*ctx));
    if (ctx == NULL) {
        return NULL;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->budget_ms = (budget_ms == 0) ? PSCRIPT_DEFAULT_BUDGET_MS : budget_ms;
    ctx->memory_limit = (memory_limit_bytes == 0) ?
            PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES : memory_limit_bytes;
    ctx->arena = pscript_arena_create(ctx->memory_limit);
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        pscript_arena_destroy(ctx->arena);
        free(ctx);
        return NULL;
    }
    ctx->duk = duk_create_heap(pscript_alloc, pscript_realloc, pscript_free,
            ctx, pscript_fatal);
    ctx->fatal_jmp_active = 0;
    if (ctx->duk == NULL) {
        pscript_arena_destroy(ctx->arena);
        free(ctx);
        return NULL;
    }
    ctx->performance.create_ms = pscript_elapsed(start);
    return (HANDLE) ctx;
}

PSCRIPT_API int PScript_SetPerformanceEnabled(HANDLE hScript, int enabled)
{
    pscript_context *ctx;
    unsigned long create_ms;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->fatal_jmp_active || (enabled != 0 && enabled != 1)) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    create_ms = ctx->performance.create_ms;
    memset(&ctx->performance, 0, sizeof(ctx->performance));
    ctx->performance.create_ms = create_ms;
    ctx->performance.enabled = enabled;
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_GetPerformanceInfo(HANDLE hScript,
        PScriptPerformanceInfo *out_info)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || out_info == NULL ||
            out_info->size < sizeof(*out_info) ||
            out_info->version != PSCRIPT_PERFORMANCE_VERSION ||
            ctx->fatal_jmp_active) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    memcpy(out_info, &ctx->performance, sizeof(*out_info));
    out_info->size = sizeof(*out_info);
    out_info->version = PSCRIPT_PERFORMANCE_VERSION;
    return PSCRIPT_OK;
}

PSCRIPT_API void PScript_Destroy(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || (ctx->native_callback_active && !ctx->poisoned)) {
        return;
    }
    if (ctx->duk != NULL && !ctx->poisoned) {
        duk_destroy_heap(ctx->duk);
    }
    pscript_arena_destroy(ctx->arena);
    free(ctx);
}

PSCRIPT_API int PScript_Evaluate(HANDLE hScript, const char *source,
        int source_len)
{
    pscript_context *ctx;
    size_t length;
    int rc;
    const char *text;
    DWORD start;
    DWORD phase_start;
    unsigned long native_calls;
    unsigned long native_ms;
    unsigned long callback_ms;
    unsigned long compile_ms;
    unsigned long execute_ms;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active || source == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (source_len < 0) {
        length = strlen(source);
    } else {
        length = (size_t) source_len;
    }
    if (length > PSCRIPT_MAX_SOURCE_BYTES) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "source exceeds PSCRIPT_MAX_SOURCE_BYTES");
        ctx->result[0] = '\0';
        return PSCRIPT_ERROR_SOURCE_TOO_LARGE;
    }

    ctx->result[0] = '\0';
    ctx->error[0] = '\0';
    ctx->timed_out = 0;
    ctx->memory_limited = 0;
    ctx->evaluations++;
    start = ctx->performance.enabled ? GetTickCount() : 0;
    native_calls = ctx->performance.native_calls;
    native_ms = ctx->performance.native_ms;
    callback_ms = ctx->performance.callback_ms;
    compile_ms = 0;
    execute_ms = 0;
    ctx->deadline = (ctx->budget_ms == 0) ? 0 :
            GetTickCount() + ctx->budget_ms;
    duk_set_top(ctx->duk, 0);
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        ctx->poisoned = 1;
        ctx->duk = NULL;
        ctx->deadline = 0;
        pscript_performance_evaluated(ctx, start, native_calls,
                native_ms, callback_ms, 0, 0, PSCRIPT_ERROR_FATAL);
        return PSCRIPT_ERROR_FATAL;
    }
    if (g_bc_lock_ready && length >= PSCRIPT_BC_MIN_SOURCE_BYTES) {
        unsigned long bc_hash[4];
        pscript_bc_entry *bc_entry;

        pscript_bc_hash(source, length, bc_hash);
        bc_entry = pscript_bc_acquire(source, length, bc_hash);
        if (bc_entry != NULL) {
            pscript_bc_load_args load_args;

            load_args.bytecode = bc_entry->bytecode;
            load_args.bytecode_len = bc_entry->bytecode_len;
            phase_start = ctx->performance.enabled ? GetTickCount() : 0;
            rc = duk_safe_call(ctx->duk, pscript_load_bc_safe, &load_args,
                    0, 1);
            pscript_bc_release(bc_entry);
            /* Fall back to normal source compilation if bytecode load fails
             * for any non-memory, non-timeout reason. */
            if (rc != 0 && !ctx->memory_limited && !ctx->timed_out) {
                duk_set_top(ctx->duk, 0);
                rc = duk_pcompile_lstring(ctx->duk, DUK_COMPILE_EVAL,
                        source, (duk_size_t) length);
            }
            if (ctx->performance.enabled) {
                compile_ms = pscript_elapsed(phase_start);
            }
            if (rc == 0 && ctx->budget_ms != 0 && dukky_check_timeout(ctx)) {
                rc = 1;
            }
            if (rc == 0) {
                phase_start = ctx->performance.enabled ? GetTickCount() : 0;
                duk_push_global_object(ctx->duk);
                rc = duk_pcall_method(ctx->duk, 0);
                if (ctx->performance.enabled) {
                    execute_ms = pscript_elapsed(phase_start);
                }
            }
        } else {
            phase_start = ctx->performance.enabled ? GetTickCount() : 0;
            rc = duk_pcompile_lstring(ctx->duk, DUK_COMPILE_EVAL,
                    source, (duk_size_t) length);
            if (ctx->performance.enabled) {
                compile_ms = pscript_elapsed(phase_start);
            }
            if (rc == 0) {
                if (ctx->memory_limit > ctx->memory_used &&
                        (ctx->memory_limit - ctx->memory_used) >=
                        (unsigned long) length + 131072UL &&
                        (ctx->budget_ms == 0 ||
                        (LONG) (ctx->deadline - GetTickCount()) >= 200L)) {
                    pscript_bc_dump_args dump_args;
                    int saved_memory_limited;
                    int saved_timed_out;
                    int dump_rc;

                    dump_args.bytecode = NULL;
                    dump_args.bytecode_len = 0;
                    saved_memory_limited = ctx->memory_limited;
                    saved_timed_out = ctx->timed_out;
                    duk_dup_top(ctx->duk);
                    dump_rc = duk_safe_call(ctx->duk, pscript_dump_bc_safe,
                            &dump_args, 1, 0);
                    if (dump_rc != 0) {
                        ctx->memory_limited = saved_memory_limited;
                        ctx->timed_out = saved_timed_out;
                        if (dump_args.bytecode != NULL) {
                            free(dump_args.bytecode);
                            dump_args.bytecode = NULL;
                        }
                    } else if (dump_args.bytecode != NULL) {
                        pscript_bc_store(source, length, bc_hash,
                                dump_args.bytecode, dump_args.bytecode_len);
                    }
                }
                if (ctx->budget_ms != 0 && dukky_check_timeout(ctx)) {
                    rc = 1;
                }
                if (rc == 0) {
                    phase_start = ctx->performance.enabled ? GetTickCount() : 0;
                    duk_push_global_object(ctx->duk);
                    rc = duk_pcall_method(ctx->duk, 0);
                    if (ctx->performance.enabled) {
                        execute_ms = pscript_elapsed(phase_start);
                    }
                }
            }
        }
    } else if (ctx->performance.enabled) {
        /* Exactly mirror duk_eval_raw, including its explicit global this.
         * Default callers retain the original peval path unchanged. */
        phase_start = GetTickCount();
        rc = duk_pcompile_lstring(ctx->duk, DUK_COMPILE_EVAL,
                source, (duk_size_t) length);
        compile_ms = pscript_elapsed(phase_start);
        if (rc == 0) {
            phase_start = GetTickCount();
            duk_push_global_object(ctx->duk);
            rc = duk_pcall_method(ctx->duk, 0);
            execute_ms = pscript_elapsed(phase_start);
        }
    } else {
        rc = duk_peval_lstring(ctx->duk, source, (duk_size_t) length);
    }
    ctx->fatal_jmp_active = 0;
    ctx->deadline = 0;
    if (rc != 0) {
        if (ctx->memory_limited) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "JavaScript memory limit exceeded");
            rc = PSCRIPT_ERROR_MEMORY_LIMIT;
        } else {
            text = duk_safe_to_string(ctx->duk, -1);
            if (ctx->timed_out) {
                pscript_copy(ctx->error, sizeof(ctx->error),
                        "JavaScript execution timeout");
                rc = PSCRIPT_ERROR_TIMEOUT;
            } else {
                pscript_copy(ctx->error, sizeof(ctx->error), text);
                rc = PSCRIPT_ERROR_EVALUATION;
            }
        }
        duk_set_top(ctx->duk, 0);
        pscript_performance_evaluated(ctx, start, native_calls,
                native_ms, callback_ms, compile_ms, execute_ms, rc);
        return rc;
    }
    text = duk_safe_to_string(ctx->duk, -1);
    pscript_copy(ctx->result, sizeof(ctx->result), text);
    duk_set_top(ctx->duk, 0);
    pscript_performance_evaluated(ctx, start, native_calls,
            native_ms, callback_ms, compile_ms, execute_ms, PSCRIPT_OK);
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_PrecompileToCache(HANDLE hScript, const char *source,
        int source_len)
{
    pscript_context *ctx;
    size_t length;
    unsigned long bc_hash[4];
    pscript_bc_entry *bc_entry;
    int rc;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active || source == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (source_len < 0) {
        length = strlen(source);
    } else {
        length = (size_t) source_len;
    }
    if (length > PSCRIPT_MAX_SOURCE_BYTES) {
        return PSCRIPT_ERROR_SOURCE_TOO_LARGE;
    }
    if (!g_bc_lock_ready || length < PSCRIPT_BC_MIN_SOURCE_BYTES) {
        return PSCRIPT_OK;
    }
    pscript_bc_hash(source, length, bc_hash);
    bc_entry = pscript_bc_acquire(source, length, bc_hash);
    if (bc_entry != NULL) {
        pscript_bc_release(bc_entry);
        return PSCRIPT_OK;
    }
    ctx->result[0] = '\0';
    ctx->error[0] = '\0';
    ctx->timed_out = 0;
    ctx->memory_limited = 0;
    ctx->deadline = (ctx->budget_ms != 0) ?
            (GetTickCount() + ctx->budget_ms) : 0;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        ctx->poisoned = 1;
        ctx->duk = NULL;
        ctx->deadline = 0;
        return PSCRIPT_ERROR_FATAL;
    }
    rc = duk_pcompile_lstring(ctx->duk, DUK_COMPILE_EVAL, source,
            (duk_size_t) length);
    if (rc == 0) {
        pscript_bc_dump_args dump_args;
        int saved_memory_limited;
        int saved_timed_out;
        int dump_rc;

        dump_args.bytecode = NULL;
        dump_args.bytecode_len = 0;
        saved_memory_limited = ctx->memory_limited;
        saved_timed_out = ctx->timed_out;
        duk_dup_top(ctx->duk);
        dump_rc = duk_safe_call(ctx->duk, pscript_dump_bc_safe,
                &dump_args, 1, 0);
        if (dump_rc != 0) {
            ctx->memory_limited = saved_memory_limited;
            ctx->timed_out = saved_timed_out;
            if (dump_args.bytecode != NULL) {
                free(dump_args.bytecode);
                dump_args.bytecode = NULL;
            }
        } else if (dump_args.bytecode != NULL) {
            pscript_bc_store(source, length, bc_hash,
                    dump_args.bytecode, dump_args.bytecode_len);
        }
    }
    duk_set_top(ctx->duk, 0);
    ctx->fatal_jmp_active = 0;
    ctx->deadline = 0;
    if (rc != 0) {
        if (ctx->memory_limited) {
            return PSCRIPT_ERROR_MEMORY_LIMIT;
        }
        if (ctx->timed_out) {
            return PSCRIPT_ERROR_TIMEOUT;
        }
        return PSCRIPT_ERROR_EVALUATION;
    }
    return PSCRIPT_OK;
}

#define PSCRIPT_BC_FILE_MAGIC       0x43425350UL /* "PSBC" */
#define PSCRIPT_BC_FILE_FORMAT_VER  1UL
#define PSCRIPT_BC_FILE_HEADER_SIZE 64UL
#define PSCRIPT_BC_FILE_ENTRY_SIZE  24UL

static unsigned long pscript_bc_arch_flags(void)
{
    unsigned long flags = 0;
#ifdef _WIN32_WCE
    flags |= 1UL;
#endif
#ifdef _DEBUG
    flags |= 2UL;
#endif
    flags |= ((unsigned long) sizeof(void *) & 0x3FUL) << 2;
    flags |= ((unsigned long) sizeof(double) & 0xFFUL) << 8;
    return flags;
}

static void pscript_bc_put32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char) (v & 0xFFUL);
    p[1] = (unsigned char) ((v >> 8) & 0xFFUL);
    p[2] = (unsigned char) ((v >> 16) & 0xFFUL);
    p[3] = (unsigned char) ((v >> 24) & 0xFFUL);
}

static unsigned long pscript_bc_get32(const unsigned char *p)
{
    return (unsigned long) p[0] |
            ((unsigned long) p[1] << 8) |
            ((unsigned long) p[2] << 16) |
            ((unsigned long) p[3] << 24);
}

static int pscript_bc_utf8_to_wide(const char *path_utf8, WCHAR *out,
        int out_cap)
{
    int n;

    if (path_utf8 == NULL || path_utf8[0] == '\0' || out == NULL || out_cap < 2) {
        return 0;
    }
    n = MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, out, out_cap);
    return (n > 1 && n <= out_cap) ? n : 0;
}

PSCRIPT_API int PScript_SaveStaticCache(const char *path_utf8,
        const char *const *sources, int source_count)
{
    WCHAR wide_path[MAX_PATH];
    WCHAR tmp_path[MAX_PATH];
    unsigned long *src_lens = NULL;
    unsigned long *src_hashes = NULL;
    unsigned long *bc_lens = NULL;
    unsigned char **bc_ptrs = NULL;
    unsigned long total_payload = 0;
    unsigned long cached_count = 0;
    unsigned long file_size;
    unsigned char *file_buf = NULL;
    unsigned char *table_p;
    unsigned char *payload_p;
    unsigned long integrity[4];
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD written = 0;
    int wide_len;
    int i;
    int rc = PSCRIPT_ERROR_EVALUATION;

    if (!g_bc_lock_ready || sources == NULL || source_count <= 0 ||
            source_count > PSCRIPT_BC_MAX_ENTRIES) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    wide_len = pscript_bc_utf8_to_wide(path_utf8, wide_path, MAX_PATH);
    if (wide_len <= 0 || wide_len + 4 >= MAX_PATH) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    wcscpy(tmp_path, wide_path);
    wcscat(tmp_path, L".tmp");

    src_lens = (unsigned long *) calloc((size_t) source_count, sizeof(unsigned long));
    src_hashes = (unsigned long *) calloc((size_t) source_count * 4U, sizeof(unsigned long));
    bc_lens = (unsigned long *) calloc((size_t) source_count, sizeof(unsigned long));
    bc_ptrs = (unsigned char **) calloc((size_t) source_count, sizeof(unsigned char *));
    if (src_lens == NULL || src_hashes == NULL || bc_lens == NULL || bc_ptrs == NULL) {
        rc = PSCRIPT_ERROR_MEMORY_LIMIT;
        goto cleanup;
    }

    for (i = 0; i < source_count; i++) {
        size_t len;
        unsigned long hash[4];

        if (sources[i] == NULL) {
            continue;
        }
        len = strlen(sources[i]);
        if (len > PSCRIPT_MAX_SOURCE_BYTES) {
            rc = PSCRIPT_ERROR_SOURCE_TOO_LARGE;
            goto cleanup;
        }
        pscript_bc_hash(sources[i], len, hash);
        src_lens[i] = (unsigned long) len;
        src_hashes[i * 4 + 0] = hash[0];
        src_hashes[i * 4 + 1] = hash[1];
        src_hashes[i * 4 + 2] = hash[2];
        src_hashes[i * 4 + 3] = hash[3];
        if (len >= PSCRIPT_BC_MIN_SOURCE_BYTES) {
            pscript_bc_entry *entry;
            unsigned char *copy;

            entry = pscript_bc_acquire(sources[i], len, hash);
            if (entry == NULL) {
                /* Conditional bootstrap stages may be skipped by a session;
                 * record source hash with bc_len=0 and save compiled stages. */
                continue;
            }
            if (entry->bytecode == NULL || entry->bytecode_len == 0 ||
                    entry->bytecode_len > PSCRIPT_BC_MAX_ENTRY_BYTES ||
                    entry->bytecode_len > PSCRIPT_BC_MAX_TOTAL_BYTES - total_payload) {
                pscript_bc_release(entry);
                rc = PSCRIPT_ERROR_MEMORY_LIMIT;
                goto cleanup;
            }
            copy = (unsigned char *) malloc(entry->bytecode_len);
            if (copy == NULL) {
                pscript_bc_release(entry);
                rc = PSCRIPT_ERROR_MEMORY_LIMIT;
                goto cleanup;
            }
            memcpy(copy, entry->bytecode, entry->bytecode_len);
            bc_ptrs[i] = copy;
            bc_lens[i] = (unsigned long) entry->bytecode_len;
            total_payload += (unsigned long) entry->bytecode_len;
            cached_count++;
            pscript_bc_release(entry);
        }
    }
    if (cached_count == 0) {
        rc = PSCRIPT_ERROR_EVALUATION;
        goto cleanup;
    }

    file_size = PSCRIPT_BC_FILE_HEADER_SIZE +
            (unsigned long) source_count * PSCRIPT_BC_FILE_ENTRY_SIZE +
            total_payload;
    if (file_size > PSCRIPT_BC_MAX_TOTAL_BYTES) {
        rc = PSCRIPT_ERROR_MEMORY_LIMIT;
        goto cleanup;
    }
    file_buf = (unsigned char *) calloc(1, (size_t) file_size);
    if (file_buf == NULL) {
        rc = PSCRIPT_ERROR_MEMORY_LIMIT;
        goto cleanup;
    }
    pscript_bc_put32(file_buf + 0, PSCRIPT_BC_FILE_MAGIC);
    pscript_bc_put32(file_buf + 4, PSCRIPT_BC_FILE_FORMAT_VER);
    pscript_bc_put32(file_buf + 8, PSCRIPT_ABI_VERSION);
    pscript_bc_put32(file_buf + 12, (unsigned long) DUK_VERSION);
    pscript_bc_put32(file_buf + 16, pscript_bc_arch_flags());
    pscript_bc_put32(file_buf + 20, (unsigned long) source_count);
    pscript_bc_put32(file_buf + 24, total_payload);
    pscript_bc_put32(file_buf + 28, cached_count);

    table_p = file_buf + PSCRIPT_BC_FILE_HEADER_SIZE;
    payload_p = table_p + (unsigned long) source_count * PSCRIPT_BC_FILE_ENTRY_SIZE;
    for (i = 0; i < source_count; i++) {
        unsigned char *e = table_p + (unsigned long) i * PSCRIPT_BC_FILE_ENTRY_SIZE;
        pscript_bc_put32(e + 0, src_lens[i]);
        pscript_bc_put32(e + 4, src_hashes[i * 4 + 0]);
        pscript_bc_put32(e + 8, src_hashes[i * 4 + 1]);
        pscript_bc_put32(e + 12, src_hashes[i * 4 + 2]);
        pscript_bc_put32(e + 16, src_hashes[i * 4 + 3]);
        pscript_bc_put32(e + 20, bc_lens[i]);
        if (bc_lens[i] > 0 && bc_ptrs[i] != NULL) {
            memcpy(payload_p, bc_ptrs[i], (size_t) bc_lens[i]);
            payload_p += bc_lens[i];
        }
    }
    /* Bytes [32..47] are zero; compute 128-bit digest over entire buffer. */
    pscript_bc_hash((const char *) file_buf, (size_t) file_size, integrity);
    pscript_bc_put32(file_buf + 32, integrity[0]);
    pscript_bc_put32(file_buf + 36, integrity[1]);
    pscript_bc_put32(file_buf + 40, integrity[2]);
    pscript_bc_put32(file_buf + 44, integrity[3]);

    file = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        rc = PSCRIPT_ERROR_EVALUATION;
        goto cleanup;
    }
    if (!WriteFile(file, file_buf, (DWORD) file_size, &written, NULL) ||
            written != (DWORD) file_size) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        (void) DeleteFileW(tmp_path);
        rc = PSCRIPT_ERROR_EVALUATION;
        goto cleanup;
    }
    (void) FlushFileBuffers(file);
    CloseHandle(file);
    file = INVALID_HANDLE_VALUE;
    (void) DeleteFileW(wide_path);
    if (!MoveFileW(tmp_path, wide_path)) {
        (void) DeleteFileW(tmp_path);
        rc = PSCRIPT_ERROR_EVALUATION;
        goto cleanup;
    }
    rc = PSCRIPT_OK;

cleanup:
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    free(file_buf);
    if (bc_ptrs != NULL) {
        for (i = 0; i < source_count; i++) {
            free(bc_ptrs[i]);
        }
        free(bc_ptrs);
    }
    free(bc_lens);
    free(src_hashes);
    free(src_lens);
    return rc;
}

PSCRIPT_API int PScript_LoadStaticCache(const char *path_utf8,
        const char *const *sources, int source_count)
{
    WCHAR wide_path[MAX_PATH];
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD file_size;
    DWORD high_size = 0;
    DWORD got = 0;
    unsigned char *file_buf = NULL;
    unsigned long stored_hash[4];
    unsigned long computed_hash[4];
    unsigned long entry_count;
    unsigned long total_payload;
    unsigned long cached_count;
    unsigned long payload_sum = 0;
    unsigned long expected_size;
    const unsigned char *table_p;
    const unsigned char *payload_p;
    int i;
    int rc = PSCRIPT_ERROR_EVALUATION;

    if (!g_bc_lock_ready || sources == NULL || source_count <= 0 ||
            source_count > PSCRIPT_BC_MAX_ENTRIES) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (pscript_bc_utf8_to_wide(path_utf8, wide_path, MAX_PATH) <= 0) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    file = CreateFileW(wide_path, GENERIC_READ, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return PSCRIPT_ERROR_EVALUATION;
    }
    file_size = GetFileSize(file, &high_size);
    if (high_size != 0 || file_size == INVALID_FILE_SIZE ||
            file_size < PSCRIPT_BC_FILE_HEADER_SIZE ||
            file_size > PSCRIPT_BC_MAX_TOTAL_BYTES) {
        goto cleanup;
    }
    file_buf = (unsigned char *) malloc((size_t) file_size);
    if (file_buf == NULL) {
        rc = PSCRIPT_ERROR_MEMORY_LIMIT;
        goto cleanup;
    }
    if (!ReadFile(file, file_buf, file_size, &got, NULL) || got != file_size) {
        goto cleanup;
    }
    CloseHandle(file);
    file = INVALID_HANDLE_VALUE;

    if (pscript_bc_get32(file_buf + 0) != PSCRIPT_BC_FILE_MAGIC ||
            pscript_bc_get32(file_buf + 4) != PSCRIPT_BC_FILE_FORMAT_VER ||
            pscript_bc_get32(file_buf + 8) != PSCRIPT_ABI_VERSION ||
            pscript_bc_get32(file_buf + 12) != (unsigned long) DUK_VERSION ||
            pscript_bc_get32(file_buf + 16) != pscript_bc_arch_flags()) {
        goto cleanup;
    }
    entry_count = pscript_bc_get32(file_buf + 20);
    total_payload = pscript_bc_get32(file_buf + 24);
    cached_count = pscript_bc_get32(file_buf + 28);
    if (entry_count != (unsigned long) source_count || cached_count == 0 ||
            total_payload > file_size) {
        goto cleanup;
    }
    expected_size = PSCRIPT_BC_FILE_HEADER_SIZE +
            entry_count * PSCRIPT_BC_FILE_ENTRY_SIZE + total_payload;
    if (expected_size != file_size) {
        goto cleanup;
    }

    stored_hash[0] = pscript_bc_get32(file_buf + 32);
    stored_hash[1] = pscript_bc_get32(file_buf + 36);
    stored_hash[2] = pscript_bc_get32(file_buf + 40);
    stored_hash[3] = pscript_bc_get32(file_buf + 44);
    memset(file_buf + 32, 0, 16);
    pscript_bc_hash((const char *) file_buf, (size_t) file_size, computed_hash);
    if (computed_hash[0] != stored_hash[0] ||
            computed_hash[1] != stored_hash[1] ||
            computed_hash[2] != stored_hash[2] ||
            computed_hash[3] != stored_hash[3]) {
        goto cleanup;
    }

    table_p = file_buf + PSCRIPT_BC_FILE_HEADER_SIZE;
    payload_p = table_p + entry_count * PSCRIPT_BC_FILE_ENTRY_SIZE;
    /* Pass 1: validate every stage's length, hash, and payload slice. */
    for (i = 0; i < source_count; i++) {
        const unsigned char *e = table_p + (unsigned long) i * PSCRIPT_BC_FILE_ENTRY_SIZE;
        unsigned long rec_src_len = pscript_bc_get32(e + 0);
        unsigned long rec_bc_len = pscript_bc_get32(e + 20);
        size_t len = (sources[i] != NULL) ? strlen(sources[i]) : 0;
        unsigned long hash[4];

        if (sources[i] != NULL) {
            pscript_bc_hash(sources[i], len, hash);
        } else {
            hash[0] = hash[1] = hash[2] = hash[3] = 0;
        }
        if (rec_src_len != (unsigned long) len ||
                pscript_bc_get32(e + 4) != hash[0] ||
                pscript_bc_get32(e + 8) != hash[1] ||
                pscript_bc_get32(e + 12) != hash[2] ||
                pscript_bc_get32(e + 16) != hash[3]) {
            goto cleanup;
        }
        if (rec_bc_len > PSCRIPT_BC_MAX_ENTRY_BYTES ||
                rec_bc_len > total_payload - payload_sum) {
            goto cleanup;
        }
        if (rec_bc_len > 0 && len < PSCRIPT_BC_MIN_SOURCE_BYTES) {
            goto cleanup;
        }
        payload_sum += rec_bc_len;
    }
    if (payload_sum != total_payload) {
        goto cleanup;
    }

    /* Pass 2: populate the DLL's in-process trusted cache. */
    for (i = 0; i < source_count; i++) {
        const unsigned char *e = table_p + (unsigned long) i * PSCRIPT_BC_FILE_ENTRY_SIZE;
        unsigned long rec_bc_len = pscript_bc_get32(e + 20);
        if (rec_bc_len > 0 && sources[i] != NULL) {
            size_t len = strlen(sources[i]);
            unsigned long hash[4];
            unsigned char *bc_copy;

            hash[0] = pscript_bc_get32(e + 4);
            hash[1] = pscript_bc_get32(e + 8);
            hash[2] = pscript_bc_get32(e + 12);
            hash[3] = pscript_bc_get32(e + 16);
            bc_copy = (unsigned char *) malloc((size_t) rec_bc_len);
            if (bc_copy != NULL) {
                memcpy(bc_copy, payload_p, (size_t) rec_bc_len);
                pscript_bc_store(sources[i], len, hash, bc_copy,
                        (size_t) rec_bc_len);
            }
            payload_p += rec_bc_len;
        }
    }
    rc = PSCRIPT_OK;

cleanup:
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    free(file_buf);
    return rc;
}

PSCRIPT_API int PScript_CollectGarbage(HANDLE hScript)
{
    pscript_context *ctx;
    DWORD start;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    ctx->memory_limited = 0;
    start = ctx->performance.enabled ? GetTickCount() : 0;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        ctx->poisoned = 1;
        ctx->duk = NULL;
        return PSCRIPT_ERROR_FATAL;
    }
    duk_set_top(ctx->duk, 0);
    duk_gc(ctx->duk, 0);
    duk_gc(ctx->duk, DUK_GC_COMPACT);
    ctx->fatal_jmp_active = 0;
    if (ctx->performance.enabled) {
        ctx->performance.gc_calls++;
        ctx->performance.last_gc_ms = pscript_elapsed(start);
        ctx->performance.total_gc_ms += ctx->performance.last_gc_ms;
        if (ctx->performance.last_gc_ms > ctx->performance.max_sync_ms) {
            ctx->performance.max_sync_ms = ctx->performance.last_gc_ms;
        }
    }
    return PSCRIPT_OK;
}

static int pscript_protected_error(pscript_context *ctx, int error_code)
{
    const char *text;

    if (ctx->memory_limited) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JavaScript memory limit exceeded");
        return PSCRIPT_ERROR_MEMORY_LIMIT;
    }
    text = duk_safe_to_string(ctx->duk, -1);
    if (ctx->timed_out) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JavaScript execution timeout");
        return PSCRIPT_ERROR_TIMEOUT;
    }
    pscript_copy(ctx->error, sizeof(ctx->error), text);
    return error_code;
}

static int pscript_module_eval_error(pscript_context *ctx)
{
    return pscript_protected_error(ctx, PSCRIPT_ERROR_EVALUATION);
}

static duk_ret_t pscript_json_decode(duk_context *duk)
{
    duk_json_decode(duk, 0);
    return 1;
}

static duk_ret_t pscript_json_encode(duk_context *duk)
{
    duk_json_encode(duk, 0);
    return 1;
}

/* Encode through a protected Duktape call. JSON encoding can throw for a
 * cyclic object, so calling duk_json_encode directly from an exported ABI
 * function would turn a recoverable host error into a fatal context. */
static int pscript_capture_json(pscript_context *ctx, duk_idx_t index)
{
    duk_context *duk;
    duk_idx_t value_index;
    duk_idx_t top;
    int rc;
    const char *text;
    size_t length;

    if (ctx == NULL || ctx->duk == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    duk = ctx->duk;
    top = duk_get_top(duk);
    value_index = index;
    if (value_index < 0) {
        value_index = top + value_index;
    }
    if (value_index < 0 || value_index >= top) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON value stack index is invalid");
        return PSCRIPT_ERROR_JSON;
    }
    duk_push_c_function(duk, pscript_json_encode, 1);
    duk_dup(duk, value_index);
    rc = duk_pcall(duk, 1);
    if (rc != 0) {
        return pscript_protected_error(ctx, PSCRIPT_ERROR_JSON);
    }
    if (!duk_is_string(duk, -1)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "value has no JSON representation");
        return PSCRIPT_ERROR_JSON;
    }
    text = duk_get_string(duk, -1);
    if (text == NULL) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON encoder returned no string");
        return PSCRIPT_ERROR_JSON;
    }
    length = strlen(text);
    if (length >= sizeof(ctx->result)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON result exceeds DLL result buffer");
        return PSCRIPT_ERROR_RESULT_TOO_LARGE;
    }
    memcpy(ctx->result, text, length + 1);
    return PSCRIPT_OK;
}

static int pscript_global_prepare(pscript_context *ctx, const char *name,
        int name_len, char *name_copy, size_t name_copy_size)
{
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active || name == NULL || name_copy == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (!pscript_global_name_copy(name, name_len, name_copy,
            name_copy_size, NULL)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "invalid global name");
        return PSCRIPT_ERROR_GLOBAL;
    }
    ctx->result[0] = '\0';
    ctx->error[0] = '\0';
    duk_set_top(ctx->duk, 0);
    return PSCRIPT_OK;
}

static int pscript_fatal_error(pscript_context *ctx, const char *fallback)
{
    ctx->fatal_jmp_active = 0;
    ctx->poisoned = 1;
    ctx->duk = NULL;
    if (ctx->memory_limited) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JavaScript memory limit exceeded");
        return PSCRIPT_ERROR_MEMORY_LIMIT;
    }
    pscript_copy(ctx->error, sizeof(ctx->error), fallback);
    return PSCRIPT_ERROR_FATAL;
}

PSCRIPT_API int PScript_SetGlobalString(HANDLE hScript, const char *name,
        int name_len, const char *value, int value_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    size_t length;
    int rc;

    ctx = (pscript_context *) hScript;
    if (value == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (value_len < 0) {
        length = strlen(value);
    } else {
        length = (size_t) value_len;
    }
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while setting global string");
    }
    duk_push_lstring(duk, value, (duk_size_t) length);
    duk_put_global_string(duk, global_name);
    duk_set_top(duk, 0);
    ctx->fatal_jmp_active = 0;
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_SetGlobalNumber(HANDLE hScript, const char *name,
        int name_len, double value)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    int rc;

    ctx = (pscript_context *) hScript;
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while setting global number");
    }
    duk_push_number(duk, (duk_double_t) value);
    duk_put_global_string(duk, global_name);
    duk_set_top(duk, 0);
    ctx->fatal_jmp_active = 0;
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_SetGlobalBoolean(HANDLE hScript, const char *name,
        int name_len, int value)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    int rc;

    ctx = (pscript_context *) hScript;
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while setting global boolean");
    }
    duk_push_boolean(duk, (value != 0) ? 1 : 0);
    duk_put_global_string(duk, global_name);
    duk_set_top(duk, 0);
    ctx->fatal_jmp_active = 0;
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_SetGlobalJson(HANDLE hScript, const char *name,
        int name_len, const char *value_json, int value_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    size_t value_length;
    int rc;

    ctx = (pscript_context *) hScript;
    if (value_json == NULL) {
        if (ctx != NULL) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "JSON value is NULL");
        }
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (value_len < 0) {
        value_length = strlen(value_json);
    } else {
        value_length = (size_t) value_len;
    }
    if (value_length > PSCRIPT_MAX_SOURCE_BYTES) {
        if (ctx != NULL) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "JSON value exceeds PSCRIPT_MAX_SOURCE_BYTES");
        }
        return PSCRIPT_ERROR_SOURCE_TOO_LARGE;
    }
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }

    duk = ctx->duk;
    ctx->timed_out = 0;
    ctx->memory_limited = 0;
    ctx->deadline = (ctx->budget_ms == 0) ? 0 :
            GetTickCount() + ctx->budget_ms;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while setting JSON global");
    }
    duk_push_c_function(duk, pscript_json_decode, 1);
    duk_push_lstring(duk, value_json, (duk_size_t) value_length);
    rc = duk_pcall(duk, 1);
    if (rc != 0) {
        rc = pscript_protected_error(ctx, PSCRIPT_ERROR_JSON);
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return rc;
    }
    duk_put_global_string(duk, global_name);
    duk_set_top(duk, 0);
    ctx->deadline = 0;
    ctx->fatal_jmp_active = 0;
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_GetGlobalJson(HANDLE hScript, const char *name,
        int name_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    int rc;

    ctx = (pscript_context *) hScript;
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while reading global");
    }
    duk_get_global_string(duk, global_name);
    if (duk_is_undefined(duk, -1)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "global is undefined");
        duk_set_top(duk, 0);
        ctx->fatal_jmp_active = 0;
        return PSCRIPT_ERROR_GLOBAL;
    }
    rc = pscript_capture_json(ctx, -1);
    duk_set_top(duk, 0);
    ctx->fatal_jmp_active = 0;
    return rc;
}

static int pscript_call_global_json(HANDLE hScript, const char *name,
        int name_len, const char *args_json, int args_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    size_t args_length;
    duk_size_t array_length;
    duk_uarridx_t i;
    duk_idx_t nargs;
    int rc;

    ctx = (pscript_context *) hScript;
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    if (args_json == NULL) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON argument array is NULL");
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (args_len < 0) {
        args_length = strlen(args_json);
    } else {
        args_length = (size_t) args_len;
    }
    if (args_length > PSCRIPT_MAX_SOURCE_BYTES) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON arguments exceed PSCRIPT_MAX_SOURCE_BYTES");
        return PSCRIPT_ERROR_SOURCE_TOO_LARGE;
    }

    duk = ctx->duk;
    ctx->timed_out = 0;
    ctx->memory_limited = 0;
    ctx->deadline = (ctx->budget_ms == 0) ? 0 :
            GetTickCount() + ctx->budget_ms;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while calling global");
    }

    duk_get_global_string(duk, global_name);
    if (duk_is_undefined(duk, -1)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "global function is undefined");
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return PSCRIPT_ERROR_GLOBAL;
    }
    if (!duk_is_callable(duk, -1)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "global is not callable");
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return PSCRIPT_ERROR_GLOBAL;
    }

    /* The decoder is itself protected because invalid JSON is a normal
     * caller error, not a reason to poison the Duktape context. */
    duk_push_c_function(duk, pscript_json_decode, 1);
    duk_push_lstring(duk, args_json, (duk_size_t) args_length);
    rc = duk_pcall(duk, 1);
    if (rc != 0) {
        rc = pscript_protected_error(ctx, PSCRIPT_ERROR_JSON);
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return rc;
    }
    if (!duk_is_array(duk, 1)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON arguments must be an array");
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return PSCRIPT_ERROR_JSON;
    }
    array_length = duk_get_length(duk, 1);
    if (array_length > (duk_size_t) 0x7fffffffUL) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "JSON argument array is too large");
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return PSCRIPT_ERROR_JSON;
    }
    nargs = (duk_idx_t) array_length;
    for (i = 0; i < (duk_uarridx_t) array_length; i++) {
        duk_get_prop_index(duk, 1, i);
    }
    duk_remove(duk, 1);
    ctx->evaluations++;
    rc = duk_pcall(duk, nargs);
    if (rc != 0) {
        rc = pscript_protected_error(ctx, PSCRIPT_ERROR_CALL);
        duk_set_top(duk, 0);
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        return rc;
    }
    rc = pscript_capture_json(ctx, -1);
    duk_set_top(duk, 0);
    ctx->deadline = 0;
    ctx->fatal_jmp_active = 0;
    return rc;
}

PSCRIPT_API int PScript_CallGlobalJson(HANDLE hScript, const char *name,
        int name_len, const char *args_json, int args_len)
{
    pscript_context *ctx;
    DWORD start;
    int result;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    start = ctx->performance.enabled ? GetTickCount() : 0;
    result = pscript_call_global_json(hScript, name, name_len, args_json, args_len);
    if (ctx->performance.enabled) {
        ctx->performance.calls++;
        ctx->performance.last_call_ms = pscript_elapsed(start);
        ctx->performance.last_call_result = result;
        if (ctx->performance.last_call_ms > ctx->performance.max_sync_ms) {
            ctx->performance.max_sync_ms = ctx->performance.last_call_ms;
        }
    }
    return result;
}

static int pscript_register_json_function(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw,
        unsigned long result_capacity, int large_args, PScriptTypedNativeFn typed_fn)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    int native_index;
    int is_new;
    int rc;

    ctx = (pscript_context *) hScript;
    if (fn == NULL && typed_fn == NULL) {
        if (ctx != NULL) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "native callback is NULL");
        }
        return PSCRIPT_ERROR_NATIVE;
    }
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    native_index = pscript_native_find(ctx, global_name);
    is_new = (native_index < 0) ? 1 : 0;
    if (is_new) {
        if (ctx->native_count >= PSCRIPT_MAX_NATIVE_FUNCTIONS) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "native function limit exceeded");
            return PSCRIPT_ERROR_NATIVE_LIMIT;
        }
        native_index = pscript_native_free_slot(ctx);
        if (native_index < 0) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "native function table is full");
            return PSCRIPT_ERROR_NATIVE_LIMIT;
        }
    }

    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while registering native function");
    }
    if (!pscript_context_stash_set(ctx)) {
        ctx->fatal_jmp_active = 0;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "native callback context unavailable");
        return PSCRIPT_ERROR_NATIVE;
    }
    duk_push_c_function(duk, pscript_native_dispatch, DUK_VARARGS);
    duk_set_magic(duk, -1, (duk_int_t) native_index);
    duk_push_string(duk, global_name);
    duk_put_prop_string(duk, -2, PSCRIPT_NATIVE_NAME_PROP);
    duk_put_global_string(duk, global_name);
    duk_set_top(duk, 0);
    ctx->fatal_jmp_active = 0;

    ctx->native_functions[native_index].active = 1;
    pscript_copy(ctx->native_functions[native_index].name,
            sizeof(ctx->native_functions[native_index].name), global_name);
    ctx->native_functions[native_index].fn = fn;
    ctx->native_functions[native_index].typed_fn = typed_fn;
    ctx->native_functions[native_index].pw = pw;
    ctx->native_functions[native_index].result_capacity = result_capacity;
    ctx->native_functions[native_index].large_args = large_args;
    if (is_new) {
        ctx->native_count++;
    }
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_RegisterGlobalJsonFunction(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw)
{
    return pscript_register_json_function(hScript, name, name_len, fn, pw, 256, 0, NULL);
}

PSCRIPT_API int PScript_RegisterGlobalJsonFunctionEx(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw,
        const PScriptJsonFunctionOptions *options)
{
    if (options == NULL || options->size != sizeof(*options) ||
            options->version != PSCRIPT_JSON_FUNCTION_VERSION ||
            options->result_capacity < 256 ||
            options->result_capacity > PSCRIPT_JSON_FUNCTION_MAX_CAPACITY) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    return pscript_register_json_function(hScript, name, name_len, fn, pw,
            options->result_capacity, 0, NULL);
}

PSCRIPT_API int PScript_RegisterGlobalJsonFunctionEx2(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw,
        const PScriptJsonFunctionOptions *options)
{
    if (options == NULL || options->size != sizeof(*options) ||
            options->version != PSCRIPT_JSON_FUNCTION_EX2_VERSION ||
            options->result_capacity < 256 ||
            options->result_capacity > PSCRIPT_JSON_FUNCTION_EX2_MAX_CAPACITY) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    return pscript_register_json_function(hScript, name, name_len, fn, pw,
            options->result_capacity, 1, NULL);
}

PSCRIPT_API int PScript_RegisterTypedNative(HANDLE hScript,
        const char *name, int name_len, unsigned long version,
        PScriptTypedNativeFn fn, void *pw)
{
    if (version != PSCRIPT_TYPED_NATIVE_VERSION || fn == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    return pscript_register_json_function(hScript, name, name_len, NULL, pw,
            256, 0, fn);
}

PSCRIPT_API int PScript_UnregisterGlobalJsonFunction(HANDLE hScript,
        const char *name, int name_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char global_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
    int native_index;
    int rc;

    ctx = (pscript_context *) hScript;
    rc = pscript_global_prepare(ctx, name, name_len, global_name,
            sizeof(global_name));
    if (rc != PSCRIPT_OK) {
        return rc;
    }
    native_index = pscript_native_find(ctx, global_name);
    if (native_index < 0) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "native function is not registered");
        return PSCRIPT_ERROR_GLOBAL;
    }

    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        return pscript_fatal_error(ctx,
                "Duktape fatal error while unregistering native function");
    }
    duk_push_undefined(duk);
    duk_put_global_string(duk, global_name);
    duk_set_top(duk, 0);
    ctx->fatal_jmp_active = 0;

    memset(&ctx->native_functions[native_index], 0,
            sizeof(ctx->native_functions[native_index]));
    if (ctx->native_count > 0) {
        ctx->native_count--;
    }
    return PSCRIPT_OK;
}

PSCRIPT_API unsigned long PScript_GetNativeFunctionCount(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->native_count : 0;
}

/* Evaluate while preserving the caller's Duktape value stack. The public
 * entry starts at stack base zero; require() re-enters here with its own
 * argument frame still below the base. On success exactly one exports value
 * remains above that base. */
static int pscript_module_evaluate(pscript_context *ctx, const char *name,
        const char *source, size_t source_length)
{
    duk_context *duk;
    char *wrapper;
    size_t wrapper_length;
    duk_idx_t base;
    int rc;

    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            name == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    duk = ctx->duk;
    base = duk_get_top(duk);
    if (pscript_module_cached_export(ctx, name, base)) {
        return PSCRIPT_OK;
    }
    if (source == NULL) {
        duk_set_top(duk, base);
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module source unavailable");
        return PSCRIPT_ERROR_MODULE_SOURCE;
    }
    if (source_length > PSCRIPT_MAX_SOURCE_BYTES) {
        duk_set_top(duk, base);
        pscript_copy(ctx->error, sizeof(ctx->error),
                "source exceeds PSCRIPT_MAX_SOURCE_BYTES");
        return PSCRIPT_ERROR_SOURCE_TOO_LARGE;
    }
    if (!pscript_module_wrapper(source, source_length, &wrapper,
            &wrapper_length)) {
        duk_set_top(duk, base);
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module wrapper allocation failed");
        return PSCRIPT_ERROR_EVALUATION;
    }

    if (ctx->module_count >= PSCRIPT_MAX_MODULES) {
        duk_set_top(duk, base);
        free(wrapper);
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module cache limit exceeded");
        return PSCRIPT_ERROR_MODULE_LIMIT;
    }

    duk_get_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    if (!duk_is_object(duk, -1)) {
        duk_set_top(duk, base);
        free(wrapper);
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module registry unavailable");
        return PSCRIPT_ERROR_FATAL;
    }
    duk_push_object(duk);
    duk_push_object(duk);
    duk_put_prop_string(duk, -2, "exports");
    duk_dup(duk, -1);
    duk_put_prop_string(duk, -3, name);
    ctx->module_count++;
    ctx->evaluations++;
    ctx->deadline = (ctx->budget_ms == 0) ? 0 :
            GetTickCount() + ctx->budget_ms;

    rc = duk_peval_lstring(duk, wrapper, (duk_size_t) wrapper_length);
    free(wrapper);
    wrapper = NULL;
    if (rc != 0) {
        rc = pscript_module_eval_error(ctx);
        pscript_module_remove_at(ctx, name, base);
        return rc;
    }

    duk_dup(duk, -2);
    duk_get_prop_string(duk, -1, "exports");
    duk_get_global_string(duk, PSCRIPT_REQUIRE_GLOBAL);
    rc = duk_pcall(duk, 3);
    if (rc != 0) {
        rc = pscript_module_eval_error(ctx);
        pscript_module_remove_at(ctx, name, base);
        return rc;
    }

    duk_get_prop_string(duk, -2, "exports");
    duk_remove(duk, base);
    duk_remove(duk, base);
    duk_remove(duk, base);
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_EvaluateModule(HANDLE hScript,
        const char *module_name, int module_name_len,
        const char *source, int source_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char name[PSCRIPT_MAX_MODULE_NAME_BYTES + 1];
    size_t source_length;
    int rc;
    const char *text;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active || module_name == NULL || source == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (!pscript_module_name_copy(module_name, module_name_len,
            name, sizeof(name), NULL)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "invalid module name");
        return PSCRIPT_ERROR_MODULE_NAME;
    }
    if (source_len < 0) {
        source_length = strlen(source);
    } else {
        source_length = (size_t) source_len;
    }
    if (source_length > PSCRIPT_MAX_SOURCE_BYTES) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "source exceeds PSCRIPT_MAX_SOURCE_BYTES");
        ctx->result[0] = '\0';
        return PSCRIPT_ERROR_SOURCE_TOO_LARGE;
    }

    ctx->result[0] = '\0';
    ctx->error[0] = '\0';
    ctx->timed_out = 0;
    ctx->memory_limited = 0;
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        ctx->deadline = 0;
        ctx->poisoned = 1;
        ctx->duk = NULL;
        if (ctx->memory_limited) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "JavaScript memory limit exceeded");
            return PSCRIPT_ERROR_MEMORY_LIMIT;
        }
        pscript_copy(ctx->error, sizeof(ctx->error),
                "Duktape fatal error");
        return PSCRIPT_ERROR_FATAL;
    }
    if (!pscript_modules_ensure(ctx)) {
        ctx->fatal_jmp_active = 0;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module registry unavailable");
        return PSCRIPT_ERROR_FATAL;
    }
    ctx->deadline = (ctx->budget_ms == 0) ? 0 :
            GetTickCount() + ctx->budget_ms;
    rc = pscript_module_evaluate(ctx, name, source, source_length);
    ctx->deadline = 0;
    ctx->fatal_jmp_active = 0;
    if (rc != PSCRIPT_OK) {
        duk_set_top(duk, 0);
        return rc;
    }
    text = duk_safe_to_string(duk, -1);
    pscript_copy(ctx->result, sizeof(ctx->result), text);
    duk_set_top(duk, 0);
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_SetModuleSourceProvider(HANDLE hScript,
        PScriptModuleSourceFn source_fn,
        PScriptModuleSourceFreeFn free_fn, void *pw)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if ((source_fn == NULL) != (free_fn == NULL)) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    ctx->source_fn = source_fn;
    ctx->source_free_fn = free_fn;
    ctx->source_pw = pw;
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_LoadModule(HANDLE hScript,
        const char *module_name, int module_name_len)
{
    pscript_context *ctx;
    duk_context *duk;
    char name[PSCRIPT_MAX_MODULE_NAME_BYTES + 1];
    char *source;
    int source_len;
    int rc;
    const char *text;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active || module_name == NULL) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    if (!pscript_module_name_copy(module_name, module_name_len,
            name, sizeof(name), NULL)) {
        pscript_copy(ctx->error, sizeof(ctx->error),
                "invalid module name");
        return PSCRIPT_ERROR_MODULE_NAME;
    }

    ctx->result[0] = '\0';
    ctx->error[0] = '\0';
    ctx->timed_out = 0;
    ctx->memory_limited = 0;
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        ctx->deadline = 0;
        ctx->poisoned = 1;
        ctx->duk = NULL;
        if (ctx->memory_limited) {
            pscript_copy(ctx->error, sizeof(ctx->error),
                    "JavaScript memory limit exceeded");
            return PSCRIPT_ERROR_MEMORY_LIMIT;
        }
        pscript_copy(ctx->error, sizeof(ctx->error),
                "Duktape fatal error");
        return PSCRIPT_ERROR_FATAL;
    }
    if (!pscript_modules_ensure(ctx)) {
        ctx->fatal_jmp_active = 0;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module registry unavailable");
        return PSCRIPT_ERROR_FATAL;
    }
    if (pscript_module_cached_export(ctx, name, 0)) {
        text = duk_safe_to_string(duk, -1);
        pscript_copy(ctx->result, sizeof(ctx->result), text);
        duk_set_top(duk, 0);
        ctx->fatal_jmp_active = 0;
        return PSCRIPT_OK;
    }
    if (ctx->source_fn == NULL) {
        ctx->fatal_jmp_active = 0;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module source provider unavailable");
        return PSCRIPT_ERROR_MODULE_SOURCE;
    }

    source = NULL;
    source_len = 0;
    ctx->deadline = (ctx->budget_ms == 0) ? 0 :
            GetTickCount() + ctx->budget_ms;
    rc = ctx->source_fn(ctx->source_pw, name, &source, &source_len);
    if (rc != 0 || source == NULL || source_len < 0) {
        if (source != NULL && ctx->source_free_fn != NULL) {
            ctx->source_free_fn(ctx->source_pw, source);
        }
        ctx->deadline = 0;
        ctx->fatal_jmp_active = 0;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module source provider failed");
        return PSCRIPT_ERROR_MODULE_SOURCE;
    }
    rc = pscript_module_evaluate(ctx, name, source,
            (size_t) source_len);
    if (ctx->source_free_fn != NULL) {
        ctx->source_free_fn(ctx->source_pw, source);
    }
    ctx->deadline = 0;
    ctx->fatal_jmp_active = 0;
    if (rc != PSCRIPT_OK) {
        duk_set_top(duk, 0);
        return rc;
    }
    text = duk_safe_to_string(duk, -1);
    pscript_copy(ctx->result, sizeof(ctx->result), text);
    duk_set_top(duk, 0);
    return PSCRIPT_OK;
}

PSCRIPT_API int PScript_ClearModules(HANDLE hScript)
{
    pscript_context *ctx;
    duk_context *duk;

    ctx = (pscript_context *) hScript;
    if (ctx == NULL || ctx->duk == NULL || ctx->poisoned ||
            ctx->native_callback_active) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    duk = ctx->duk;
    ctx->fatal_jmp_active = 1;
    if (setjmp(ctx->fatal_jmp) != 0) {
        ctx->fatal_jmp_active = 0;
        ctx->poisoned = 1;
        ctx->duk = NULL;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "Duktape fatal error while clearing modules");
        return PSCRIPT_ERROR_FATAL;
    }
    duk_set_top(duk, 0);
    duk_push_bare_object(duk);
    duk_put_global_string(duk, PSCRIPT_MODULES_GLOBAL);
    if (!pscript_modules_ensure(ctx)) {
        ctx->fatal_jmp_active = 0;
        pscript_copy(ctx->error, sizeof(ctx->error),
                "module registry unavailable");
        return PSCRIPT_ERROR_FATAL;
    }
    ctx->module_count = 0;
    ctx->result[0] = '\0';
    ctx->error[0] = '\0';
    ctx->fatal_jmp_active = 0;
    return PSCRIPT_OK;
}

PSCRIPT_API const char *PScript_GetResult(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->result : "";
}

PSCRIPT_API const char *PScript_GetError(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->error : "invalid script context";
}

PSCRIPT_API unsigned long PScript_GetMemoryUsed(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->memory_used : 0;
}

PSCRIPT_API unsigned long PScript_GetPeakMemoryUsed(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->peak_memory_used : 0;
}

PSCRIPT_API unsigned long PScript_GetMemoryLimit(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->memory_limit : 0;
}

PSCRIPT_API unsigned long PScript_GetEvaluationCount(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->evaluations : 0;
}

PSCRIPT_API unsigned long PScript_GetModuleCount(HANDLE hScript)
{
    pscript_context *ctx;

    ctx = (pscript_context *) hScript;
    return (ctx != NULL) ? ctx->module_count : 0;
}
