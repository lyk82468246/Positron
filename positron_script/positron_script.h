/*
 * positron_script.h - small public JavaScript runtime boundary.
 *
 * The implementation is Duktape 2.7.0, kept behind an opaque handle so
 * callers do not depend on Duktape headers, heap objects, or CRT ownership.
 * This first ABI is deliberately a standalone execution service. It does
 * not create a browser window, fetch resources, or expose DOM objects.
 */

#ifndef POSITRON_SCRIPT_H
#define POSITRON_SCRIPT_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef POSITRON_SCRIPT_EXPORTS
#  define PSCRIPT_API __declspec(dllexport)
#else
#  define PSCRIPT_API __declspec(dllimport)
#endif

#define PSCRIPT_ABI_VERSION 0x0001000aUL
#define PSCRIPT_DEFAULT_BUDGET_MS 1000UL
#define PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES (512UL * 1024UL)
#define PSCRIPT_MAX_SOURCE_BYTES (384UL * 1024UL)
#define PSCRIPT_MAX_MODULE_NAME_BYTES 128UL
#define PSCRIPT_MAX_GLOBAL_NAME_BYTES 128UL
#define PSCRIPT_MAX_MODULES 16UL
#define PSCRIPT_MAX_NATIVE_FUNCTIONS 40UL

#define PSCRIPT_OK 0
#define PSCRIPT_ERROR_ARGUMENT (-1)
#define PSCRIPT_ERROR_SOURCE_TOO_LARGE (-2)
#define PSCRIPT_ERROR_EVALUATION (-3)
#define PSCRIPT_ERROR_TIMEOUT (-4)
#define PSCRIPT_ERROR_FATAL (-5)
#define PSCRIPT_ERROR_MEMORY_LIMIT (-6)
#define PSCRIPT_ERROR_MODULE_NAME (-7)
#define PSCRIPT_ERROR_MODULE_LIMIT (-8)
#define PSCRIPT_ERROR_MODULE_SOURCE (-9)
#define PSCRIPT_ERROR_GLOBAL (-10)
#define PSCRIPT_ERROR_CALL (-11)
#define PSCRIPT_ERROR_RESULT_TOO_LARGE (-12)
#define PSCRIPT_ERROR_JSON (-13)
#define PSCRIPT_ERROR_NATIVE (-14)
#define PSCRIPT_ERROR_NATIVE_LIMIT (-15)

/* Synchronous host-owned module source callbacks. Return 0 when source is
 * available and fill a byte buffer + non-negative byte count. The DLL calls
 * freefn after the current module evaluation returns; a no-op freefn may be
 * used for static storage. Callbacks run on the embedding thread and must
 * not call back into this context or destroy it. */
typedef int (*PScriptModuleSourceFn)(void *pw, const char *module_name,
        char **out_source, int *out_len);
typedef void (*PScriptModuleSourceFreeFn)(void *pw, char *source);

/* Returns the major/minor ABI version encoded as 0xMMMMmmmm. */
PSCRIPT_API unsigned long PScript_AbiVersion(void);

/* Create an isolated ECMAScript context. A zero budget selects the default
 * timeout. The context remains independent from positron_core documents. A
 * context is not safe for concurrent calls; the embedding program owns its
 * calling-thread discipline. */
PSCRIPT_API HANDLE PScript_Create(unsigned long budget_ms);

/* Create an isolated context with an explicit Duktape heap limit. A zero
 * memory_limit_bytes selects PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES. The limit
 * covers Duktape allocations plus the wrapper's allocation headers. */
PSCRIPT_API HANDLE PScript_CreateEx(unsigned long budget_ms,
        unsigned long memory_limit_bytes);

/* Destroy a context and all values retained by it. NULL is accepted. */
PSCRIPT_API void PScript_Destroy(HANDLE hScript);

/* Evaluate UTF-8 source. A negative source_len means NUL-terminated input.
 * The final expression value is available through PScript_GetResult. */
PSCRIPT_API int PScript_Evaluate(HANDLE hScript, const char *source,
        int source_len);

/* Compile UTF-8 source into the DLL's process-private trusted bytecode cache
 * without executing it. Intended for background warmup of static bootstrap
 * scripts. No external bytecode enters the ABI. */
PSCRIPT_API int PScript_PrecompileToCache(HANDLE hScript, const char *source,
        int source_len);

/* Persist and restore the DLL's trusted bytecode cache exclusively for a
 * fixed caller-supplied table of static UTF-8 sources (e.g. built-in Browser
 * bootstrap stages).  Files bind ABI/Duktape/architecture metadata, exact
 * source lengths/hashes, and a 128-bit payload integrity digest; any mismatch
 * fails closed without modifying the in-process cache.  Load is read-only. */
PSCRIPT_API int PScript_LoadStaticCache(const char *path_utf8,
        const char *const *sources, int source_count);
PSCRIPT_API int PScript_SaveStaticCache(const char *path_utf8,
        const char *const *sources, int source_count);

/* Run a full Duktape collection and compact the heap. This is a synchronous
 * maintenance boundary for long-lived embedders that evaluate many small
 * programs; it does not change globals or module state. */
