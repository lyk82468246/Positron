/*
 * test_host/page_input_tests.c - TEST 1402: Page-level keyboard, pointer
 * swipe and contextmenu override contract across Core and Browser DLLs.
 */
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "positron_core.h"
#include "positron_script.h"
#include "positron_browser.h"

static char page_input_error[256];

#define PI_CHECK(expr, msg) do { \
    if (!(expr)) { \
        _snprintf(page_input_error, sizeof(page_input_error) - 1, \
                "%s (line %d)", (msg), __LINE__); \
        page_input_error[sizeof(page_input_error) - 1] = '\0'; \
        goto done; \
    } \
} while (0)

typedef struct pi_event_binding {
    HANDLE document;
    HANDLE session;
    HANDLE core_listener;
    unsigned int script_listener;
    char event_type[32];
    struct pi_event_binding *next;
} pi_event_binding;

typedef struct pi_host {
    HANDLE document;
    HANDLE session;
    pi_event_binding *events;
    unsigned int next_listener;
} pi_host;

static int pi_has_element(void *pw, const char *id)
{
    pi_host *h;
    char text[8];
    int bytes;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL || id == NULL || id[0] == '\0') {
        return 0;
    }
    if (strcmp(id, PCORE_DOCUMENT_ELEMENT_TOKEN) == 0 ||
            strcmp(id, PCORE_DOCUMENT_BODY_TOKEN) == 0) {
        return 1;
    }
    bytes = 0;
    return PCore_NodeTextContentById(h->document, id, text, sizeof(text),
            &bytes) == 0 ? 1 : 0;
}

static int pi_get_text(void *pw, const char *id, char *buf, int cap,
        int *out_len)
{
    pi_host *h;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL) {
        return -1;
    }
    return PCore_NodeTextContentById(h->document, id, buf, cap, out_len);
}

static int pi_get_title(void *pw, char *buf, int cap, int *out_len)
{
    pi_host *h;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL) {
        return -1;
    }
    return PCore_DocumentTitle(h->document, buf, cap, out_len);
}

static int pi_get_attr(void *pw, const char *id, const char *name,
        char *buf, int cap, int *out_len)
{
    pi_host *h;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL) {
        return -1;
    }
    return PCore_NodeAttributeById(h->document, id, name, buf, cap,
            out_len);
}

static int pi_set_attr(void *pw, const char *id, const char *name,
        const char *value)
{
    (void) pw; (void) id; (void) name; (void) value;
    return -1;
}

static int pi_remove_attr(void *pw, const char *id, const char *name)
{
    (void) pw; (void) id; (void) name;
    return -1;
}

static unsigned int pi_core_event_cb(void *pw, const PCoreEventInfo *info)
{
    pi_event_binding *b;
    PBrowserScriptEventInfoEx ex;
    PCorePointerEventData ptr;
    unsigned int action;

    b = (pi_event_binding *) pw;
    if (b == NULL || b->session == NULL || info == NULL) {
        return PCORE_EVENT_ACTION_NONE;
    }
    memset(&ex, 0, sizeof(ex));
    ex.size = sizeof(ex);
    ex.base.size = sizeof(ex.base);
    ex.base.phase = info->phase;
    ex.base.bubbles = info->bubbles;
    ex.base.cancelable = info->cancelable;
    ex.base.trusted = info->trusted;
    ex.base.default_prevented = info->default_prevented;
    ex.base.key = info->key;
    ex.base.key_code = info->key_code;
    ex.base.char_code = info->char_code;
    ex.base.repeat = info->repeat;
    ex.base.shift = info->shift;
    ex.base.ctrl = info->ctrl;
    ex.base.alt = info->alt;
    ex.base.input_type = info->input_type;
    ex.base.data = info->data;
    ex.base.is_composing = info->is_composing;
    ex.base.target_id = info->target_id;
    ex.base.current_target_id = info->current_target_id;
    memset(&ptr, 0, sizeof(ptr));
    ptr.struct_size = sizeof(ptr);
    if (b->document != NULL &&
            PCore_EventGetCurrentPointerData(b->document, &ptr) == 1) {
        ex.has_pointer = 1;
        ex.client_x = ptr.client_x;
        ex.client_y = ptr.client_y;
        ex.button = ptr.button;
        ex.buttons = ptr.buttons;
        ex.pointer_id = ptr.pointer_id;
        ex.pointer_type = ptr.pointer_type;
        action = PBrowser_ScriptSessionDispatchEventEx(b->session,
                b->script_listener, b->event_type, &ex);
    } else {
        action = PBrowser_ScriptSessionDispatchEvent(b->session,
                b->script_listener, b->event_type, &ex.base);
    }
    return (action & PBROWSER_SCRIPT_EVENT_ACTION_PREVENT_DEFAULT) != 0 ?
            PCORE_EVENT_ACTION_PREVENT_DEFAULT : PCORE_EVENT_ACTION_NONE;
}

