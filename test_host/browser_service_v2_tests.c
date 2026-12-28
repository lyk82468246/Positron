/* Public DLL consumer: payload, FIFO, cancellation and lifetime fixtures. */
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "positron_script.h"
#include "positron_browser.h"

static char v2_error[256];
typedef struct v2_fixture {
    HANDLE session;
    PBrowserServiceToken tokens[96];
    PBrowserServiceToken last_cancel;
    unsigned long accepted;
    unsigned long cancelled;
    unsigned long params_bytes;
    int params_ok;
    int guard_ok;
} v2_fixture;

static int v2_submit(void *pw, const PBrowserServiceRequest *request)
{
    v2_fixture *f;
    unsigned long i;
    f = (v2_fixture *) pw;
    if (f->accepted >= 96 || request->size != sizeof(*request) ||
            request->version != PBROWSER_SERVICE_VERSION || request->tab_id != 7 ||
            request->page_generation != 99 || strcmp(request->method, "echo") != 0) { return 1; }
    f->tokens[f->accepted++] = request->token;
    f->params_bytes = request->params_bytes;
    f->params_ok = 1;
    if (request->params_bytes > 100) {
        if (request->params_json[0] != '"' || request->params_json[request->params_bytes - 1] != '"') { f->params_ok = 0; }
        for (i = 1; i + 1 < request->params_bytes; i++) {
            if (request->params_json[i] != 'x') { f->params_ok = 0; }
        }
    }
    return 0;
}
static void v2_cancel(void *pw, const PBrowserServiceToken *token)
{
    v2_fixture *f;
    unsigned long delivered;
    f = (v2_fixture *) pw;
    f->cancelled++;
    f->last_cancel = *token;
    delivered = 123;
    f->guard_ok = PBrowser_ScriptSessionRevokeServices(f->session) == PBROWSER_ERROR_STATE &&
            PBrowser_ScriptSessionEmitServiceEvent(f->session, token, "0", 1) == PBROWSER_ERROR_STATE &&
            PBrowser_ScriptSessionPumpServices(f->session, 1, &delivered) == PBROWSER_ERROR_STATE && delivered == 123;
    PBrowser_ScriptSessionDestroy(f->session); /* no-op inside host callback */
}
static void v2_options(PBrowserServiceOptionsEx *o, v2_fixture *f)
{
    static const char *METHODS[] = { "echo" };
    memset(o, 0, sizeof(*o));
    o->size = sizeof(*o); o->version = PBROWSER_SERVICE_VERSION_2;
    o->tab_id = 7; o->page_generation = 99;
    o->method_count = 1; o->methods = METHODS;
    o->submit = v2_submit; o->cancel = v2_cancel; o->pw = f;
    o->max_request_json_bytes = PBROWSER_SERVICE_V2_JSON_MAX_BYTES;
    o->max_response_json_bytes = PBROWSER_SERVICE_V2_JSON_MAX_BYTES;
    o->max_queued_events = 5;
}
static int v2_js(HANDLE session, const char *source)
{
    const char *result;
    if (PBrowser_ScriptSessionEvaluate(session, source, -1) != PSCRIPT_OK) { return 0; }
    result = PBrowser_ScriptSessionGetResult(session);
    return result != NULL && strcmp(result, "true") == 0;
}
static int v2_native(void *pw, const char *args, int bytes,
        char *out, int capacity, int *length)
{
    unsigned long *calls;
    calls = (unsigned long *) pw;
    if (capacity != (int) PSCRIPT_JSON_FUNCTION_EX2_MAX_CAPACITY || bytes < 262144 ||
            args[0] != '[' || args[bytes - 1] != ']') { return 1; }
    (*calls)++;
    out[0] = '"'; memset(out + 1, 'y', capacity - 3);
    out[capacity - 2] = '"'; out[capacity - 1] = '\0';
    *length = capacity - 1;
    return 0;
}
#define V2_CHECK(expr, message) do { if (!(expr)) { \
    _snprintf(v2_error, sizeof(v2_error) - 1, "%s (line %d)", message, __LINE__); \
    goto done; } } while (0)