PSCRIPT_API int PScript_CollectGarbage(HANDLE hScript);

/* Set persistent JSON-compatible values in the global object. Names and
 * strings accept a negative length for NUL-terminated input. These values
 * survive later evaluations and module calls. */
PSCRIPT_API int PScript_SetGlobalString(HANDLE hScript, const char *name,
        int name_len, const char *value, int value_len);
PSCRIPT_API int PScript_SetGlobalNumber(HANDLE hScript, const char *name,
        int name_len, double value);
PSCRIPT_API int PScript_SetGlobalBoolean(HANDLE hScript, const char *name,
        int name_len, int value);
/* Set one persistent JSON value. Objects and arrays are copied into the
 * Duktape context; the input is consumed during this call and is not
 * retained by the DLL. JSON input uses the same source-size limit as
 * PScript_Evaluate. */
PSCRIPT_API int PScript_SetGlobalJson(HANDLE hScript, const char *name,
        int name_len, const char *value_json, int value_len);

/* Return one persistent global as compact JSON through PScript_GetResult.
 * Undefined/non-JSON values and encoded results over the DLL result buffer
 * are reported instead of being silently truncated. */
PSCRIPT_API int PScript_GetGlobalJson(HANDLE hScript, const char *name,
        int name_len);

/* Call a persistent global function with a JSON array of arguments, for
 * example "[2,3]". The JSON-encoded return value is available through
 * PScript_GetResult. This is a standalone embedding hook: it does not add
 * DOM, window, network or browser event bindings. */
PSCRIPT_API int PScript_CallGlobalJson(HANDLE hScript, const char *name,
        int name_len, const char *args_json, int args_len);

/* Synchronous host callback exposed as a global JavaScript function. The
 * callback receives the compact JSON array of JS arguments and writes one
 * JSON value to out_json. It must not re-enter or destroy hScript; pw is
 * borrowed only for the duration of the callback. */
typedef int (*PScriptJsonFunctionFn)(void *pw, const char *args_json,
        int args_len, char *out_json, int out_capacity, int *out_len);
PSCRIPT_API int PScript_RegisterGlobalJsonFunction(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw);
/* Additive native JSON result capacity. The old entry keeps its 256-byte
 * buffer (255 JSON bytes). Ex selects 256..8192 buffer bytes, charged to the
 * Duktape heap for this dispatch, not retained after return. Same callback,
 * owner-thread and non-reentrant rules; size/version must match exactly.
 * Capacity does not raise the context heap/source or execution budget. */
#define PSCRIPT_JSON_FUNCTION_VERSION 1UL
#define PSCRIPT_JSON_FUNCTION_MAX_CAPACITY 8192UL
typedef struct PScriptJsonFunctionOptions {
    unsigned long size;
    unsigned long version;
    unsigned long result_capacity;
} PScriptJsonFunctionOptions;
PSCRIPT_API int PScript_RegisterGlobalJsonFunctionEx(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw,
        const PScriptJsonFunctionOptions *options);
#define PSCRIPT_JSON_FUNCTION_EX2_VERSION 1UL
#define PSCRIPT_JSON_FUNCTION_EX2_MAX_CAPACITY (256UL * 1024UL + 1024UL)
/* Ex2 raises only the transient native result capacity, not the heap budget. */
PSCRIPT_API int PScript_RegisterGlobalJsonFunctionEx2(HANDLE hScript,
        const char *name, int name_len, PScriptJsonFunctionFn fn, void *pw,
        const PScriptJsonFunctionOptions *options);
PSCRIPT_API int PScript_UnregisterGlobalJsonFunction(HANDLE hScript,
        const char *name, int name_len);
PSCRIPT_API unsigned long PScript_GetNativeFunctionCount(HANDLE hScript);

/* Version 1 synchronous scalar transport. No coercion: objects, arrays,
 * functions and non-integral/out-of-range numbers throw before the callback.
 * Strings are borrowed byte spans (embedded NUL is preserved), rooted for the
 * callback only. At most 16 arguments and PSCRIPT_MAX_SOURCE_BYTES aggregate
 * string bytes are accepted. The same cap applies to a returned string.
 * Callback returns zero on success, nonzero to throw a JavaScript Error.
 * It must not re-enter or destroy this context, or retain any borrowed pointer.
 * result starts as UNDEFINED. Its buffer initially holds 256 stack bytes;
 * reserve(buffer_pw, capacity) supplies a larger engine-owned, rooted buffer,
 * never to be freed by the consumer, valid until this dispatch returns.
 * A string result may borrow an input/static span or use this output buffer;
 * never return a pointer into the callback's own expired stack frame. */