static unsigned int pi_add_listener(void *pw, const char *element_id,
        const char *event_type, int capture)
{
    pi_host *h;
    pi_event_binding *b;
    HANDLE listener;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL || h->session == NULL ||
            element_id == NULL || event_type == NULL ||
            strlen(event_type) >= sizeof(b->event_type)) {
        return 0;
    }
    b = (pi_event_binding *) calloc(1, sizeof(*b));
    if (b == NULL) {
        return 0;
    }
    b->document = h->document;
    b->session = h->session;
    b->script_listener = ++h->next_listener;
    strcpy(b->event_type, event_type);
    listener = PCore_EventListenerAdd(h->document, element_id, event_type,
            capture, pi_core_event_cb, b);
    if (listener == NULL) {
        free(b);
        return 0;
    }
    b->core_listener = listener;
    b->next = h->events;
    h->events = b;
    return b->script_listener;
}

static int pi_remove_listener(void *pw, unsigned int script_listener)
{
    pi_host *h;
    pi_event_binding *b;
    pi_event_binding *prev;

    h = (pi_host *) pw;
    if (h == NULL) {
        return -1;
    }
    prev = NULL;
    b = h->events;
    while (b != NULL && b->script_listener != script_listener) {
        prev = b;
        b = b->next;
    }
    if (b == NULL) {
        return 0;
    }
    if (prev != NULL) {
        prev->next = b->next;
    } else {
        h->events = b->next;
    }
    if (h->document != NULL && b->core_listener != NULL) {
        (void) PCore_EventListenerRemove(h->document, b->core_listener);
    }
    free(b);
    return 1;
}

static int pi_doc_key_dispatch(void *pw,
        const PBrowserScriptDocumentKeyEventInfo *info,
        int *out_default_allowed)
{
    pi_host *h;
    PCoreKeyEventDataEx data;
    int rc;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL || info == NULL ||
            out_default_allowed == NULL) {
        return -1;
    }
    memset(&data, 0, sizeof(data));
    data.struct_size = sizeof(data);
    data.key = info->key;
    data.key_code = info->key_code;
    data.char_code = info->char_code;
    data.repeat = info->repeat;
    data.shift = info->shift;
    data.ctrl = info->ctrl;
    data.alt = info->alt;
    data.is_composing = info->is_composing;
    *out_default_allowed = 1;
    rc = PCore_EventDispatchKeyExToDocument(h->document, info->event_type,
            info->bubbles, info->cancelable, &data, out_default_allowed);
    return rc < 0 ? -1 : 0;
}

static int pi_pointer_dispatch(void *pw,
        const PBrowserScriptPointerEventInfo *info,
        int *out_default_allowed)
{
    pi_host *h;
    PCorePointerEventData data;
    int rc;

    h = (pi_host *) pw;
    if (h == NULL || h->document == NULL || info == NULL ||
            out_default_allowed == NULL) {
        return -1;
    }
    memset(&data, 0, sizeof(data));
    data.struct_size = sizeof(data);
    data.client_x = info->client_x;
    data.client_y = info->client_y;
    data.button = info->button;
    data.buttons = info->buttons;
    data.pointer_id = info->pointer_id;
    data.pointer_type = info->pointer_type;
    data.shift = info->shift;
    data.ctrl = info->ctrl;
    data.alt = info->alt;
    *out_default_allowed = 1;
    rc = PCore_EventDispatchPointerAt(h->document, info->x, info->y,
            info->event_type, info->bubbles, info->cancelable, &data,
            out_default_allowed);
    return rc < 0 ? -1 : 0;
}