BOOL test1399_browser_service_v2_contract(void)
{
    static const char *DUPLICATES[] = { "echo", "echo" };
    v2_fixture f;
    PBrowserServiceOptionsEx o;
    PBrowserServiceOptionsEx bad;
    PScriptJsonFunctionOptions native;
    HANDLE runtime;
    HANDLE disabled;
    char *payload;
    char nested[100];
    char source[256];
    unsigned long delivered;
    unsigned long before;
    unsigned long i;
    unsigned long calls;
    unsigned long awaiting;
    int ok;
    memset(&f, 0, sizeof(f));
    runtime = disabled = NULL; payload = NULL; calls = 0; ok = 0;
    v2_error[0] = '\0';
    runtime = PScript_CreateEx(5000, 8UL * 1024UL * 1024UL);
    V2_CHECK(runtime != NULL, "Script create");
    native.size = sizeof(native); native.version = PSCRIPT_JSON_FUNCTION_VERSION;
    native.result_capacity = 8193;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_ERROR_ARGUMENT,
            "v1 rejects 8193");
    native.result_capacity = 8192; native.version = 2;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_ERROR_ARGUMENT,
            "v1 rejects version 2");
    native.version = PSCRIPT_JSON_FUNCTION_EX2_VERSION;
    native.result_capacity = PSCRIPT_JSON_FUNCTION_EX2_MAX_CAPACITY;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx2(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_OK,
            "Ex2 maximum accepted");
    native.result_capacity++;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx2(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_ERROR_ARGUMENT,
            "Ex2 maximum plus one rejects");
    native.result_capacity--; native.version = 2;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx2(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_ERROR_ARGUMENT,
            "Ex2 version 2 rejects");
    native.version = 1; native.size--;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx2(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_ERROR_ARGUMENT &&
            PScript_RegisterGlobalJsonFunctionEx2(runtime, "large", -1, v2_native, &calls, NULL) == PSCRIPT_ERROR_ARGUMENT,
            "Ex2 size and null reject");
    native.size++; native.result_capacity = 255;
    V2_CHECK(PScript_RegisterGlobalJsonFunctionEx2(runtime, "large", -1, v2_native, &calls, &native) == PSCRIPT_ERROR_ARGUMENT,
            "Ex2 minimum rejects");
    V2_CHECK(PScript_Evaluate(runtime, "large(Array(262145).join('x')).length===263165", -1) == PSCRIPT_OK &&
            strcmp(PScript_GetResult(runtime), "true") == 0 && calls == 1 && PScript_GetNativeFunctionCount(runtime) == 1,
            "large native argument and result not truncated; failed registration preserved");
    PScript_Destroy(runtime); runtime = NULL;

    f.session = PBrowser_ScriptSessionCreateEx(5000, PBROWSER_SCRIPT_MAX_MEMORY_LIMIT_BYTES);
    V2_CHECK(f.session != NULL, "Browser create");
    v2_options(&o, &f);
    V2_CHECK(PBrowser_ScriptSessionRegisterServicesEx(f.session, NULL) == PBROWSER_ERROR_ARGUMENT, "null options");
    for (i = 0; i < 12; i++) {
        bad = o;
        switch (i) {
        case 0: bad.size--; break;
        case 1: bad.version = 1; break;
        case 2: bad.max_request_json_bytes = 0; break;
        case 3: bad.max_request_json_bytes++; break;
        case 4: bad.max_response_json_bytes = 0; break;
        case 5: bad.max_response_json_bytes++; break;
        case 6: bad.max_queued_events = 33; break;
        case 7: bad.method_count = 2; bad.methods = DUPLICATES; break;
        case 8: bad.tab_id = 0; break;
        case 9: bad.page_generation = 0; break;
        case 10: bad.submit = NULL; break;
        default: bad.cancel = NULL; break;
        }
        V2_CHECK(PBrowser_ScriptSessionRegisterServicesEx(f.session, &bad) == PBROWSER_ERROR_ARGUMENT &&
                v2_js(f.session, "typeof PositronServices==='undefined'"), "invalid register stays closed");
    }
    V2_CHECK(PBrowser_ScriptSessionRegisterServicesEx(f.session, &o) == PBROWSER_OK &&
            PBrowser_ScriptSessionRegisterServicesEx(f.session, &o) == PBROWSER_ERROR_STATE, "register once");
    V2_CHECK(v2_js(f.session, "PositronServices.request.length===3"), "legacy request arity unchanged");
    V2_CHECK(v2_js(f.session, "var done=0,responseOK=false;var big=PositronServices.request('echo',Array(131071).join('x'),"
            "function(ok,v){done++;responseOK=ok&&v.length===196606&&/^y+$/.test(v);});true") &&
            f.params_bytes == 131072 && f.params_ok, "128 KiB request exact bytes");
    payload = (char *) malloc(PBROWSER_SERVICE_V2_JSON_MAX_BYTES + 2);
    V2_CHECK(payload != NULL, "payload allocate");
    payload[0] = '"'; memset(payload + 1, 'y', 196606); payload[196607] = '"'; payload[196608] = '\0';
    V2_CHECK(PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[0], 1, payload, 196608) == PBROWSER_OK,
            "192 KiB response accepted");
    memset(payload, 'z', 196608);
    V2_CHECK(PBrowser_ScriptSessionPumpServices(f.session, 1, &delivered) == PBROWSER_OK && delivered == 1 &&
            v2_js(f.session, "done===1&&responseOK"), "192 KiB response independently copied and delivered");
    before = f.accepted;
    V2_CHECK(v2_js(f.session, "var rejected=false;try{PositronServices.request('echo',Array(262144).join('x'),function(){});}"
            "catch(e){rejected=true;}rejected") && f.accepted == before, "request maximum plus one rejects");
    V2_CHECK(v2_js(f.session, "var maxToken=PositronServices.request('echo',Array(262143).join('x'),function(){});true") &&
            f.params_bytes == 262144 && f.params_ok, "256 KiB request accepted");
    payload[0] = '"'; memset(payload + 1, 'y', 262143); payload[262144] = '"'; payload[262145] = '\0';
    V2_CHECK(PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, payload, 262145) == PBROWSER_ERROR_LIMIT,
            "response maximum plus one rejects");
    payload[262143] = '"'; payload[262144] = '\0';
    V2_CHECK(PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, payload, 262144) == PBROWSER_OK &&
            PBrowser_ScriptSessionPumpServices(f.session, 1, &delivered) == PBROWSER_OK && delivered == 1,
            "256 KiB response accepted after over-limit failure");
    before = f.accepted;
    V2_CHECK(v2_js(f.session, "var escapedToken=PositronServices.request('echo',Array(131072).join('\"'),function(){});true") &&
            f.params_bytes == 262144 && v2_js(f.session, "PositronServices.cancel(escapedToken)"),
            "large escaped envelope exceeds source ceiling without truncation");
    /* This cancellation is separate from the sibling cancellation counters. */
    f.cancelled = 0;

    before = f.accepted;
    V2_CHECK(v2_js(f.session, "var order=[];PositronServices.request('echo',null,function(ok,v){order.push('done');},"
            "function(v){order.push(v);});true"), "stream request");
    for (i = 0; i < 5; i++) {
        source[0] = (char) ('0' + i); source[1] = '\0';
        V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], source, 1) == PBROWSER_OK, "enqueue FIFO event");
    }
    V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "9", 1) == PBROWSER_ERROR_LIMIT,
            "queue full preserves events and pending");
    V2_CHECK(PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, "null", 4) == PBROWSER_OK &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "9", 1) == PBROWSER_ERROR_NOT_FOUND &&
            PBrowser_ScriptSessionPumpServices(f.session, 21, &delivered) == PBROWSER_OK && delivered == 6 &&
            v2_js(f.session, "order.join(',')==='0,1,2,3,4,done'"), "events precede final completion in exact FIFO");
    delivered = 123;
    V2_CHECK(PBrowser_ScriptSessionPumpServices(f.session, 22, &delivered) == PBROWSER_ERROR_ARGUMENT && delivered == 123,
            "v2 pump upper bound");

    before = f.accepted;
    V2_CHECK(v2_js(f.session, "var aCalls=0,bOrder=[];var tokenA=PositronServices.request('echo',null,"
            "function(){aCalls++;},function(){aCalls++;});var tokenB=PositronServices.request('echo',null,"
            "function(){bOrder.push('done');},function(v){bOrder.push(v);});true"), "concurrent siblings");
    V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "1", 1) == PBROWSER_OK &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "2", 1) == PBROWSER_OK &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before + 1], "3", 1) == PBROWSER_OK,
            "sibling events queued");
    V2_CHECK(v2_js(f.session, "PositronServices.cancel(tokenA)===true&&PositronServices.cancel(tokenA)===false") &&
            f.cancelled == 1 && f.last_cancel.request_id == f.tokens[before].request_id && f.guard_ok,
            "cancel A once with callback reentry guard");
    V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "0", 1) == PBROWSER_ERROR_NOT_FOUND &&
            PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, "null", 4) == PBROWSER_ERROR_NOT_FOUND,
            "late cancelled token fails closed");
    V2_CHECK(PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before + 1], 1, "null", 4) == PBROWSER_OK &&
            PBrowser_ScriptSessionPumpServices(f.session, 21, &delivered) == PBROWSER_OK && delivered == 2 &&
            v2_js(f.session, "aCalls===0&&bOrder.join(',')==='3,done'"), "sibling B survives cancellation");
    V2_CHECK(v2_js(f.session, "var typeOK=false,eventTypeOK=false;try{PositronServices.cancel(1);}catch(e){typeOK=e instanceof TypeError;}"
            "try{PositronServices.request('echo',null,function(){},null);}catch(e){eventTypeOK=e instanceof TypeError;}"
            "typeOK&&eventTypeOK&&!PositronServices.cancel('bad')&&!PositronServices.cancel('4294967296/1')&&"
            "!PositronServices.cancel('1/4294967296')&&!PositronServices.cancel(tokenA+'\\u0000junk')"),
            "cancel and event callback type validation");
    V2_CHECK(v2_js(f.session, "var reclaimed=true;for(var i=0;i<16;i++){var t=PositronServices.request('echo',null,function(){});"
            "reclaimed=PositronServices.cancel(t)&&reclaimed;}reclaimed") && f.cancelled == 17,
            "16 create cancel cycles reclaim C and JS slots");
    before = f.accepted;
    V2_CHECK(v2_js(f.session, "var queuedToken=PositronServices.request('echo',null,function(){aCalls++;},function(){aCalls++;});true"),
            "cancel completed request create");
    V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "4", 1) == PBROWSER_OK &&
            PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, "null", 4) == PBROWSER_OK &&
            v2_js(f.session, "PositronServices.cancel(queuedToken)") && f.cancelled == 17 &&
            PBrowser_ScriptSessionPumpServices(f.session, 21, &delivered) == PBROWSER_OK && delivered == 0,
            "cancel completed token drops event and result without host cancel");

    before = f.accepted;
    V2_CHECK(v2_js(f.session, "PositronServices.request('echo',null,function(){},undefined);true"), "optional event callback");
    memset(nested, '[', 32); nested[32] = '0'; memset(nested + 33, ']', 32); nested[65] = '\0';
    V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, NULL, "0", 1) == PBROWSER_ERROR_ARGUMENT &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "0", 0) == PBROWSER_ERROR_ARGUMENT &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "0", 262145) == PBROWSER_ERROR_LIMIT &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "[1,]", 4) == PBROWSER_ERROR_ARGUMENT &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], nested, 65) == PBROWSER_OK,
            "event fail closed and v2 depth 32");
    memset(nested, '[', 33); nested[33] = '0'; memset(nested + 34, ']', 33); nested[67] = '\0';
    V2_CHECK(PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, nested, 67) == PBROWSER_ERROR_ARGUMENT &&
            PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, "null", 4) == PBROWSER_OK &&
            PBrowser_ScriptSessionPumpServices(f.session, 21, &delivered) == PBROWSER_OK && delivered == 2,
            "depth 33 rejects; event without callback still drains");

    before = f.accepted;
    V2_CHECK(v2_js(f.session, "PositronServices.request('echo',null,function(){});PositronServices.request('echo',null,function(){});true"),
            "revoke pending requests");
    V2_CHECK(PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "0", 1) == PBROWSER_OK &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before + 1], "1", 1) == PBROWSER_OK &&
            PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before + 1], 1, "null", 4) == PBROWSER_OK &&
            PBrowser_ScriptSessionRevokeServices(f.session) == PBROWSER_OK && f.cancelled == 18 && f.guard_ok &&
            PBrowser_ScriptSessionRevokeServices(f.session) == PBROWSER_OK && f.cancelled == 18 &&
            PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "0", 1) == PBROWSER_ERROR_STATE &&
            PBrowser_ScriptSessionCompleteService(f.session, &f.tokens[before], 1, "null", 4) == PBROWSER_ERROR_STATE &&
            v2_js(f.session, "var closed=false;try{PositronServices.request('echo',null,function(){});}catch(e){closed=true;}closed"),
            "revoke drops events/results and cancels awaiting only");
    PBrowser_ScriptSessionDestroy(f.session); f.session = NULL;
    for (i = 0; i < 4; i++) {
        f.session = PBrowser_ScriptSessionCreateEx(5000, PBROWSER_SCRIPT_MAX_MEMORY_LIMIT_BYTES);
        v2_options(&o, &f); before = f.accepted; awaiting = f.cancelled;
        V2_CHECK(f.session != NULL && PBrowser_ScriptSessionRegisterServicesEx(f.session, &o) == PBROWSER_OK &&
                v2_js(f.session, "PositronServices.request('echo',null,function(){});true") &&
                PBrowser_ScriptSessionEmitServiceEvent(f.session, &f.tokens[before], "0", 1) == PBROWSER_OK,
                "repeat destruction with pending event");
        PBrowser_ScriptSessionDestroy(f.session); f.session = NULL;
        V2_CHECK(f.cancelled == awaiting + 1 && f.guard_ok, "destroy cancels and releases event payload");
    }
    disabled = PBrowser_ScriptSessionCreate(5000);
    v2_options(&o, &f); o.max_queued_events = 0; o.max_request_json_bytes = o.max_response_json_bytes = 1;
    V2_CHECK(disabled != NULL && PBrowser_ScriptSessionRegisterServicesEx(disabled, &o) == PBROWSER_OK &&
            v2_js(disabled, "PositronServices.request('echo',0,function(){});true") &&
            PBrowser_ScriptSessionEmitServiceEvent(disabled, &f.tokens[f.accepted - 1], "0", 1) == PBROWSER_ERROR_LIMIT &&
            PBrowser_ScriptSessionCompleteService(disabled, &f.tokens[f.accepted - 1], 1, "0", 1) == PBROWSER_OK &&
            PBrowser_ScriptSessionPumpServices(disabled, 16, &delivered) == PBROWSER_OK && delivered == 1,
            "minimum limits and disabled event queue");
    ok = 1;
done:
    if (runtime != NULL) { PScript_Destroy(runtime); }
    if (f.session != NULL) { PBrowser_ScriptSessionDestroy(f.session); }
    if (disabled != NULL) { PBrowser_ScriptSessionDestroy(disabled); }
    free(payload);
    v2_error[sizeof(v2_error) - 1] = '\0';
    return ok;
}
const char *test1399_browser_service_v2_last_error(void) { return v2_error; }