#define PSCRIPT_TYPED_NATIVE_VERSION 1UL
#define PSCRIPT_TYPED_MAX_ARGUMENTS 16
#define PSCRIPT_TYPED_UNDEFINED 0
#define PSCRIPT_TYPED_NULL 1
#define PSCRIPT_TYPED_BOOL 2
#define PSCRIPT_TYPED_INT 3
#define PSCRIPT_TYPED_STRING 4
typedef struct PScriptTypedValue {
    int type;
    int integer;
    const char *string;
    int length;
} PScriptTypedValue;
typedef char *(*PScriptTypedReserveFn)(void *pw, int capacity);
typedef struct PScriptTypedResult {
    unsigned long size;
    unsigned long version;
    PScriptTypedValue value;
    char *buffer;
    int capacity;
    PScriptTypedReserveFn reserve;
    void *buffer_pw;
} PScriptTypedResult;
typedef int (*PScriptTypedNativeFn)(void *pw,
        const PScriptTypedValue *args, int count, PScriptTypedResult *result);
PSCRIPT_API int PScript_RegisterTypedNative(HANDLE hScript,
        const char *name, int name_len, unsigned long version,
        PScriptTypedNativeFn fn, void *pw);

/* Evaluate one CommonJS-style module. The module source receives the usual
 * (module, exports, require) arguments. A successful name is cached for the
 * lifetime of the context, so a repeated call does not execute it again.
 * require() can return modules loaded by an earlier call, and a failed load
 * removes its incomplete entry. This is a standalone module service: it does
 * not resolve URLs, fetch files, or expose DOM/window objects. */
PSCRIPT_API int PScript_EvaluateModule(HANDLE hScript,
        const char *module_name, int module_name_len,
        const char *source, int source_len);

/* Install or clear the optional synchronous source provider. Pass both
 * callbacks as NULL to clear it. This is a host policy hook only: it does
 * not perform URL resolution, file I/O, network access, or browser binding. */
PSCRIPT_API int PScript_SetModuleSourceProvider(HANDLE hScript,
        PScriptModuleSourceFn source_fn,
        PScriptModuleSourceFreeFn free_fn, void *pw);

/* Ask the installed provider for a root module by name. Dependencies may
 * call require(), which consults the same provider on demand. A cached name
 * does not invoke the provider or execute source again. */
PSCRIPT_API int PScript_LoadModule(HANDLE hScript,
        const char *module_name, int module_name_len);

/* Drop all cached module exports. The context and its ordinary global state
 * remain usable. The operation returns PSCRIPT_OK or an error code. */
PSCRIPT_API int PScript_ClearModules(HANDLE hScript);

/* Borrowed strings valid until the next evaluation or destruction. The
 * caller must not free or modify them. */
PSCRIPT_API const char *PScript_GetResult(HANDLE hScript);
PSCRIPT_API const char *PScript_GetError(HANDLE hScript);

/* Diagnostic counters for embedders and device telemetry. */
PSCRIPT_API unsigned long PScript_GetMemoryUsed(HANDLE hScript);
PSCRIPT_API unsigned long PScript_GetPeakMemoryUsed(HANDLE hScript);
PSCRIPT_API unsigned long PScript_GetMemoryLimit(HANDLE hScript);
PSCRIPT_API unsigned long PScript_GetEvaluationCount(HANDLE hScript);
PSCRIPT_API unsigned long PScript_GetModuleCount(HANDLE hScript);

/* Optional per-context timing. No observer, I/O, allocation or message pump.
 * Set enabled to 0/1 at an idle boundary; each call resets counters except
 * create_ms. Get copies a snapshot, without changing results/errors. Caller
 * initializes size/version; invalid inputs leave the output untouched.
 * Durations use wrapping GetTickCount milliseconds (may be zero). Compile
 * and execute INCLUDE engine automatic GC; native_ms is a SUBSET of execute,
 * including JSON dispatch/Browser bridging, callback_ms a subset of native.
 * Explicit GC is separate. Not CPU time and not an arbitrary JS yield API.
 * Last fields describe Evaluate only; totals include CallGlobalJson native
 * callbacks too. No source/arguments/results are retained by telemetry.
 * Same-thread, non-reentrant discipline applies to these entries as well. */
#define PSCRIPT_PERFORMANCE_VERSION 1UL
typedef struct PScriptPerformanceInfo {
    unsigned long size;
    unsigned long version;
    int enabled;
    unsigned long create_ms;
    unsigned long evaluations;
    unsigned long last_total_ms;
    unsigned long last_compile_ms;
    unsigned long last_execute_ms;
    unsigned long last_native_calls;
    unsigned long last_native_ms;
    unsigned long last_callback_ms;
    int last_result;
    unsigned long gc_calls;
    unsigned long last_gc_ms;
    unsigned long total_gc_ms;
    unsigned long calls;
    unsigned long last_call_ms;
    int last_call_result;
    unsigned long max_sync_ms;
    unsigned long native_calls;
    unsigned long native_ms;
    unsigned long callback_ms;
    unsigned long max_callback_ms;
    char max_callback_name[PSCRIPT_MAX_GLOBAL_NAME_BYTES + 1];
} PScriptPerformanceInfo;
PSCRIPT_API int PScript_SetPerformanceEnabled(HANDLE hScript, int enabled);
PSCRIPT_API int PScript_GetPerformanceInfo(HANDLE hScript,
        PScriptPerformanceInfo *out_info);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_SCRIPT_H */