static int pi_eval_true(HANDLE session, const char *expr)
{
    const char *res;

    if (PBrowser_ScriptSessionEvaluate(session, expr, -1) != PSCRIPT_OK) {
        return 0;
    }
    res = PBrowser_ScriptSessionGetResult(session);
    return res != NULL && strcmp(res, "true") == 0;
}

BOOL test1402_page_input_override_contract(void)
{
    static const char HTML[] =
            "<!doctype html><html><head><style>"
            "body{margin:0;padding:0;}"
            "#board{width:160px;height:160px;background:#bbada0;}"
            "#outside{width:160px;height:40px;background:#eee;}"
            "</style></head><body>"
            "<div id=\"board\"></div>"
            "<div id=\"outside\"></div>"
            "</body></html>";
    pi_host host;
    HANDLE doc;
    HANDLE session;
    PBrowserScriptDomReadCallbacksEx dom_read;
    PBrowserScriptDomAttributeCallbacks dom_attr;
    PBrowserScriptEventCallbacks event_cbs;
    PBrowserScriptDocumentKeyCallbacks doc_key_cbs;
    PBrowserScriptPointerCallbacks ptr_cbs;
    PCoreKeyEventDataEx core_key;
    PCorePointerEventData core_ptr;
    PBrowserScriptDocumentKeyEventInfo key_ev;
    PBrowserScriptPointerEventInfo ptr_ev;
    int allowed;
    BOOL ok;

    memset(&host, 0, sizeof(host));
    doc = NULL;
    session = NULL;
    ok = FALSE;
    page_input_error[0] = '\0';

    PI_CHECK(PCore_Init() == 0, "PCore_Init failed");
    PCore_SetViewport(240, 320, 96);
    doc = PCore_ParseHTML(HTML, (int) strlen(HTML));
    PI_CHECK(doc != NULL, "PCore_ParseHTML failed");
    PI_CHECK(PCore_StyleDocument(doc, NULL) == 0, "PCore_StyleDocument failed");
    PI_CHECK(PCore_LayoutDocument(doc, 240, 320) == 0, "PCore_LayoutDocument failed");

    /* Fail-closed Core API guards before registering any listeners. */
    memset(&core_key, 0, sizeof(core_key));
    core_key.struct_size = sizeof(core_key);
    core_key.key = "ArrowUp";
    allowed = 0;
    PI_CHECK(PCore_EventDispatchKeyExToDocument(NULL, "keydown", 1, 1,
            &core_key, &allowed) == -1 && allowed == 1,
            "NULL doc key dispatch must fail closed");
    PI_CHECK(PCore_EventDispatchKeyExToDocument(doc, "keypress", 1, 1,
            &core_key, &allowed) == -1 && allowed == 1,
            "unsupported key event type must fail closed");
    memset(&core_ptr, 0, sizeof(core_ptr));
    core_ptr.struct_size = sizeof(core_ptr);
    PI_CHECK(PCore_EventGetCurrentPointerData(doc, &core_ptr) == 0,
            "GetCurrentPointerData outside callback must return 0");
    core_ptr.pointer_type = "pen";
    PI_CHECK(PCore_EventDispatchPointerAt(doc, 20, 20, "pointerdown", 1, 1,
            &core_ptr, &allowed) == -1 && allowed == 1,
            "unsupported pointer_type must fail closed");
    core_ptr.pointer_type = "touch";
    PI_CHECK(PCore_EventDispatchPointerAt(doc, 20, 20, "click", 1, 1,
            &core_ptr, &allowed) == -1 && allowed == 1,
            "unsupported pointer event_type must fail closed");

    session = PBrowser_ScriptSessionCreate(5000UL);
    PI_CHECK(session != NULL, "ScriptSessionCreate failed");
    host.document = doc;
    host.session = session;

    /* Unregistered Browser dispatch must fail closed. */
    memset(&key_ev, 0, sizeof(key_ev));
    key_ev.size = sizeof(key_ev);
    key_ev.event_type = "keydown";
    key_ev.bubbles = 1;
    key_ev.cancelable = 1;
    key_ev.key = "ArrowUp";
    key_ev.key_code = 38;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchDocumentKeyEvent(session, &key_ev,
            &allowed) == PSCRIPT_ERROR_ARGUMENT && allowed == 1,
            "unregistered document key dispatch must fail closed");

    memset(&ptr_ev, 0, sizeof(ptr_ev));
    ptr_ev.size = sizeof(ptr_ev);
    ptr_ev.x = 40;
    ptr_ev.y = 40;
    ptr_ev.event_type = "pointerdown";
    ptr_ev.bubbles = 1;
    ptr_ev.cancelable = 1;
    ptr_ev.client_x = 40;
    ptr_ev.client_y = 40;
    ptr_ev.button = 0;
    ptr_ev.buttons = 1;
    ptr_ev.pointer_id = 1;
    ptr_ev.pointer_type = "touch";
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_ERROR_ARGUMENT && allowed == 1,
            "unregistered pointer dispatch must fail closed");

    memset(&dom_read, 0, sizeof(dom_read));
    dom_read.size = sizeof(dom_read);
    dom_read.pw = &host;
    dom_read.has_element = pi_has_element;
    dom_read.get_text = pi_get_text;
    dom_read.get_document_title = pi_get_title;
    PI_CHECK(PBrowser_ScriptSessionRegisterDomReadCallbacksEx(session,
            &dom_read) == PSCRIPT_OK, "register dom read failed");

    memset(&dom_attr, 0, sizeof(dom_attr));
    dom_attr.size = sizeof(dom_attr);
    dom_attr.pw = &host;
    dom_attr.get_attribute = pi_get_attr;
    dom_attr.set_attribute = pi_set_attr;
    dom_attr.remove_attribute = pi_remove_attr;
    PI_CHECK(PBrowser_ScriptSessionRegisterDomAttributeCallbacks(session,
            &dom_attr) == PSCRIPT_OK, "register dom attr failed");

    memset(&event_cbs, 0, sizeof(event_cbs));
    event_cbs.size = sizeof(event_cbs);
    event_cbs.pw = &host;
    event_cbs.add_listener = pi_add_listener;
    event_cbs.remove_listener = pi_remove_listener;
    PI_CHECK(PBrowser_ScriptSessionRegisterEventCallbacks(session,
            &event_cbs) == PSCRIPT_OK, "register event callbacks failed");

    memset(&doc_key_cbs, 0, sizeof(doc_key_cbs));
    doc_key_cbs.size = sizeof(doc_key_cbs);
    doc_key_cbs.pw = &host;
    doc_key_cbs.dispatch_document_key = pi_doc_key_dispatch;
    PI_CHECK(PBrowser_ScriptSessionRegisterDocumentKeyCallbacks(session,
            &doc_key_cbs) == PSCRIPT_OK, "register doc key callbacks failed");

    memset(&ptr_cbs, 0, sizeof(ptr_cbs));
    ptr_cbs.size = sizeof(ptr_cbs);
    ptr_cbs.pw = &host;
    ptr_cbs.dispatch_pointer = pi_pointer_dispatch;
    PI_CHECK(PBrowser_ScriptSessionRegisterPointerCallbacks(session,
            &ptr_cbs) == PSCRIPT_OK, "register pointer callbacks failed");

    PI_CHECK(PBrowser_ScriptSessionEvaluateBootstrap(session) == PSCRIPT_OK,
            "EvaluateBootstrap failed");

    /* Install Slice 1 (keyboard) listeners. */
    PI_CHECK(pi_eval_true(session,
            "(function(){"
            "window.__log=[];"
            "window.__lastKey='';"
            "window.addEventListener('keydown',function(e){"
            "  window.__log.push('win-cap:'+e.key);"
            "  if(e.key==='ArrowLeft'){e.preventDefault();e.stopPropagation();}"
            "},true);"
            "document.addEventListener('keydown',function(e){"
            "  window.__log.push('doc-cap:'+e.key);"
            "},true);"
            "document.body.addEventListener('keydown',function(e){"
            "  window.__log.push('body:'+e.key+':'+e.which);"
            "});"
            "function sharedFn(e){window.__log.push('doc-bub:'+e.type+':'+e.key);"
            "  if(e.key==='ArrowDown'){e.preventDefault();}}"
            "window.__sharedFn=sharedFn;"
            "document.addEventListener('keydown',sharedFn);"
            "document.addEventListener('keyup',sharedFn);"
            "window.addEventListener('keydown',function(e){"
            "  window.__log.push('win-bub:'+e.key+':'+(e.defaultPrevented?'1':'0'));"
            "});"
            "return true;"
            "})();"), "install keyboard listeners failed");

    /* 1. Uncanceled ArrowUp keydown: full capture->body->bubble order. */
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchDocumentKeyEvent(session, &key_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "uncanceled ArrowUp should allow default");
    PI_CHECK(pi_eval_true(session,
            "window.__log.join(',')==="
            "'win-cap:ArrowUp,doc-cap:ArrowUp,body:ArrowUp:38,"
            "doc-bub:keydown:ArrowUp,win-bub:ArrowUp:0'"),
            "ArrowUp propagation order mismatch");

    /* 2. Canceled ArrowDown keydown: document prevents default, window sees defaultPrevented. */
    PI_CHECK(pi_eval_true(session, "window.__log=[];true;"), "clear log");
    key_ev.key = "ArrowDown";
    key_ev.key_code = 40;
    allowed = 1;
    PI_CHECK(PBrowser_ScriptSessionDispatchDocumentKeyEvent(session, &key_ev,
            &allowed) == PSCRIPT_OK && allowed == 0,
            "canceled ArrowDown must set default_allowed=0");
    PI_CHECK(pi_eval_true(session,
            "window.__log.join(',')==="
            "'win-cap:ArrowDown,doc-cap:ArrowDown,body:ArrowDown:40,"
            "doc-bub:keydown:ArrowDown,win-bub:ArrowDown:1'"),
            "ArrowDown cancel propagation mismatch");

    /* 3. Window capture stopPropagation + preventDefault on ArrowLeft. */
    PI_CHECK(pi_eval_true(session, "window.__log=[];true;"), "clear log");
    key_ev.key = "ArrowLeft";
    key_ev.key_code = 37;
    allowed = 1;
    PI_CHECK(PBrowser_ScriptSessionDispatchDocumentKeyEvent(session, &key_ev,
            &allowed) == PSCRIPT_OK && allowed == 0,
            "window capture ArrowLeft must prevent default");
    PI_CHECK(pi_eval_true(session,
            "window.__log.join(',')==='win-cap:ArrowLeft'"),
            "window capture stopPropagation must block DOM listeners");

    /* 4. removeEventListener('keydown', sharedFn) must keep 'keyup' intact. */
    PI_CHECK(pi_eval_true(session,
            "document.removeEventListener('keydown',window.__sharedFn);"
            "window.__log=[];true;"), "remove keydown listener");
    key_ev.event_type = "keyup";
    key_ev.cancelable = 0;
    key_ev.key = "ArrowUp";
    key_ev.key_code = 38;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchDocumentKeyEvent(session, &key_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "keyup must remain non-cancelable");
    PI_CHECK(pi_eval_true(session,
            "window.__log.join(',')==='doc-bub:keyup:ArrowUp'"),
            "keyup shared listener should survive keydown removal");

    /* Install Slice 2 (pointer swipe + contextmenu) listeners. */
    PI_CHECK(pi_eval_true(session,
            "(function(){"
            "window.__plog=[];"
            "var board=document.getElementById('board');"
            "if(!board){return false;}"
            "board.addEventListener('pointerdown',function(e){"
            "  window.__plog.push('board-down:'+e.clientX+','+e.clientY+':'+e.pointerType+':'+e.buttons+':'+e.target.id);"
            "  e.preventDefault();"
            "});"
            "board.addEventListener('contextmenu',function(e){"
            "  window.__plog.push('board-ctx:'+e.button+':'+e.clientX+','+e.clientY);"
            "  e.preventDefault();"
            "});"
            "document.addEventListener('pointermove',function(e){"
            "  window.__plog.push('doc-move:'+e.clientX+','+e.clientY+':'+e.button+':'+e.buttons);"
            "});"
            "document.addEventListener('pointerup',function(e){"
            "  window.__plog.push('doc-up:'+e.clientX+','+e.clientY+':'+e.button+':'+e.buttons);"
            "});"
            "document.addEventListener('pointercancel',function(e){"
            "  window.__plog.push('doc-cancel:'+e.clientX+','+e.clientY);"
            "});"
            "window.addEventListener('pointerup',function(e){"
            "  window.__plog.push('win-up:'+e.clientX+','+e.clientY);"
            "});"
            "return true;"
            "})();"), "install pointer listeners failed");

    /* 5. pointerdown inside #board calls preventDefault -> default_allowed=0. */
    allowed = 1;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 0,
            "board pointerdown should prevent default panning");

    /* 6. pointerdown inside #outside does not prevent default -> default_allowed=1. */
    ptr_ev.x = 40;
    ptr_ev.y = 180;
    ptr_ev.client_x = 40;
    ptr_ev.client_y = 180;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "outside pointerdown should keep default panning");

    /* 7. pointermove & off-box pointerup reach document + window with exact CSS coords. */
    ptr_ev.event_type = "pointermove";
    ptr_ev.x = 120;
    ptr_ev.y = 55;
    ptr_ev.client_x = 120;
    ptr_ev.client_y = 55;
    ptr_ev.button = -1;
    ptr_ev.buttons = 1;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "pointermove dispatch failed");

    ptr_ev.event_type = "pointerup";
    ptr_ev.x = -10;
    ptr_ev.y = -10;
    ptr_ev.client_x = -10;
    ptr_ev.client_y = -10;
    ptr_ev.button = 0;
    ptr_ev.buttons = 0;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "off-box pointerup dispatch failed");

    ptr_ev.event_type = "pointercancel";
    ptr_ev.cancelable = 0;
    ptr_ev.x = 10;
    ptr_ev.y = 15;
    ptr_ev.client_x = 10;
    ptr_ev.client_y = 15;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "pointercancel dispatch failed");

    /* 8. contextmenu on #board prevented, on #outside allowed. */
    ptr_ev.event_type = "contextmenu";
    ptr_ev.cancelable = 1;
    ptr_ev.x = 60;
    ptr_ev.y = 60;
    ptr_ev.client_x = 60;
    ptr_ev.client_y = 60;
    ptr_ev.button = 2;
    ptr_ev.buttons = 0;
    ptr_ev.pointer_type = "mouse";
    allowed = 1;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 0,
            "board contextmenu should be prevented");

    ptr_ev.x = 60;
    ptr_ev.y = 180;
    ptr_ev.client_x = 60;
    ptr_ev.client_y = 180;
    allowed = 0;
    PI_CHECK(PBrowser_ScriptSessionDispatchPointerEvent(session, &ptr_ev,
            &allowed) == PSCRIPT_OK && allowed == 1,
            "outside contextmenu should allow default");

    PI_CHECK(pi_eval_true(session,
            "window.__plog.join('|')==="
            "'board-down:40,40:touch:1:board|"
            "doc-move:120,55:-1:1|"
            "doc-up:-10,-10:0:0|"
            "win-up:-10,-10|"
            "doc-cancel:10,15|"
            "board-ctx:2:60,60'"),
            "pointer/contextmenu log mismatch");

    PI_CHECK(PBrowser_ScriptSessionUnregisterDocumentKeyCallbacks(session) ==
            PSCRIPT_OK, "unregister doc key failed");
    PI_CHECK(PBrowser_ScriptSessionUnregisterPointerCallbacks(session) ==
            PSCRIPT_OK, "unregister pointer failed");
    ok = TRUE;

done:
    while (host.events != NULL) {
        pi_event_binding *next = host.events->next;
        if (doc != NULL && host.events->core_listener != NULL) {
            (void) PCore_EventListenerRemove(doc, host.events->core_listener);
        }
        free(host.events);
        host.events = next;
    }
    if (session != NULL) {
        PBrowser_ScriptSessionDestroy(session);
    }
    if (doc != NULL) {
        PCore_FreeDocument(doc);
    }
    return ok;
}

const char *test1402_page_input_override_last_error(void)
{
    return page_input_error[0] != '\0' ? page_input_error : "unknown failure";
}
