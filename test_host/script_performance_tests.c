/* Public Script timing and trusted bytecode cache contracts; no product code. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "positron_browser.h"
#include "positron_script.h"
#include "positron_core.h"

static int batch_b_typed(void *pw, const PScriptTypedValue *args,
        int count, PScriptTypedResult *out)
{
    HANDLE script;
    int capacity;

    script = *(HANDLE *) pw;
    if (count != 2 || args[0].type != PSCRIPT_TYPED_INT) return 1;
    if (args[0].integer == 1) return 1;
    if (args[0].integer == 2) {
        out->value.type = 99;
        return 0;
    }
    if (args[0].integer == 3) {
        out->value.type = PSCRIPT_TYPED_STRING;
        out->value.length = PSCRIPT_MAX_SOURCE_BYTES + 1;
        return 0;
    }
    if (args[0].integer == 4) {
        if (PScript_Evaluate(script, "1", -1) != PSCRIPT_ERROR_ARGUMENT ||
                PScript_SetGlobalString(script, "bad", -1, "bad", -1) !=
                PSCRIPT_ERROR_ARGUMENT ||
                PScript_CallGlobalJson(script, "echo", -1, "[0,1]", -1) !=
                PSCRIPT_ERROR_ARGUMENT ||
                PScript_RegisterTypedNative(script, "bad", -1, 1,
                batch_b_typed, pw) != PSCRIPT_ERROR_ARGUMENT ||
                PScript_CollectGarbage(script) != PSCRIPT_ERROR_ARGUMENT) return 1;
        PScript_Destroy(script);
    }
    if (args[0].integer == 5 || args[0].integer == 6) {
        out->reserve(out->buffer_pw, args[0].integer == 5 ?
                PSCRIPT_MAX_SOURCE_BYTES + 1 : 2048);
        return 1;
    }
    if (args[0].integer == 7) {
        Sleep(40);
    }
    out->value = args[1];
    if (args[1].type == PSCRIPT_TYPED_STRING) {
        capacity = args[1].length + 1;
        if (capacity > out->capacity) {
            out->buffer = out->reserve(out->buffer_pw, capacity);
            if (out->buffer == NULL) return 1;
            out->capacity = capacity;
        }
        memcpy(out->buffer, args[1].string, (size_t) args[1].length);
        out->buffer[args[1].length] = '\0';
        out->value.string = out->buffer;
    }
    return 0;
}

static int batch_b_json(void *pw, const char *args, int length,
        char *out, int capacity, int *out_len)
{
    (void) pw; (void) args; (void) length;
    if (capacity < 5) return 1;
    memcpy(out, "true", 5);
    *out_len = 4;
    return 0;
}

static BOOL batch_b_transport_contract(void)
{
    static const char source[] =
            "var saved=echo;(function(){function check(v){if(echo(0,v)!==v){throw Error('parity');}}"
            "check(null);check(undefined);check(true);check(false);check(-2147483648);"
            "check(2147483647);check('');check('short');check('a\\u0000b');"
            "var s=new Array(300).join('\\u4e2d');check(s);check(echo(4,s));"
            "var errors=0;function bad(f){try{f();}catch(e){errors++;}}"
            "bad(function(){echo(1,s);});bad(function(){echo(2,0);});"
            "bad(function(){echo(3,0);});bad(function(){echo();});"
            "bad(function(){echo(0,{});});bad(function(){echo(0,[]);});"
            "bad(function(){echo(0,1.5);});bad(function(){echo(0,NaN);});"
            "bad(function(){echo(0,Infinity);});bad(function(){echo(0,2147483648);});"
            "bad(function(){echo.apply(null,new Array(17));});"
            "bad(function(){echo(0,function(){});});"
            "bad(function(){echo(0,new Array(393218).join('x'));});"
            "for(var i=0;i<64;i++){bad(function(){echo(6,0);});}"
            "return errors===77&&echo(0,'after errors')==='after errors';})();";
    HANDLE script;
    BOOL ok;

    script = PScript_CreateEx(5000, 2UL * 1024UL * 1024UL);
    ok = script != NULL &&
            PScript_RegisterTypedNative(script, "echo", -1, 2,
            batch_b_typed, &script) == PSCRIPT_ERROR_ARGUMENT &&
            PScript_RegisterTypedNative(script, "echo", -1, 1, NULL,
            &script) == PSCRIPT_ERROR_ARGUMENT &&
            PScript_RegisterTypedNative(script, "echo", -1, 1,
            batch_b_typed, &script) == PSCRIPT_OK &&
            PScript_Evaluate(script, source, sizeof(source) - 1) == PSCRIPT_OK &&
            strcmp(PScript_GetResult(script), "true") == 0 &&
            PScript_CollectGarbage(script) == PSCRIPT_OK &&
            PScript_GetMemoryUsed(script) < PScript_GetMemoryLimit(script);
    if (ok) ok = PScript_GetNativeFunctionCount(script) == 1 &&
            PScript_RegisterGlobalJsonFunction(script, "echo", -1,
            batch_b_json, NULL) == PSCRIPT_OK &&
            PScript_Evaluate(script, "saved(0,null)===true;", -1) == PSCRIPT_OK &&
            strcmp(PScript_GetResult(script), "true") == 0 &&
            PScript_UnregisterGlobalJsonFunction(script, "echo", -1) == PSCRIPT_OK &&
            PScript_RegisterGlobalJsonFunction(script, "other", -1,
            batch_b_json, NULL) == PSCRIPT_OK &&
            PScript_Evaluate(script, "var gone=false;try{saved(0,1);}catch(e){gone=true;}gone;",
            -1) == PSCRIPT_OK && strcmp(PScript_GetResult(script), "true") == 0 &&
            PScript_RegisterTypedNative(script, "echo", -1, 1,
            batch_b_typed, &script) == PSCRIPT_OK &&
            PScript_GetNativeFunctionCount(script) == 2 &&
            PScript_Evaluate(script, "saved(0,'new slot')==='new slot'&&other();", -1) ==
            PSCRIPT_OK && strcmp(PScript_GetResult(script), "true") == 0;
    PScript_Destroy(script);
    script = PScript_CreateEx(5000, 128UL * 1024UL);
    if (ok) ok = script != NULL &&
            PScript_RegisterTypedNative(script, "echo", -1, 1,
            batch_b_typed, &script) == PSCRIPT_OK &&
            PScript_Evaluate(script, "var caught=false;try{echo(5,0);}catch(e){caught=true;}"
            "caught&&echo(0,3)===3;", -1) == PSCRIPT_OK &&
            strcmp(PScript_GetResult(script), "true") == 0;
    PScript_Destroy(script);
    script = PScript_Create(20);
    if (ok) ok = script != NULL &&
            PScript_RegisterTypedNative(script, "echo", -1, 1,
            batch_b_typed, &script) == PSCRIPT_OK &&
            PScript_Evaluate(script, "echo(7,0);", -1) == PSCRIPT_ERROR_TIMEOUT &&
            PScript_Evaluate(script, "echo(0,3);", -1) == PSCRIPT_OK &&
            strcmp(PScript_GetResult(script), "3") == 0;
    PScript_Destroy(script);
    return ok;
}

typedef struct batch_b_dom_fixture {
    HANDLE doc;
    int attributes;
    int texts;
    int relations;
    int fail;
    int queries;
    int query_fail;
    int child_ids;
    int child_relations;
    int child_mode;
} batch_b_dom_fixture;

static int batch_b_has(void *pw, const char *id)
{
    return PCore_NodeExistsById(((batch_b_dom_fixture *) pw)->doc, id);
}

static int batch_b_text(void *pw, const char *id, char *out, int cap, int *len)
{
    batch_b_dom_fixture *f;
    f = (batch_b_dom_fixture *) pw;
    f->texts++;
    return PCore_NodeTextContentById(f->doc, id, out, cap, len);
}

static int batch_b_attribute(void *pw, const char *id, const char *name,
        char *out, int cap, int *len)
{
    batch_b_dom_fixture *f;
    int rc;
    f = (batch_b_dom_fixture *) pw;
    f->attributes++;
    if (f->fail == 1) return -1;
    if (f->fail == 2) { *len = cap == 256 ? 300 : 302; return 0; }
    if (f->fail == 3) { *len = -1; return 0; }
    if (f->fail == 4) { *len = 65536; return 0; }
    rc = PCore_NodeAttributeById(f->doc, id, name, out, cap, len);
    return rc == 2 ? 1 : (rc == 0 ? 0 : -1);
}

static int batch_b_set(void *pw, const char *id, const char *name, const char *value)
{
    return PCore_NodeSetAttributeById(((batch_b_dom_fixture *) pw)->doc,
            id, name, value) == 0 ? 1 : -1;
}

static int batch_b_remove(void *pw, const char *id, const char *name)
{
    return PCore_NodeRemoveAttributeById(((batch_b_dom_fixture *) pw)->doc,
            id, name) == 0 ? 1 : -1;
}

static int batch_b_relation(void *pw, const char *id, unsigned int kind,
        unsigned int index, char *out, int cap, int *len, int *number)
{
    batch_b_dom_fixture *f;
    int rc;
    f = (batch_b_dom_fixture *) pw;
    f->relations++;
    if (kind == PCORE_NODE_RELATION_CHILD_COUNT ||
            kind == PCORE_NODE_RELATION_FIRST_CHILD) f->child_relations++;
    rc = PCore_NodeRelationById(f->doc, id, kind, index, out, cap, len, number);
    return rc == 1 ? -1 : rc;
}

static BOOL batch_b_dom_contract(void (*progress)(const char *))
{
    static const char html[] = "<html><body><div id='b' class='one two'>short"
            "<span id='kid'>child</span></div></body></html>";
    static const char checks[] =
            "var b=document.getElementById('b');var l=b.classList;"
            "var assertion=0;function ck(v){assertion++;if(!v){throw Error('Batch B DOM '+assertion);}}"
            "ck(b.getAttribute('missing')===null&&!b.hasAttribute('missing'));"
            "b.setAttribute('empty','');ck(b.getAttribute('empty')===''&&b.hasAttribute('empty'));"
            "var s=new Array(300).join('\\u4e2d');b.setAttribute('long',s);ck(b.getAttribute('long')===s);"
            "b.removeAttribute('long');ck(b.getAttribute('long')===null);"
            "ck(l.contains('one')&&l.contains('one')&&!l.contains('on')&&!l.contains('one two'));"
            "b.className=' three\\t four ';ck(!l.contains('one')&&l.contains('four'));"
            "b.setAttribute('class','five six');ck(l.contains('five')&&!l.contains('three'));"
            "l.add('seven');l.remove('six');ck(l.contains('seven')&&!l.contains('six'));"
            "ck(l.toggle('seven')===false&&!l.contains('seven'));"
            "ck(l.replace('five','eight')&&l.contains('eight'));"
            "ck(b.tagName==='DIV'&&b.id==='b'&&b.nodeType===1&&b.children.length===1);"
            "ck(b.firstElementChild.id==='kid'&&b.firstElementChild.parentElement===b);"
            "ck(__pcoreGetNodeRelation('kid',1,0)==='b');"
            "ck(__pcoreGetNodeRelation('b',6,0)===1);"
            "ck(__pcoreGetNodeRelation('b',15,0)===3);"
            "ck(__pcoreGetNodeRelation('kid',5,0)===null);"
            "ck(b.querySelector('span#kid')===b.firstElementChild);"
            "ck(b.matches('div#b.eight[class][class=\"eight\"]'));"
            "b.removeAttribute('class');ck(!l.contains('eight'));true;";
    batch_b_dom_fixture f;
    PBrowserScriptDomReadCallbacks read;
    PBrowserScriptDomAttributeCallbacks attr;
    PBrowserScriptDomRelationCallbacks relation;
    HANDLE session;
    BOOL ok;
    char text[900];
    char detail[256];
    int stage;
    int rc;
    int i;

    memset(&f, 0, sizeof(f));
    f.doc = PCore_ParseHTML(html, sizeof(html) - 1);
    session = PBrowser_ScriptSessionCreate(8000);
    memset(&read, 0, sizeof(read));
    read.size = sizeof(read); read.pw = &f;
    read.has_element = batch_b_has; read.get_text = batch_b_text;
    memset(&attr, 0, sizeof(attr));
    attr.size = sizeof(attr); attr.pw = &f;
    attr.get_attribute = batch_b_attribute; attr.set_attribute = batch_b_set;
    attr.remove_attribute = batch_b_remove;
    memset(&relation, 0, sizeof(relation));
    relation.size = sizeof(relation); relation.pw = &f;
    relation.get_relation = batch_b_relation;
    stage = 0; rc = 0;
    ok = f.doc != NULL && session != NULL;
    if (ok) { stage = 1; rc = PBrowser_ScriptSessionRegisterDomReadCallbacks(session, &read); ok = rc == PSCRIPT_OK; }
    if (ok) { stage = 2; rc = PBrowser_ScriptSessionRegisterDomAttributeCallbacks(session, &attr); ok = rc == PSCRIPT_OK; }
    if (ok) { stage = 3; rc = PBrowser_ScriptSessionRegisterDomRelationCallbacks(session, &relation); ok = rc == PSCRIPT_OK; }
    if (ok) { stage = 4; rc = PBrowser_ScriptSessionEvaluateBootstrap(session); ok = rc == PSCRIPT_OK; }
    if (ok) { stage = 5; rc = PBrowser_ScriptSessionEvaluate(session, checks, sizeof(checks) - 1); ok = rc == PSCRIPT_OK; }
    /* Exactly one callback for short/empty/missing results, two for long data. */
    if (ok) {
        stage = 6;
        f.attributes = 0; f.texts = 0; f.relations = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
            "ck(b.getAttribute('empty')==='');ck(b.textContent==='shortchild');"
            "ck(__pcoreGetNodeRelation('b',7,0).toLowerCase()==='div');true;", -1) == PSCRIPT_OK &&
            f.attributes == 1 && f.texts == 1 && f.relations == 1;
    }
    for (i = 0; i < 897; i += 3) memcpy(text + i, "\xe4\xb8\xad", 3);
    text[897] = '\0';
    if (ok) {
        stage = 7;
        f.texts = 0; f.attributes = 0;
        ok = PCore_NodeSetTextContentById(f.doc, "kid", text) == 0 &&
            PCore_NodeSetAttributeById(f.doc, "b", "long", text) == 0 &&
            PBrowser_ScriptSessionEvaluate(session,
            "ck(b.firstElementChild.textContent===s);ck(b.getAttribute('long')===s);true;",
            -1) == PSCRIPT_OK && f.texts == 2 && f.attributes == 2;
    }
    if (ok) {
        stage = 8; f.relations = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "ck(__pcoreGetNodeRelation('kid',19,0)===s);true;", -1) == PSCRIPT_OK &&
                f.relations == 2;
    }
    if (ok) {
        stage = 9; f.attributes = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "[255,256,257].forEach(function(n){var v=new Array(n+1).join('x');"
                "b.setAttribute('boundary',v);ck(b.getAttribute('boundary')===v);});true;",
                -1) == PSCRIPT_OK && f.attributes == 5;
    }
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "var boundaryLength=255;true;", -1) == PSCRIPT_OK;
    for (i = 255; ok && i <= 257; i++) {
        stage = 10; f.texts = 0;
        memset(text, 'x', (size_t) i); text[i] = '\0';
        ok = PCore_NodeSetTextContentById(f.doc, "kid", text) == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(document.getElementById('kid').textContent==="
                "new Array(boundaryLength+1).join('x'));boundaryLength++;true;",
                -1) == PSCRIPT_OK && f.texts == (i == 255 ? 1 : 2);
    }
    if (ok) {
        stage = 11; f.texts = 0;
        ok = PCore_NodeSetTextContentById(f.doc, "kid", "") == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(document.getElementById('kid').textContent==='');true;", -1) ==
                PSCRIPT_OK && f.texts == 1;
    }
    if (ok) {
        stage = 12; f.attributes = 0;
        ok = PCore_NodeSetAttributeById(f.doc, "b", "class", "eight") == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(l.contains('eight'));true;", -1) == PSCRIPT_OK && f.attributes == 1;
    }
    if (ok) {
        stage = 13; f.attributes = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "ck(!b.matches('span[missing]'));true;", -1) == PSCRIPT_OK && f.attributes == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(b.matches('div.eight[class][class=\"eight\"]'));true;", -1) == PSCRIPT_OK &&
                f.attributes == 1;
    }
    f.fail = 1;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "var caught=false;try{b.getAttribute('long');}catch(e){caught=true;}ck(caught);true;",
            -1) == PSCRIPT_OK;
    for (i = 2; ok && i <= 4; i++) {
        stage = 14; f.fail = i;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "caught=false;try{b.getAttribute('long');}catch(e){caught=true;}ck(caught);true;",
                -1) == PSCRIPT_OK;
    }
    f.fail = 0;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "ck(b.getAttribute('long')===s);true;", -1) == PSCRIPT_OK;
    if (!ok && progress != NULL) {
        _snprintf(detail, sizeof(detail) - 1, "Batch B DOM stage=%d rc=%d: %s; attr=%d text=%d relation=%d",
                stage, rc, PBrowser_ScriptSessionGetError(session), f.attributes, f.texts, f.relations);
        detail[sizeof(detail) - 1] = '\0';
        progress(detail);
    }
    PBrowser_ScriptSessionDestroy(session);
    PCore_FreeDocument(f.doc);
    return ok;
}

static int batch_d_query(void *pw, const char *root, const char *selector,
        int first, char *out, int cap, int *bytes)
{
    batch_b_dom_fixture *f;

    f = (batch_b_dom_fixture *) pw;
    f->queries++;
    if (f->query_fail) { if (cap > 0) out[0] = '\0'; *bytes = 0; return f->query_fail; }
    return PCore_QuerySimpleSelector(f->doc, PCORE_SIMPLE_QUERY_VERSION,
            root, selector, first, out, cap, bytes);
}

static int batch_d_remove(void *pw, const char *parent, const char *child)
{
    return PCore_NodeRemoveChildById(((batch_b_dom_fixture *) pw)->doc,
            parent, child) == 0 ? 1 : -1;
}

/* This fixture admits only element creation and innerHTML writes. All other
 * required Ex11 slots fail closed; Browser still owns request parsing. */
static int batch_d_unused_text(void *pw, const char *id, const char *text)
{ (void) pw; (void) id; (void) text; return 0; }
static int batch_d_unused_child(void *pw, const char *id, unsigned int index,
        const char *text)
{ (void) pw; (void) id; (void) index; (void) text; return 0; }
static int batch_d_unused_data(void *pw, const char *id, unsigned int index,
        unsigned int type, const char *text)
{ (void) pw; (void) id; (void) index; (void) type; (void) text; return 0; }
static int batch_d_unused_split(void *pw, const char *id, unsigned int index,
        unsigned int offset)
{ (void) pw; (void) id; (void) index; (void) offset; return 0; }
static int batch_d_unused_normalize(void *pw, const char *id)
{ (void) pw; (void) id; return 0; }
static int batch_d_unused_list(void *pw, const char *id, unsigned int index,
        const char *const *texts, unsigned int count)
{ (void) pw; (void) id; (void) index; (void) texts; (void) count; return 0; }
static int batch_d_inner_html(void *pw, const char *id, const char *html)
{
    return PCore_NodeSetInnerHTMLById(((batch_b_dom_fixture *) pw)->doc,
            id, html) == 0 ? 1 : -1;
}
static int batch_d_create(void *pw, const char *parent, const char *tag,
        const char *id, unsigned int index)
{
    return PCore_NodeCreateElementChildAtById(((batch_b_dom_fixture *) pw)->doc,
            parent, tag, id, index) == 0 ? 1 : -1;
}

static BOOL batch_d_contract(void (*progress)(const char *))
{
    static const char html[] = "<html><head></head><body><div id='r' class='one'>"
            "<span id='dup' class='one two'></span><span id='dup' class='one'></span>"
            "<em id='leaf' class='two\tthree'></em></div><p id='outside' class='one'></p>"
            "</body></html>";
    static const char parity[] =
            "var ck=function(v){if(!v){throw Error('Batch D parity');}};"
            "var r=document.getElementById('r');var nativeQuery=__pcoreQuerySimple;"
            "function compare(owner,s){var a=owner.querySelectorAll(s),first=owner.querySelector(s);"
            "__pcoreQuerySimple=undefined;var b=owner.querySelectorAll(s),f=owner.querySelector(s);"
            "__pcoreQuerySimple=nativeQuery;if(a.length!==b.length||first!==f){throw Error('Batch D '+s+' '+a.length+'/'+b.length);}"
            "for(var i=0;i<a.length;i++){ck(a[i]===b[i]);}ck(a.item(a.length)===null);}"
            "['*','SPAN','#dup','.one','.one.two','span#dup','SPAN.one.two',"
            "'span#dup.one','#dup.two',' .two ','span > em','div span',"
            "'span,em','[id]','span:first-child',':scope','span+span'].forEach(function(s){"
            "compare(document,s);compare(r,s);});"
            "ck(document.querySelectorAll('#dup').length===2);"
            "ck(r.querySelectorAll('#r').length===0);"
            "ck(document.querySelectorAll('html').length===1);true;";
    static const char *unsupported[] = { "", "div span", "div,span", "div>span",
            "div+span", "div~span", "[id]", "div:root", "a\\b", "'a'", "\"a\"" };
    batch_b_dom_fixture f;
    PBrowserScriptDomReadCallbacks read;
    PBrowserScriptDomAttributeCallbacks attr;
    PBrowserScriptDomRelationCallbacks relation;
    PBrowserScriptDomMutationCallbacks mutation;
    PBrowserScriptDomWriteCallbacksEx11 write;
    PBrowserDomQueryCallbacks query;
    HANDLE session;
    HANDLE other;
    char out[1024];
    char long_selector[258];
    char *deep;
    char *many;
    int bytes;
    int i;
    int length;
    int stage;
    BOOL ok;

    memset(&f, 0, sizeof(f));
    f.doc = PCore_ParseHTML(html, sizeof(html) - 1);
    session = PBrowser_ScriptSessionCreate(10000);
    memset(&read, 0, sizeof(read)); read.size = sizeof(read); read.pw = &f;
    read.has_element = batch_b_has; read.get_text = batch_b_text;
    memset(&attr, 0, sizeof(attr)); attr.size = sizeof(attr); attr.pw = &f;
    attr.get_attribute = batch_b_attribute; attr.set_attribute = batch_b_set;
    attr.remove_attribute = batch_b_remove;
    memset(&relation, 0, sizeof(relation)); relation.size = sizeof(relation);
    relation.pw = &f; relation.get_relation = batch_b_relation;
    memset(&mutation, 0, sizeof(mutation)); mutation.size = sizeof(mutation);
    mutation.pw = &f; mutation.remove_child = batch_d_remove;
    memset(&write, 0, sizeof(write)); write.size = sizeof(write); write.pw = &f;
    write.set_text = batch_d_unused_text;
    write.set_child_text = batch_d_unused_child;
    write.set_character_data_child = batch_d_unused_data;
    write.split_text_child = batch_d_unused_split;
    write.replace_whole_text_child = batch_d_unused_child;
    write.normalize_child_text = batch_d_unused_normalize;
    write.insert_text_child = batch_d_unused_child;
    write.insert_text_child_list = batch_d_unused_list;
    write.set_inner_html = batch_d_inner_html;
    write.insert_adjacent_html = batch_d_unused_child;
    write.set_outer_html = batch_d_unused_text;
    write.create_element_child_at = batch_d_create;
    memset(&query, 0, sizeof(query)); query.size = sizeof(query);
    query.version = PBROWSER_DOM_QUERY_VERSION; query.pw = &f;
    query.query_simple = batch_d_query;
    stage = 1;
    ok = f.doc != NULL && session != NULL;
    if (ok) ok = PCore_QuerySimpleSelector(f.doc, 1, NULL, "#dup", 0,
            out, sizeof(out), &bytes) == 0 && strcmp(out, "dup\ndup") == 0 && bytes == 7 &&
            PCore_QuerySimpleSelector(f.doc, 1, "r", "#r", 0,
            out, sizeof(out), &bytes) == 0 && bytes == 0 &&
            PCore_QuerySimpleSelector(f.doc, 1, NULL, "html", 1,
            out, sizeof(out), &bytes) == 0 && strcmp(out, PCORE_DOCUMENT_ELEMENT_TOKEN) == 0;
    for (i = 0; ok && i < (int) (sizeof(unsupported) / sizeof(unsupported[0])); i++) {
        ok = PCore_QuerySimpleSelector(f.doc, 1, NULL, unsupported[i], 0,
                out, sizeof(out), &bytes) == 2 && bytes == 0 && out[0] == '\0';
    }
    memset(long_selector, 'a', 257); long_selector[257] = '\0';
    if (ok) ok = PCore_QuerySimpleSelector(f.doc, 1, NULL, long_selector, 0,
            out, sizeof(out), &bytes) == 2 &&
            PCore_QuerySimpleSelector(f.doc, 1, NULL, "#dup", 0, out, 4, &bytes) == 3 &&
            bytes == 0 && out[0] == '\0' &&
            PCore_QuerySimpleSelector(f.doc, 2, NULL, "*", 0, out, sizeof(out), &bytes) == 1;
    if (ok) stage = 2;
    query.version = 2;
    if (ok) ok = PBrowser_ScriptSessionRegisterDomQueryCallback(session, &query) == PSCRIPT_ERROR_ARGUMENT;
    query.version = 1; query.size--;
    if (ok) ok = PBrowser_ScriptSessionRegisterDomQueryCallback(session, &query) == PSCRIPT_ERROR_ARGUMENT;
    query.size = sizeof(query);
    if (ok) ok = PBrowser_ScriptSessionRegisterDomReadCallbacks(session, &read) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomAttributeCallbacks(session, &attr) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomRelationCallbacks(session, &relation) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomMutationCallbacks(session, &mutation) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, &write) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomQueryCallback(session, &query) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomQueryCallback(session, &query) == PSCRIPT_ERROR_GLOBAL &&
            PBrowser_ScriptSessionEvaluateBootstrap(session) == PSCRIPT_OK;
    if (ok) stage = 3;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session, parity, sizeof(parity) - 1) == PSCRIPT_OK;
    if (ok) stage = 4;
    f.attributes = 0; f.relations = 0; f.queries = 0;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "ck(r.querySelectorAll('#dup').length===2);true;", -1) == PSCRIPT_OK &&
            f.queries == 1 && f.attributes == 0 && f.relations == 0;
    /* Non-id attribute/class mutations keep native fast path live & exact;
     * complex selectors short-circuit before calling query_simple. */
    f.attributes = 0; f.relations = 0; f.queries = 0;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "var lf=document.getElementById('leaf');"
            "lf.setAttribute('class','livecls');lf.setAttribute('data-x','1');"
            "ck(r.querySelector('.livecls')===lf);"
            "ck(r.querySelectorAll('.livecls').length===1);"
            "lf.removeAttribute('class');"
            "ck(r.querySelector('.livecls')===null);"
            "ck(r.querySelector('em[data-x=\"1\"]')===lf);true;", -1) == PSCRIPT_OK &&
            f.queries == 3;
    for (i = 2; ok && i <= 3; i++) {
        f.query_fail = i;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "ck(r.querySelectorAll('span.one').length===2);true;", -1) == PSCRIPT_OK;
    }
    f.query_fail = 0;
    if (ok) stage = 5;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "var leaf=document.getElementById('leaf');r.removeChild(leaf);"
            "ck(r.querySelectorAll('em').length===0);compare(r,'*');"
            "var e=document.createElement('div');e.id='jsOnly';e.className='one';"
            "ck(e.matches('div.one'));compare(e,'*');"
            "ck(document.querySelector('#jsOnly')===null);"
            "r.appendChild(e);ck(document.querySelector('#jsOnly')===e);compare(r,'div.one');"
            "var inserted=document.createElement('span');inserted.id='inserted';"
            "r.insertBefore(inserted,e);compare(r,'span');ck(r.querySelector('#inserted')===inserted);"
            "r.removeChild(e);ck(document.querySelector('#jsOnly')===null);compare(e,'*');"
            "r.innerHTML='<b id=\"replacement\" class=\"fresh\"></b>';"
            "ck(r.querySelector('.fresh').id==='replacement');compare(r,'*');true;", -1) == PSCRIPT_OK;
    f.queries = 0;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "compare(document,'.one');compare(r,'span');true;", -1) == PSCRIPT_OK && f.queries == 0;
    if (ok) stage = 6;
    other = PCore_ParseHTML("<html><body><p id='line\nbreak'></p></body></html>", 0);
    if (ok) ok = other != NULL &&
            PCore_QuerySimpleSelector(other, 1, NULL, "p", 0, out, sizeof(out), &bytes) == 2 &&
            bytes == 0 && out[0] == '\0';
    PCore_FreeDocument(other);
    other = PCore_ParseHTML("<html id='authorRoot'><body id='authorBody'>"
            "<div id='u' class='one\ttwo'></div></body></html>", 0);
    if (ok) ok = other != NULL && PCore_QuerySimpleSelector(other, 1,
            PCORE_DOCUMENT_ELEMENT_TOKEN, "div#u.one.two", 0,
            out, sizeof(out), &bytes) == 0 && strcmp(out, "u") == 0 &&
            PCore_QuerySimpleSelector(other, 1, PCORE_DOCUMENT_BODY_TOKEN,
            ".one.two", 0, out, sizeof(out), &bytes) == 0 && strcmp(out, "u") == 0 &&
            PCore_QuerySimpleSelector(other, 1, NULL, "html", 0,
            out, sizeof(out), &bytes) == 2;
    PCore_FreeDocument(other);
    other = PCore_ParseHTML("<html><body><div></div></body></html>", 0);
    if (ok) ok = other != NULL && PCore_QuerySimpleSelector(other, 1, NULL,
            "*", 0, out, sizeof(out), &bytes) == 2 && bytes == 0;
    PCore_FreeDocument(other);
    other = PCore_ParseHTML("<html><body><i id='space' class='one\xc2\xa0two'></i></body></html>", 0);
    if (ok) ok = other != NULL && PCore_QuerySimpleSelector(other, 1, NULL,
            ".one", 0, out, sizeof(out), &bytes) == 2 && bytes == 0;
    PCore_FreeDocument(other);
    if (ok) stage = 7;
    deep = (char *) malloc(20000); many = (char *) malloc(100000);
    if (ok) ok = deep != NULL && many != NULL;
    if (ok) {
        length = 0;
        for (i = 0; i < 260; i++) { memcpy(deep + length, "<div id='d'>", 12); length += 12; }
        for (i = 0; i < 260; i++) { memcpy(deep + length, "</div>", 6); length += 6; }
        other = PCore_ParseHTML(deep, length);
        ok = other != NULL && PCore_QuerySimpleSelector(other, 1, NULL,
                "#absent", 0, out, sizeof(out), &bytes) == 3 && bytes == 0;
        PCore_FreeDocument(other);
        length = 0;
        memset(long_selector, 'x', 129); long_selector[0] = '#'; long_selector[129] = '\0';
        for (i = 0; i < 600; i++) {
            memcpy(many + length, "<i id='", 7); length += 7;
            memcpy(many + length, long_selector + 1, 128); length += 128;
            memcpy(many + length, "'></i>", 6); length += 6;
        }
        other = PCore_ParseHTML(many, length);
        ok = ok && other != NULL && PCore_QuerySimpleSelector(other, 1, NULL,
                long_selector, 0, many, 100000, &bytes) == 3 && bytes == 0 && many[0] == '\0';
        PCore_FreeDocument(other);
        length = 0;
        for (i = 0; i < 4097; i++) { memcpy(many + length, "<i id='m'></i>", 14); length += 14; }
        other = PCore_ParseHTML(many, length);
        ok = ok && other != NULL && PCore_QuerySimpleSelector(other, 1, NULL,
                "#m", 0, many, 100000, &bytes) == 3 && bytes == 0 && many[0] == '\0';
        PCore_FreeDocument(other);
    }
    free(deep); free(many);
    if (!ok && progress != NULL) {
        _snprintf(out, sizeof(out) - 1, "Batch D stage=%d: %s", stage,
                PBrowser_ScriptSessionGetError(session)); out[sizeof(out) - 1] = '\0'; progress(out);
    }
    PBrowser_ScriptSessionDestroy(session); PCore_FreeDocument(f.doc);
    return ok;
}

static int timing_native(void *pw, const char *args, int length,
        char *out, int capacity, int *out_len)
{
    PScriptPerformanceInfo rejected;
    HANDLE script;

    script = *(HANDLE *) pw;
    memset(&rejected, 0, sizeof(rejected));
    rejected.size = sizeof(rejected);
    rejected.version = PSCRIPT_PERFORMANCE_VERSION;
    if (PScript_SetPerformanceEnabled(script, 0) != PSCRIPT_ERROR_ARGUMENT ||
            PScript_GetPerformanceInfo(script, &rejected) !=
            PSCRIPT_ERROR_ARGUMENT || args == NULL || length < 0 ||
            capacity < 5 || out_len == NULL) {
        return -1;
    }
    memcpy(out, "true", 5);
    *out_len = 4;
    return 0;
}

BOOL test1336_script_performance_contract(void)
{
    PScriptPerformanceInfo info;
    PScriptPerformanceInfo guard;
    HANDLE script;
    int i;
    int result;
    BOOL ok;

    ok = TRUE;
    script = NULL;
    for (i = 0; i < 3 && ok; i++) {
        script = PScript_CreateEx(2000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        info.version = PSCRIPT_PERFORMANCE_VERSION;
        memset(&guard, 0x5a, sizeof(guard));
        guard.size = sizeof(guard);
        guard.version = PSCRIPT_PERFORMANCE_VERSION + 1;
        memcpy(&info, &guard, sizeof(info));
        if (script == NULL || PScript_SetPerformanceEnabled(script, 2) !=
                PSCRIPT_ERROR_ARGUMENT ||
                PScript_GetPerformanceInfo(script, &info) !=
                PSCRIPT_ERROR_ARGUMENT || memcmp(&info, &guard,
                sizeof(info)) != 0 ||
                PScript_RegisterGlobalJsonFunction(script, "probe", -1,
                timing_native, &script) != PSCRIPT_OK ||
                PScript_SetPerformanceEnabled(script, 1) != PSCRIPT_OK ||
                PScript_Evaluate(script, "var g=this;function f(){return 7;}"
                "probe();this===g && (function(){'use strict';return this;})()"
                "===undefined;", -1) != PSCRIPT_OK ||
                strcmp(PScript_GetResult(script), "true") != 0) {
            ok = FALSE;
        }
        info.size = sizeof(info);
        info.version = PSCRIPT_PERFORMANCE_VERSION;
        if (ok && (PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                !info.enabled || info.evaluations != 1 ||
                info.last_result != PSCRIPT_OK || info.last_native_calls != 1 ||
                info.native_calls != 1 || info.last_compile_ms >
                info.last_total_ms || info.last_execute_ms > info.last_total_ms ||
                info.last_callback_ms > info.last_native_ms ||
                strcmp(info.max_callback_name, "probe") != 0)) {
            ok = FALSE;
        }
        if (ok && (PScript_Evaluate(script, "var = ;", -1) !=
                PSCRIPT_ERROR_EVALUATION ||
                PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                info.last_result != PSCRIPT_ERROR_EVALUATION ||
                info.last_execute_ms != 0 || info.last_native_calls != 0 ||
                PScript_CallGlobalJson(script, "f", -1, "[]", -1) !=
                PSCRIPT_OK || strcmp(PScript_GetResult(script), "7") != 0 ||
                PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                info.calls != 1 || info.last_call_result != PSCRIPT_OK)) {
            ok = FALSE;
        }
        if (ok) {
            result = PScript_Evaluate(script, "while(true){}", -1);
            if (result != PSCRIPT_ERROR_TIMEOUT ||
                    PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                    info.last_result != PSCRIPT_ERROR_TIMEOUT ||
                    info.max_sync_ms < info.last_total_ms ||
                    PScript_Evaluate(script, "f();", -1) != PSCRIPT_OK ||
                    strcmp(PScript_GetResult(script), "7") != 0) {
                ok = FALSE;
            }
        }
        if (ok) {
            result = PScript_Evaluate(script,
                    "var pressure=[];for(var i=0;i<50000;i++){"
                    "pressure.push('aaaaaaaaaaaaaaaaaaaaaaaaaaaa'+i);}", -1);
            if (result != PSCRIPT_ERROR_MEMORY_LIMIT ||
                    PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                    info.last_result != result ||
                    PScript_Evaluate(script, "pressure=null;f();", -1) !=
                    PSCRIPT_OK || PScript_CollectGarbage(script) != PSCRIPT_OK ||
                    PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                    info.gc_calls != 1 || info.total_gc_ms != info.last_gc_ms ||
                    PScript_GetPeakMemoryUsed(script) >
                    PScript_GetMemoryLimit(script)) {
                ok = FALSE;
            }
        }
        if (ok && (PScript_SetPerformanceEnabled(script, 0) != PSCRIPT_OK ||
                PScript_Evaluate(script, "this===g && f()===7;", -1) !=
                PSCRIPT_OK || strcmp(PScript_GetResult(script), "true") != 0 ||
                PScript_GetPerformanceInfo(script, &info) != PSCRIPT_OK ||
                info.enabled || info.evaluations || info.native_calls ||
                info.gc_calls)) {
            ok = FALSE;
        }
        PScript_Destroy(script);
        script = NULL;
    }
    PScript_Destroy(NULL);
    return ok;
}

typedef struct bc_test_native_state {
    int delta;
    int calls;
} bc_test_native_state;

static int bc_test_native_fn(void *pw, const char *args, int length,
        char *out, int capacity, int *out_len)
{
    bc_test_native_state *state;
    int written;

    (void) args;
    (void) length;
    state = (bc_test_native_state *) pw;
    if (state == NULL || out == NULL || capacity < 16 || out_len == NULL) {
        return -1;
    }
    state->calls++;
    written = _snprintf(out, (size_t) capacity - 1, "%d", state->delta);
    if (written <= 0 || written >= capacity) {
        return -1;
    }
    out[written] = '\0';
    *out_len = written;
    return 0;
}

static int bc_build_padded_script(char *buf, int cap, const char *tag6,
        int repeat_funcs)
{
    int pos;
    int i;
    int n;

    pos = _snprintf(buf, (size_t) cap - 1,
            "/*bc-head-0123456789*/(function(){var acc=0;");
    if (pos <= 0 || pos >= cap) return -1;
    for (i = 0; i < repeat_funcs; i++) {
        n = _snprintf(buf + pos, (size_t) (cap - pos - 1),
                "function fn_%d(x){return (x+%d)*3-((x+%d)&7);}", i, i, i);
        if (n <= 0 || pos + n >= cap) return -1;
        pos += n;
    }
    n = _snprintf(buf + pos, (size_t) (cap - pos - 1),
            "acc=fn_0(5);var tag='%s';return tag+':'+acc;})();/*bc-tail-9876543210*/",
            tag6);
    if (n <= 0 || pos + n >= cap) return -1;
    pos += n;
    buf[pos] = '\0';
    return pos;
}

/* Heap-backed fixtures also exercise lazy index construction on parser trees. */
static HANDLE batch_e_document(int count)
{
    char *html;
    HANDLE doc;
    int capacity;
    int length;
    int n;
    int i;

    capacity = count * 96 + 1024;
    html = (char *) malloc((size_t) capacity);
    if (html == NULL) return NULL;
    length = _snprintf(html, capacity - 1,
            "<html><body><div id='root'><b id='dup' data-n='first'>first</b>"
            "<b id='dup' data-n='second'>second</b><i id='a'>rename</i>"
            "<div id='slot'></div><i id='\xe4\xb8\xad'>utf8</i>");
    for (i = 0; length > 0 && i < count; i++) {
        n = _snprintf(html + length, (size_t) (capacity - length - 1),
                "<span id='e%d' data-n='%d'>text%d</span>", i, i, i);
        if (n <= 0 || n >= capacity - length - 1) { length = -1; break; }
        length += n;
    }
    doc = NULL;
    if (length > 0) {
        n = _snprintf(html + length, (size_t) (capacity - length - 1),
                "</div></body></html>");
        if (n > 0 && n < capacity - length - 1)
            doc = PCore_ParseHTML(html, length + n);
    }
    free(html);
    return doc;
}

static BOOL batch_e_text(HANDLE doc, const char *id, const char *expected)
{
    char out[64];
    int bytes;

    return PCore_NodeTextContentById(doc, id, out, sizeof(out), &bytes) == 0 &&
            bytes == (int) strlen(expected) && strcmp(out, expected) == 0;
}

static BOOL batch_e_miss(HANDLE doc, const char *id)
{
    char out[64];
    int bytes;

    if (PCore_NodeExistsById(doc, id) != 0) return FALSE;
    if (PCore_NodeAttributeById(doc, id, "id", out, sizeof(out), &bytes) != 1 ||
            bytes != 0 || out[0] != '\0') return FALSE;
    if (PCore_NodeTextContentById(doc, id, out, sizeof(out), &bytes) != 1 ||
            bytes != 0 || out[0] != '\0') return FALSE;
    return PCore_NodeRelationById(doc, id, PCORE_NODE_RELATION_PARENT_ELEMENT,
            0, out, sizeof(out), &bytes, NULL) == 2 && bytes == 0 && out[0] == '\0';
}

static BOOL batch_e_contract(void (*progress)(const char *))
{
    static const char other_html[] = "<html><body><div id='root'>"
            "<b id='dup'>other</b><i id='a'>independent</i></div></body></html>";
    HANDLE doc;
    HANDLE other;
    HANDLE over;
    char id[32];
    char expected[32];
    char out[64];
    char detail[128];
    int bytes;
    int i;
    int pass;
    int stage;
    BOOL ok;

    doc = batch_e_document(420);
    other = PCore_ParseHTML(other_html, sizeof(other_html) - 1);
    over = NULL;
    stage = 1;
    ok = doc != NULL && other != NULL;
    for (pass = 0; ok && pass < 3; pass++) {
        for (i = 0; ok && i < 420; i++) {
            _snprintf(id, sizeof(id), "e%d", i);
            _snprintf(expected, sizeof(expected), "%d", i);
            ok = PCore_NodeExistsById(doc, id) == 1 &&
                    PCore_NodeAttributeById(doc, id, "data-n", out, sizeof(out),
                    &bytes) == 0 && bytes == (int) strlen(expected) &&
                    strcmp(out, expected) == 0;
            _snprintf(expected, sizeof(expected), "text%d", i);
            if (ok) ok = batch_e_text(doc, id, expected) &&
                    PCore_NodeRelationById(doc, id, PCORE_NODE_RELATION_PARENT_ELEMENT,
                    0, out, sizeof(out), &bytes, NULL) == 0 && bytes == 4 &&
                    strcmp(out, "root") == 0 && batch_e_miss(doc, "missing");
        }
        if (ok) ok = batch_e_text(doc, "dup", "first") &&
                batch_e_text(other, "dup", "other") &&
                batch_e_text(doc, "\xe4\xb8\xad", "utf8") && batch_e_miss(doc, "E419");
    }
    if (ok) {
        stage = 2;
        /* Moving the current first duplicate changes document-order priority. */
        ok = PCore_NodeInsertChildById(doc, "root", "dup", NULL) == 0 &&
                batch_e_text(doc, "dup", "second") &&
                PCore_NodeInsertChildById(doc, "root", "dup", NULL) == 0 &&
                batch_e_text(doc, "dup", "first") &&
                PCore_NodeRemoveChildById(doc, "root", "dup") == 0 &&
                batch_e_text(doc, "dup", "second") && batch_e_text(other, "dup", "other");
    }
    if (ok) {
        stage = 3;
        ok = PCore_NodeSetAttributeById(doc, "a", "id", "b") == 0 &&
                batch_e_miss(doc, "a") && batch_e_text(doc, "b", "rename") &&
                PCore_NodeRemoveAttributeById(doc, "b", "id") == 0 &&
                batch_e_miss(doc, "b") && batch_e_text(other, "a", "independent");
    }
    if (ok) {
        stage = 4;
        ok = batch_e_miss(doc, "inserted") &&
                PCore_NodeSetInnerHTMLById(doc, "slot", "<em id='inserted'>new</em>") == 0 &&
                batch_e_text(doc, "inserted", "new") && batch_e_miss(doc, "created") &&
                PCore_NodeCreateElementChildAtById(doc, "slot", "i", "created", 0) == 0 &&
                PCore_NodeExistsById(doc, "created") == 1 &&
                PCore_NodeRelationById(doc, "created", PCORE_NODE_RELATION_PARENT_ELEMENT,
                0, out, sizeof(out), &bytes, NULL) == 0 && strcmp(out, "slot") == 0;
    }
    if (ok) {
        stage = 5;
        /* Outside duplicate ID rejection occurs after fragment parsing. The
         * temporary parser mutations must not poison the retained document. */
        ok = PCore_NodeSetInnerHTMLById(doc, "slot",
                "<b id='rolled'>rollback</b><i id='e419'>conflict</i>") == 3 &&
                batch_e_miss(doc, "rolled") && batch_e_text(doc, "inserted", "new") &&
                PCore_NodeExistsById(doc, "created") == 1 &&
                batch_e_text(doc, "e419", "text419") &&
                PCore_NodeSetInnerHTMLById(doc, "slot", "\xc0\xaf") == 3 &&
                batch_e_text(doc, "inserted", "new") &&
                PCore_NodeSetInnerHTMLById(doc, "slot", "") == 0 &&
                batch_e_miss(doc, "inserted") && batch_e_miss(doc, "created");
    }
    PCore_FreeDocument(doc);
    if (ok) {
        stage = 6;
        ok = batch_e_text(other, "dup", "other") && batch_e_miss(other, "e419") &&
                PCore_NodeSetAttributeById(other, "a", "id", "b") == 0 &&
                batch_e_text(other, "b", "independent") && batch_e_miss(other, "a");
    }
    if (ok) {
        stage = 7;
        over = batch_e_document(4100);
        ok = over != NULL;
        for (i = 0; ok && i < 8; i++) {
            ok = batch_e_text(over, "e0", "text0") &&
                    batch_e_text(over, "e4099", "text4099") &&
                    batch_e_text(over, "dup", "first") && batch_e_miss(over, "e4100") &&
                    batch_e_text(other, "dup", "other");
        }
    }
    if (ok) {
        stage = 8;
        /* A mutation ends the disabled epoch and permits a small fresh index. */
        ok = PCore_NodeRemoveChildById(over, "root", "dup") == 0 &&
                batch_e_text(over, "dup", "second") &&
                PCore_NodeSetInnerHTMLById(over, "root", "<i id='recovered'>small</i>") == 0 &&
                batch_e_text(over, "recovered", "small") && batch_e_miss(over, "e4099");
    }
    PCore_FreeDocument(over);
    if (ok) ok = batch_e_text(other, "dup", "other");
    PCore_FreeDocument(other);
    if (progress != NULL) {
        _snprintf(detail, sizeof(detail) - 1, "Batch E ID index stage=%d ok=%d", stage, ok);
        detail[sizeof(detail) - 1] = '\0';
        progress(detail);
    }
    return ok;
}

static int batch_f_child_ids(void *pw, const char *parent, int max_children,
        char *out, int cap, int *bytes, int *count, int *truncated)
{
    batch_b_dom_fixture *f;

    f = (batch_b_dom_fixture *) pw;
    f->child_ids++;
    if (f->child_mode != 0) {
        *bytes = 0; *count = 0; *truncated = 0;
        if (f->child_mode == 1) return -1;
        if (cap < 7) return -1;
        memset(out, 0, 7);
        out[0] = f->child_mode == 2 ? 0 : (f->child_mode == 4 ? 127 : 3);
        out[4] = 'a'; out[6] = 'b';
        *count = f->child_mode == 5 ? 0 : 1;
        *bytes = f->child_mode == 2 ? 4 : 7;
        return 0;
    }
    return PCore_NodeChildElementIdsById(f->doc, parent, max_children,
            out, cap, bytes, count, truncated);
}

static HANDLE batch_f_session(batch_b_dom_fixture *f, int registered)
{
    HANDLE session;
    PBrowserScriptDomReadCallbacks read;
    PBrowserScriptDomAttributeCallbacks attr;
    PBrowserScriptDomRelationCallbacks relation;
    PBrowserScriptDomMutationCallbacks mutation;
    PBrowserScriptDomWriteCallbacksEx11 write;
    int rc;

    session = PBrowser_ScriptSessionCreate(10000);
    if (session == NULL) return NULL;
    memset(&read, 0, sizeof(read)); read.size = sizeof(read); read.pw = f;
    read.has_element = batch_b_has; read.get_text = batch_b_text;
    memset(&attr, 0, sizeof(attr)); attr.size = sizeof(attr); attr.pw = f;
    attr.get_attribute = batch_b_attribute; attr.set_attribute = batch_b_set;
    attr.remove_attribute = batch_b_remove;
    memset(&relation, 0, sizeof(relation)); relation.size = sizeof(relation);
    relation.pw = f; relation.get_relation = batch_b_relation;
    memset(&mutation, 0, sizeof(mutation)); mutation.size = sizeof(mutation);
    mutation.pw = f; mutation.remove_child = batch_d_remove;
    memset(&write, 0, sizeof(write)); write.size = sizeof(write); write.pw = f;
    write.set_text = batch_d_unused_text;
    write.set_child_text = batch_d_unused_child;
    write.set_character_data_child = batch_d_unused_data;
    write.split_text_child = batch_d_unused_split;
    write.replace_whole_text_child = batch_d_unused_child;
    write.normalize_child_text = batch_d_unused_normalize;
    write.insert_text_child = batch_d_unused_child;
    write.insert_text_child_list = batch_d_unused_list;
    write.set_inner_html = batch_d_inner_html;
    write.insert_adjacent_html = batch_d_unused_child;
    write.set_outer_html = batch_d_unused_text;
    write.create_element_child_at = batch_d_create;
    rc = PBrowser_ScriptSessionRegisterDomReadCallbacks(session, &read);
    if (rc == PSCRIPT_OK) rc = PBrowser_ScriptSessionRegisterDomAttributeCallbacks(session, &attr);
    if (rc == PSCRIPT_OK) rc = PBrowser_ScriptSessionRegisterDomRelationCallbacks(session, &relation);
    if (rc == PSCRIPT_OK) rc = PBrowser_ScriptSessionRegisterDomMutationCallbacks(session, &mutation);
    if (rc == PSCRIPT_OK) rc = PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, &write);
    if (rc == PSCRIPT_OK && registered)
        rc = PBrowser_ScriptSessionRegisterDomChildIdsCallback(session, batch_f_child_ids, f);
    if (rc == PSCRIPT_OK) rc = PBrowser_ScriptSessionEvaluateBootstrap(session);
    if (rc != PSCRIPT_OK) { PBrowser_ScriptSessionDestroy(session); return NULL; }
    return session;
}

static BOOL batch_f_large_contract(void (*progress)(const char *))
{
    batch_b_dom_fixture f;
    HANDLE session;
    char *html;
    char *packed;
    char detail[200];
    int bytes;
    int count;
    int truncated;
    int pass;
    BOOL ok;

    html = (char *) malloc(70000); packed = (char *) malloc(65536);
    ok = html != NULL && packed != NULL;
    for (pass = 0; ok && pass < 2; pass++) {
        const char *src = pass == 0 ?
                "<html><body><div id='large'><i id='first'></i></div></body></html>" :
                "<html><body><div id='large'><i id='first'></i><i id='second'></i></div></body></html>";
        memset(&f, 0, sizeof(f));
        bytes = 0; count = 0; truncated = 0;
        f.doc = PCore_ParseHTML(src, (int) strlen(src));
        memset(html, 'a', pass == 0 ? 65532 : 33000);
        html[pass == 0 ? 65532 : 33000] = '\0';
        ok = f.doc != NULL && PCore_NodeSetAttributeById(f.doc, "first", "id", html) == 0;
        if (ok && pass == 1) {
            memset(html, 'b', 33000); html[33000] = '\0';
            ok = PCore_NodeSetAttributeById(f.doc, "second", "id", html) == 0;
        }
        session = f.doc != NULL ? batch_f_session(&f, 1) : NULL;
        ok = ok && session != NULL;
        if (ok && pass == 0) ok =
                PCore_NodeChildElementIdsById(f.doc, "large", 256, packed, 65536,
                &bytes, &count, &truncated) == 0 && bytes == 65536 && count == 1 && truncated == 0 &&
                (unsigned char) packed[0] == 252 && (unsigned char) packed[1] == 255 &&
                PBrowser_ScriptSessionEvaluate(session,
                "var raw=__pcoreListChildIds('large');if(typeof raw!=='string'||raw.length!==65532){throw Error('Batch F 64KiB');}true;",
                -1) == PSCRIPT_OK && f.child_ids == 2 && f.child_relations == 0;
        if (ok && pass == 1) ok =
                PCore_NodeChildElementIdsById(f.doc, "large", 256, packed, 65536,
                &bytes, &count, &truncated) == 1 && truncated == 1 && count == 2 &&
                PBrowser_ScriptSessionEvaluate(session,
                "if(__pcoreListChildIds('large')!==undefined){throw Error('Batch F over64KiB');}"
                "var p=document.getElementById('large'),a=p.children;"
                "if(a.length!==2||a[0].id.length!==33000||a[1].id.length!==33000){throw Error('Batch F long fallback');}"
                "__pcoreListChildIds=undefined;p.__children9=null;var b=p.children;"
                "if(a[0]!==b[0]||a[1]!==b[1]){throw Error('Batch F long parity');}true;", -1) == PSCRIPT_OK &&
                f.child_ids == 4 && f.child_relations == 10;
        if (!ok && progress != NULL) {
            _snprintf(detail, sizeof(detail) - 1,
                    "Batch F large pass=%d doc=%d session=%d bytes=%d count=%d truncated=%d calls=%d legacy=%d: %.70s",
                    pass, f.doc != NULL, session != NULL, bytes, count, truncated,
                    f.child_ids, f.child_relations,
                    session != NULL ? PBrowser_ScriptSessionGetError(session) : "no session");
            detail[sizeof(detail) - 1] = '\0'; progress(detail);
        }
        PBrowser_ScriptSessionDestroy(session); PCore_FreeDocument(f.doc);
    }
    free(html); free(packed);
    return ok;
}

static BOOL batch_f_contract(void (*progress)(const char *))
{
    static const char special[] = "</div><div id='special'>"
            "<span id='\xe4\xb8\xad'></span><i id='a|b'></i><i id='c,d'></i>"
            "<i id='e:f'></i><i id='g h'></i><i id='line&#10;break'></i>"
            "<i id='quote&quot;&apos;'></i><i id='dup'></i><b id='dup'></b>"
            "</div><div id='empty'></div><div id='mut'><i id='m0' class='cls'></i>"
            "<i id='m1' class='cls'></i></div><div id='over'>";
    static const char setup[] =
            "var assertion=0;function ck(v){if(!v){throw Error('Batch F '+(++assertion));}assertion++;}"
            "var nativeIds=typeof __pcoreListChildIds==='function'?__pcoreListChildIds:undefined;"
            "var wide=document.getElementById('wide');var sp=document.getElementById('special');"
            "function parity(p){p.__children9=null;var a=p.children;"
            "__pcoreListChildIds=undefined;p.__children9=null;var b=p.children;"
            "__pcoreListChildIds=nativeIds;ck(a.length===b.length);"
            "for(var i=0;i<a.length;i++){ck(a[i]===b[i]);}"
            "p.__children9=null;return a;}true;";
    batch_b_dom_fixture f;
    HANDLE session;
    HANDLE legacy;
    char *html;
    char *packed;
    char detail[200];
    char id[32];
    char value[64];
    int length;
    int i;
    int bytes;
    int count;
    int truncated;
    int pos;
    int n;
    int stage;
    BOOL ok;

    memset(&f, 0, sizeof(f));
    session = NULL; legacy = NULL;
    html = (char *) malloc(32768); packed = (char *) malloc(65536);
    stage = 1;
    ok = html != NULL && packed != NULL;
    if (ok) {
        length = sprintf(html, "<html><body><div id='wide'>");
        for (i = 0; i < 180; i++) {
            length += sprintf(html + length, "text<!--comment--><em></em><span id='w%d' class='cls'></span>", i);
        }
        memcpy(html + length, special, sizeof(special) - 1); length += sizeof(special) - 1;
        for (i = 0; i < 270; i++) length += sprintf(html + length, "<i id='o%d'></i>", i);
        length += sprintf(html + length, "</div></body></html>");
        f.doc = PCore_ParseHTML(html, length);
        ok = f.doc != NULL;
    }
    free(html);
    if (ok) {
        stage = 2;
        ok = PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, 65536,
                &bytes, &count, &truncated) == 0 && count == 180 && truncated == 0;
        pos = 0;
        for (i = 0; ok && i < count; i++) {
            n = sprintf(id, "w%d", i);
            ok = bytes - pos >= n + 4 && (unsigned char) packed[pos] == n &&
                    packed[pos + 1] == 0 && packed[pos + 2] == 0 && packed[pos + 3] == 0 &&
                    memcmp(packed + pos + 4, id, n) == 0 &&
                    PCore_NodeRelationById(f.doc, "wide", PCORE_NODE_RELATION_FIRST_CHILD,
                    i, value, sizeof(value), NULL, NULL) == 0 && strcmp(value, id) == 0;
            pos += n + 4;
        }
        if (ok) ok = pos == bytes &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, 6,
                &bytes, &count, &truncated) == 1 && truncated == 1 && count == 180 && bytes == 6 &&
                PCore_NodeChildElementIdsById(f.doc, "over", 256, packed, 65536,
                &bytes, &count, &truncated) == 1 && truncated == 1 && count == 257 &&
                PCore_NodeChildElementIdsById(f.doc, "missing", 256, packed, 512,
                &bytes, &count, &truncated) == 2 && bytes == 0 && count == 0 && truncated == 0 &&
                PCore_NodeChildElementIdsById(f.doc, "empty", 0, NULL, 0,
                &bytes, &count, &truncated) == 0 && bytes == 0 && count == 0;
        if (ok) ok = PCore_NodeChildElementIdsById(NULL, "wide", 256, packed, 512,
                &bytes, &count, &truncated) < 0 && bytes == 0 && count == 0 && truncated == 0 &&
                PCore_NodeChildElementIdsById(f.doc, NULL, 256, packed, 512,
                &bytes, &count, &truncated) == 2 &&
                PCore_NodeChildElementIdsById(f.doc, "", 256, packed, 512,
                &bytes, &count, &truncated) == 2 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, NULL, 512,
                &bytes, &count, &truncated) < 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, -1,
                &bytes, &count, &truncated) < 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, 65537,
                &bytes, &count, &truncated) < 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, 512,
                NULL, &count, &truncated) < 0 && count == 0 && truncated == 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, 512,
                &bytes, NULL, &truncated) < 0 && bytes == 0 && truncated == 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 256, packed, 512,
                &bytes, &count, NULL) < 0 && bytes == 0 && count == 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 1, packed, 65536,
                &bytes, &count, &truncated) == 1 && count == 2 && truncated == 1 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", 999, packed, 65536,
                &bytes, &count, &truncated) == 0 && count == 180 && truncated == 0 &&
                PCore_NodeChildElementIdsById(f.doc, "wide", -1, packed, 65536,
                &bytes, &count, &truncated) == 0 && count == 180;
    }
    if (ok) {
        stage = 3;
        session = batch_f_session(&f, 1); legacy = batch_f_session(&f, 0);
        ok = session != NULL && legacy != NULL &&
                PBrowser_ScriptSessionRegisterDomChildIdsCallback(NULL, batch_f_child_ids, &f) == PSCRIPT_ERROR_ARGUMENT &&
                PBrowser_ScriptSessionRegisterDomChildIdsCallback(legacy, NULL, &f) == PSCRIPT_ERROR_ARGUMENT &&
                PBrowser_ScriptSessionRegisterDomChildIdsCallback(session, batch_f_child_ids, &f) == PSCRIPT_ERROR_GLOBAL &&
                PBrowser_ScriptSessionEvaluate(session, setup, -1) == PSCRIPT_OK &&
                PBrowser_ScriptSessionEvaluate(legacy, setup, -1) == PSCRIPT_OK;
    }
    f.child_ids = 0; f.child_relations = 0;
    if (ok) {
        stage = 4;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "var a=wide.children;ck(a.length===180);for(var i=0;i<180;i++){ck(a[i].id==='w'+i);}"
                "ck(wide.children===a);true;", -1) == PSCRIPT_OK &&
                f.child_ids == 2 && f.child_relations == 0;
    }
    f.child_ids = 0; f.child_relations = 0;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
            "var a=sp.children;var ids=['\\u4e2d','a|b','c,d','e:f','g h','line\\nbreak','quote\"\\\'','dup','dup'];"
            "ck(a.length===ids.length);for(var i=0;i<a.length;i++){ck(a[i].id===ids[i]);}"
            "ck(a[7]===a[8]);true;", -1) == PSCRIPT_OK && f.child_ids == 1 && f.child_relations == 0;
    if (ok) {
        stage = 5;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "parity(wide);parity(sp);ck(__pcoreListChildIds('empty')==='');"
                "ck(__pcoreListChildIds('missing')===undefined);"
                "ck(__pcoreListChildIds(1)===undefined&&__pcoreListChildIds()===undefined);"
                "ck(__pcoreListChildIds('wide','extra')===undefined);"
                "ck(__pcoreListChildIds('wide\\x00bad')===undefined);"
                "var p=document.getElementById('mut');"
                "var a=p.querySelectorAll('#mut > .cls'),b=p.querySelectorAll('#mut i');"
                "ck(a.length===2&&b.length===2&&a[0]===b[0]&&a[1]===b[1]);"
                "__pcoreListChildIds=undefined;p.__children9=null;"
                "var c=p.querySelectorAll('#mut > .cls'),d=p.querySelectorAll('#mut i');"
                "__pcoreListChildIds=nativeIds;ck(c.length===2&&d.length===2&&a[0]===c[0]&&a[1]===d[1]);true;", -1) == PSCRIPT_OK;
    }
    if (ok) {
        PBrowser_ScriptSessionDestroy(session); session = batch_f_session(&f, 1);
        ok = session != NULL && PBrowser_ScriptSessionEvaluate(session, setup, -1) == PSCRIPT_OK;
    }
    f.child_ids = 0; f.child_relations = 0;
    if (ok) {
        stage = 6;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "var over=document.getElementById('over');var a=over.children;ck(a.length===270);"
                "for(var i=0;i<a.length;i++){ck(a[i].id==='o'+i);}ck(over.children===a);true;", -1) == PSCRIPT_OK &&
                f.child_ids == 1 && f.child_relations == 271;
    }
    f.child_ids = 0; f.child_relations = 0;
    if (ok) ok = PBrowser_ScriptSessionEvaluate(legacy,
            "ck(typeof __pcoreListChildIds==='undefined');ck(wide.children.length===180);parity(sp);true;", -1) == PSCRIPT_OK &&
            f.child_ids == 0 && f.child_relations == 201;
    if (ok) {
        PBrowser_ScriptSessionDestroy(legacy); legacy = batch_f_session(&f, 0);
        f.child_ids = 0; f.child_relations = 0;
        ok = legacy != NULL && PBrowser_ScriptSessionEvaluate(legacy,
                "var p=document.getElementById('over'),a=p.children;"
                "if(a.length!==270){throw Error('Batch F unregistered');}"
                "for(var i=0;i<270;i++){if(a[i].id!=='o'+i){throw Error('Batch F unregistered order');}}true;",
                -1) == PSCRIPT_OK && f.child_ids == 0 && f.child_relations == 271;
    }
    if (ok) {
        PBrowser_ScriptSessionDestroy(session); session = batch_f_session(&f, 1);
        ok = session != NULL && PBrowser_ScriptSessionEvaluate(session, setup, -1) == PSCRIPT_OK;
    }
    for (i = 1; ok && i <= 5; i++) {
        f.child_mode = i; f.child_relations = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "sp.__children9=null;ck(sp.children.length===9);true;", -1) == PSCRIPT_OK && f.child_relations == 10;
    }
    f.child_mode = 0;
    if (ok) {
        stage = 7;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "var m=document.getElementById('mut');ck(m.children.length===2);"
                "m.innerHTML='<i id=\"m2\"></i><i id=\"m3\"></i>';"
                "ck(m.children.length===2&&m.children[0].id==='m2');"
                "m.removeChild(document.getElementById('m2'));ck(m.children.length===1);"
                "document.getElementById('m3').id='renamed';ck(m.children[0].id==='renamed');true;", -1) == PSCRIPT_OK;
        if (ok) ok = PCore_NodeCreateElementChildAtById(f.doc, "mut", "span", "inserted", 0) == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(__pcoreInvalidateDomCaches('mut'));ck(m.children.length===2&&m.children[0].id==='inserted');true;", -1) == PSCRIPT_OK &&
                PCore_NodeInsertChildById(f.doc, "mut", "inserted", NULL) == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(__pcoreInvalidateDomCaches('mut'));ck(m.children[0].id==='renamed'&&m.children[1].id==='inserted');parity(m);true;", -1) == PSCRIPT_OK;
    }
    if (progress != NULL) {
        _snprintf(detail, sizeof(detail) - 1, "Batch F child IDs stage=%d ok=%d calls=%d legacy=%d: %.100s",
                stage, ok, f.child_ids, f.child_relations,
                session != NULL ? PBrowser_ScriptSessionGetError(session) : "no session");
        detail[sizeof(detail) - 1] = '\0'; progress(detail);
    }
    PBrowser_ScriptSessionDestroy(session); PBrowser_ScriptSessionDestroy(legacy);
    PCore_FreeDocument(f.doc); free(packed);
    if (ok) {
        ok = batch_f_large_contract(progress);
        if (!ok && progress != NULL) progress("Batch F large-buffer contract failed");
    }
    return ok;
}

typedef struct batch_g_fixture {
    batch_b_dom_fixture dom;
    int values;
    int first_capacity;
    int value_mode;
    int setter_mode;
    int text_sets;
} batch_g_fixture;

static int batch_g_has(void *pw, const char *id)
{
    if (strcmp(id, "callback-error") == 0) return -1;
    return batch_b_has(pw, id);
}

static int batch_g_value(void *pw, const char *id, char *out, int cap, int *len)
{
    batch_g_fixture *f;

    f = (batch_g_fixture *) pw;
    if (f->values++ == 0) f->first_capacity = cap;
    if (f->value_mode == 1) return -1;
    if (f->value_mode == 2) { *len = -1; return 0; }
    if (f->value_mode == 3) { *len = 65536; return 0; }
    if (f->value_mode == 4) { *len = cap == 256 ? 300 : 302; return 0; }
    if (f->value_mode == 5) { *len = 300; return cap == 256 ? 0 : -1; }
    return PCore_NodeValueById(f->dom.doc, id, out, cap, len);
}

static int batch_g_set_value(void *pw, const char *id, const char *value)
{
    batch_g_fixture *f;

    f = (batch_g_fixture *) pw;
    if (f->setter_mode) return f->setter_mode == 1 ? 0 : -1;
    return PCore_NodeSetValueById(f->dom.doc, id, value) == 0 ? 1 : -1;
}

static int batch_g_checked(void *pw, const char *id, int *checked)
{
    batch_g_fixture *f;

    f = (batch_g_fixture *) pw;
    if (f->setter_mode == 2) return -1;
    return PCore_NodeCheckedById(f->dom.doc, id, checked);
}

static int batch_g_set_checked(void *pw, const char *id, int checked)
{
    batch_g_fixture *f;

    f = (batch_g_fixture *) pw;
    if (f->setter_mode) return f->setter_mode == 1 ? 0 : -1;
    return PCore_NodeSetCheckedById(f->dom.doc, id, checked) == 0 ? 1 : -1;
}

static int batch_g_set_text(void *pw, const char *id, const char *text)
{
    batch_g_fixture *f;

    f = (batch_g_fixture *) pw;
    f->text_sets++;
    if (f->setter_mode) return f->setter_mode == 1 ? 0 : -1;
    return PCore_NodeSetTextContentById(f->dom.doc, id, text) == 0 ? 1 : -1;
}

static void batch_g_write_callbacks(PBrowserScriptDomWriteCallbacksEx11 *write,
        batch_g_fixture *f)
{
    memset(write, 0, sizeof(*write)); write->size = sizeof(*write); write->pw = f;
    write->set_text = batch_g_set_text;
    write->set_child_text = batch_d_unused_child;
    write->set_character_data_child = batch_d_unused_data;
    write->split_text_child = batch_d_unused_split;
    write->replace_whole_text_child = batch_d_unused_child;
    write->normalize_child_text = batch_d_unused_normalize;
    write->insert_text_child = batch_d_unused_child;
    write->insert_text_child_list = batch_d_unused_list;
    write->set_inner_html = batch_d_inner_html;
    write->insert_adjacent_html = batch_d_unused_child;
    write->set_outer_html = batch_d_unused_text;
    write->create_element_child_at = batch_d_create;
}

static BOOL batch_g_registration_contract(PBrowserScriptDomReadCallbacks *read,
        PBrowserScriptDomWriteCallbacksEx11 *write,
        PBrowserScriptDomValueCallbacks *value,
        PBrowserScriptDomCheckedCallbacks *checked)
{
    HANDLE session;
    char name[32];
    int i;
    int rc;
    BOOL ok;

    session = PBrowser_ScriptSessionCreate(10000);
    ok = session != NULL;
    rc = PSCRIPT_OK;
    for (i = 0; ok && i <= (int) PSCRIPT_MAX_NATIVE_FUNCTIONS; i++) {
        sprintf(name, "batchGSlot%d", i);
        rc = PBrowser_ScriptSessionRegisterJsonFunction(session, name, batch_b_json, NULL);
        if (rc != PSCRIPT_OK) break;
    }
    ok = ok && rc == PSCRIPT_ERROR_NATIVE_LIMIT && i >= 2;
    if (ok) {
        sprintf(name, "batchGSlot%d", i - 1);
        ok = PBrowser_ScriptSessionUnregisterJsonFunction(session, name) == PSCRIPT_OK;
    }
    /* One free slot forces the second binding to fail. Each registration must
     * roll back its first binding and free its candidate callback table. */
    if (ok) ok =
            PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, write) == PSCRIPT_ERROR_NATIVE_LIMIT &&
            PBrowser_ScriptSessionRegisterDomReadCallbacks(session, read) == PSCRIPT_ERROR_NATIVE_LIMIT &&
            PBrowser_ScriptSessionRegisterDomValueCallbacks(session, value) == PSCRIPT_ERROR_NATIVE_LIMIT &&
            PBrowser_ScriptSessionRegisterDomCheckedCallbacks(session, checked) == PSCRIPT_ERROR_NATIVE_LIMIT &&
            PBrowser_ScriptSessionEvaluate(session,
            "if(typeof __pcoreSetText!=='undefined'||typeof __pcoreSetTextPlain!=='undefined'||"
            "typeof __pcoreHasElement!=='undefined'||typeof __pcoreGetText!=='undefined'||"
            "typeof __pcoreGetValue!=='undefined'||typeof __pcoreSetValue!=='undefined'||"
            "typeof __pcoreGetChecked!=='undefined'||typeof __pcoreSetChecked!=='undefined')"
            "{throw Error('Batch G registration rollback');}true;", -1) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterJsonFunction(session, "recoveredSlot", batch_b_json, NULL) == PSCRIPT_OK &&
            PBrowser_ScriptSessionUnregisterJsonFunction(session, "recoveredSlot") == PSCRIPT_OK;
    if (ok) {
        sprintf(name, "batchGSlot%d", i - 2);
        ok = PBrowser_ScriptSessionUnregisterJsonFunction(session, name) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, write) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomWriteCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomReadCallbacks(session, read) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomReadCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomValueCallbacks(session, value) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomValueCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomCheckedCallbacks(session, checked) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomCheckedCallbacks(session) == PSCRIPT_OK;
    }
    PBrowser_ScriptSessionDestroy(session);
    return ok;
}

static BOOL batch_g_contract(void (*progress)(const char *))
{
    static const char html[] = "<html><head></head><body><input id='v' value='short'>"
            "<input id='check' type='checkbox' checked><textarea id='empty'></textarea>"
            "<div id='text'><span id='old'>old</span></div><div id='structure'></div>"
            "</body></html>";
    static const char setup[] =
            "var assertion=0;function ck(v,why){assertion++;if(!v){throw Error('Batch G '+assertion+' '+(why||''));}}"
            "function bad(fn){var caught=false;try{fn();}catch(e){caught=true;}ck(caught);}"
            "var v=document.getElementById('v'),c=document.getElementById('check');"
            "ck(__pcoreHasElement('v')===true&&__pcoreHasElement('absent')===false);"
            "ck(__pcoreHasElement('')===false);ck(document.getElementById('absent')===null);"
            "ck(v.isConnected);bad(function(){__pcoreHasElement();});"
            "bad(function(){__pcoreHasElement(null);});bad(function(){__pcoreHasElement(1);});"
            "bad(function(){__pcoreHasElement('callback-error');});"
            "bad(function(){__pcoreHasElement('v\\x00other');});true;";
    batch_g_fixture f;
    PBrowserScriptDomReadCallbacks read;
    PBrowserScriptDomWriteCallbacksEx11 write;
    PBrowserScriptDomValueCallbacks value;
    PBrowserScriptDomCheckedCallbacks checked;
    HANDLE session;
    char text[900];
    char detail[256];
    int stage;
    int i;
    BOOL ok;

    memset(&f, 0, sizeof(f));
    f.dom.doc = PCore_ParseHTML(html, sizeof(html) - 1);
    session = f.dom.doc != NULL ? batch_f_session(&f.dom, 1) : NULL;
    memset(&read, 0, sizeof(read)); read.size = sizeof(read); read.pw = &f.dom;
    read.has_element = batch_g_has; read.get_text = batch_b_text;
    batch_g_write_callbacks(&write, &f);
    memset(&value, 0, sizeof(value)); value.size = sizeof(value); value.pw = &f;
    value.get_value = batch_g_value; value.set_value = batch_g_set_value;
    memset(&checked, 0, sizeof(checked)); checked.size = sizeof(checked); checked.pw = &f;
    checked.get_checked = batch_g_checked; checked.set_checked = batch_g_set_checked;
    stage = 1;
    ok = session != NULL &&
            PBrowser_ScriptSessionUnregisterDomReadCallbacks(session) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomReadCallbacks(session, &read) == PSCRIPT_OK &&
            PBrowser_ScriptSessionUnregisterDomWriteCallbacks(session) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, &write) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomValueCallbacks(session, &value) == PSCRIPT_OK &&
            PBrowser_ScriptSessionRegisterDomCheckedCallbacks(session, &checked) == PSCRIPT_OK &&
            PBrowser_ScriptSessionEvaluate(session, setup, -1) == PSCRIPT_OK;
    if (ok) {
        stage = 2; f.values = 0;
        ok = PBrowser_ScriptSessionEvaluate(session, "ck(v.value==='short');true;", -1) == PSCRIPT_OK &&
                f.values == 1 && f.first_capacity == 256;
    }
    for (i = 0; i < 897; i += 3) memcpy(text + i, "\xe4\xb8\xad", 3);
    text[897] = '\0';
    if (ok) {
        stage = 3; f.values = 0;
        ok = PCore_NodeSetValueById(f.dom.doc, "v", text) == 0 &&
                PBrowser_ScriptSessionEvaluate(session,
                "var longValue=new Array(300).join('\\u4e2d');ck(v.value===longValue);true;", -1) == PSCRIPT_OK &&
                f.values == 2 && f.first_capacity == 256;
    }
    if (ok) {
        stage = 4; f.values = 0;
        ok = PCore_NodeSetValueById(f.dom.doc, "v", "live") == 0 &&
                PBrowser_ScriptSessionEvaluate(session, "ck(v.value==='live');true;", -1) == PSCRIPT_OK &&
                f.values == 1;
        f.values = 0;
        if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
                "ck(document.getElementById('empty').value==='');true;", -1) == PSCRIPT_OK && f.values == 1;
    }
    if (ok) {
        stage = 5;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "ck(__pcoreSetValue('v','round')===true&&v.value==='round');"
                "v.value=longValue;ck(v.value===longValue);v.value='';ck(v.value==='');"
                "[255,256,257].forEach(function(n){var s=new Array(n+1).join('x');v.value=s;ck(v.value===s);});"
                "ck(c.checked===true);ck(__pcoreSetChecked('check',false)===true&&c.checked===false);"
                "c.checked=1;ck(c.checked===true);c.checked=0;ck(c.checked===false);"
                "ck(__pcoreSetChecked('check',-2)===true&&__pcoreGetChecked('check')===true);"
                "ck(__pcoreSetChecked('check')===true&&c.checked===false);true;", -1) == PSCRIPT_OK;
    }
    if (ok) {
        stage = 6;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "['absent',''].forEach(function(id){bad(function(){__pcoreGetValue(id);});"
                "bad(function(){__pcoreSetValue(id,'x');});bad(function(){__pcoreGetChecked(id);});"
                "bad(function(){__pcoreSetChecked(id,true);});bad(function(){__pcoreSetTextPlain(id,'x');});});"
                "bad(function(){__pcoreGetValue();});bad(function(){__pcoreGetValue(null);});"
                "bad(function(){__pcoreSetValue('v');});bad(function(){__pcoreSetValue('v',null);});"
                "bad(function(){__pcoreGetChecked();});bad(function(){__pcoreSetChecked(null,true);});"
                "bad(function(){__pcoreSetTextPlain('text');});bad(function(){__pcoreSetTextPlain(1,'x');});"
                "bad(function(){__pcoreGetValue('v\\x00bad');});"
                "bad(function(){__pcoreSetValue('v','x\\x00bad');});"
                "bad(function(){__pcoreSetTextPlain('text','x\\x00bad');});true;", -1) == PSCRIPT_OK;
    }
    for (i = 1; ok && i <= 5; i++) {
        stage = 7; f.value_mode = i; f.values = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "bad(function(){__pcoreGetValue('v');});true;", -1) == PSCRIPT_OK &&
                f.values == (i >= 4 ? 2 : 1);
    }
    f.value_mode = 0;
    if (ok) {
        stage = 8; f.setter_mode = 1;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "ck(__pcoreSetValue('v','ignored')===false);"
                "ck(__pcoreSetChecked('check',true)===false);"
                "ck(__pcoreSetTextPlain('text','ignored')===false);"
                "bad(function(){v.value='ignored';});bad(function(){c.checked=true;});"
                "bad(function(){document.getElementById('text').textContent='ignored';});true;", -1) == PSCRIPT_OK;
        f.setter_mode = 2;
        if (ok) ok = PBrowser_ScriptSessionEvaluate(session,
                "bad(function(){__pcoreSetValue('v','x');});bad(function(){__pcoreGetChecked('check');});"
                "bad(function(){__pcoreSetChecked('check',true);});"
                "bad(function(){__pcoreSetTextPlain('text','x');});true;", -1) == PSCRIPT_OK;
    }
    f.setter_mode = 0;
    if (ok) {
        stage = 9; f.text_sets = 0;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "var t=document.getElementById('text'),old=t.children,nodes=t.childNodes;"
                "ck(t.textContent==='old'&&old.length===1&&nodes.length===1);"
                "var jsonText=__pcoreSetText;__pcoreSetText=function(){throw Error('JSON plain path');};"
                "t.textContent='plain';__pcoreSetText=jsonText;"
                "ck(t.textContent==='plain'&&t.children.length===0&&t.childNodes.length===1);"
                "ck(t.children!==old&&t.childNodes!==nodes&&t.childNodes[0].textContent==='plain');"
                "ck(document.getElementById('old')===null);"
                "var typedText=__pcoreSetTextPlain;__pcoreSetTextPlain=undefined;t.textContent='fallback';"
                "__pcoreSetTextPlain=typedText;ck(t.textContent==='fallback');"
                "t.innerText='inner';ck(t.textContent==='inner');t.textContent='';ck(t.textContent==='');true;",
                -1) == PSCRIPT_OK && f.text_sets == 4;
    }
    if (ok) {
        stage = 10;
        /* The original plain branch has only an ID bound; text is bounded by
         * Script's aggregate transport budget, not the structural text limits. */
        ok = PBrowser_ScriptSessionEvaluate(session,
                "var maxText=new Array(65536).join('x');t.textContent=maxText;ck(t.textContent===maxText);"
                "bad(function(){__pcoreSetTextPlain(new Array(1025).join('i'),'x');});"
                "bad(function(){__pcoreSetTextPlain('text',new Array(393217).join('x'));});"
                "ck(t.textContent===maxText);t.textContent='after-limit';true;", -1) == PSCRIPT_OK;
    }
    if (ok) {
        stage = 11;
        ok = PBrowser_ScriptSessionEvaluate(session,
                "var p=document.getElementById('structure');p.innerHTML='<i id=\"struct-old\"></i>';"
                "ck(p.children.length===1&&p.children[0].id==='struct-old','innerHTML');"
                "var made=document.createElement('b');made.id='made';ck(p.appendChild(made)===made,'append identity');"
                "ck(p.children.length===2&&document.getElementById('made')===made,'append children');"
                "var removable=p.children[0];ck(p.removeChild(removable)===removable&&p.children.length===1,"
                "'remove existing child identity');"
                "ck(__pcoreSetText({op:'createElement',parentId:'structure',tagName:'em',elementId:'json-made',index:1})===true,'JSON create');"
                "ck(__pcoreInvalidateDomCaches('structure'),'invalidate');ck(p.children.length===2,'JSON children');"
                "ck(__pcoreSetText({id:'text',text:'json-plain'})===true&&t.textContent==='json-plain','JSON plain');"
                "p.innerHTML='';ck(p.children.length===0,'clear innerHTML');true;", -1) == PSCRIPT_OK;
    }
    if (ok) {
        stage = 12;
        ok = PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, &write) == PSCRIPT_ERROR_GLOBAL &&
                PBrowser_ScriptSessionUnregisterDomWriteCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomValueCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomCheckedCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionUnregisterDomReadCallbacks(session) == PSCRIPT_OK &&
                PBrowser_ScriptSessionEvaluate(session,
                "ck(typeof __pcoreSetText==='undefined'&&typeof __pcoreSetTextPlain==='undefined');"
                "ck(typeof __pcoreHasElement==='undefined'&&typeof __pcoreGetText==='undefined');"
                "ck(typeof __pcoreGetValue==='undefined'&&typeof __pcoreSetValue==='undefined');"
                "ck(typeof __pcoreGetChecked==='undefined'&&typeof __pcoreSetChecked==='undefined');true;", -1) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomWriteCallbacksEx11(session, &write) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomValueCallbacks(session, &value) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomCheckedCallbacks(session, &checked) == PSCRIPT_OK &&
                PBrowser_ScriptSessionRegisterDomReadCallbacks(session, &read) == PSCRIPT_OK &&
                PBrowser_ScriptSessionEvaluate(session,
                "v.value='registered';ck(v.value==='registered');c.checked=true;ck(c.checked);"
                "t.textContent='registered';ck(t.textContent==='registered');true;", -1) == PSCRIPT_OK;
    }
    if (ok) {
        stage = 13;
        ok = batch_g_registration_contract(&read, &write, &value, &checked);
    }
    if (progress != NULL) {
        _snprintf(detail, sizeof(detail) - 1, "Batch G scalar stage=%d ok=%d values=%d first-cap=%d: %.120s",
                stage, ok, f.values, f.first_capacity,
                session != NULL ? PBrowser_ScriptSessionGetError(session) : "no session");
        detail[sizeof(detail) - 1] = '\0'; progress(detail);
    }
    PBrowser_ScriptSessionDestroy(session); PCore_FreeDocument(f.dom.doc);
    return ok;
}

BOOL test1388_script_bytecode_cache_contract(void (*progress)(const char *),
        char *error, int error_capacity)
{
    char *src_a;
    char *src_b;
    char *big_src;
    HANDLE ctx_a;
    HANDLE ctx_b;
    HANDLE ctx_tight;
    HANDLE sess1;
    HANDLE sess2;
    bc_test_native_state cb_a;
    bc_test_native_state cb_b;
    PScriptPerformanceInfo perf_cold;
    PScriptPerformanceInfo perf_warm;
    PBrowserScriptBootstrapOptions bopt;
    PBrowserScriptBootstrapInfo binfo1;
    PBrowserScriptBootstrapInfo binfo2;
    int len_a;
    int len_b;
    int big_len;
    int i;
    int steps;
    int rc;
    char tag[16];
    char expected[32];
    char msg[256];
    const char *phase;
    BOOL ok;

    src_a = (char *) malloc(32768);
    src_b = (char *) malloc(32768);
    big_src = (char *) malloc(32768);
    ctx_a = NULL;
    ctx_b = NULL;
    ctx_tight = NULL;
    sess1 = NULL;
    sess2 = NULL;
    phase = "alloc";
    ok = (src_a != NULL && src_b != NULL && big_src != NULL) ? TRUE : FALSE;
    if (ok) {
        phase = "batch-b-typed-transport";
        ok = batch_b_transport_contract();
    }
    if (ok) {
        phase = "batch-b-dom-bridge";
        ok = batch_b_dom_contract(progress);
    }
    if (ok) {
        phase = "batch-d-simple-query";
        ok = batch_d_contract(progress);
    }
    if (ok) {
        phase = "batch-e-id-index";
        ok = batch_e_contract(progress);
    }
    if (ok) {
        phase = "batch-f-child-ids";
        ok = batch_f_contract(progress);
    }
    if (ok) {
        phase = "batch-g-scalar-transport";
        ok = batch_g_contract(progress);
    }

    /* 1. Exact source match: identical length, identical 16-byte head and tail,
     * single-token difference in the middle must never reuse cached bytecode. */
    if (ok) {
        phase = "exact-source-match";
        len_a = bc_build_padded_script(src_a, 32768, "ALPHA1", 28);
        len_b = bc_build_padded_script(src_b, 32768, "ALPHA2", 28);
        ctx_a = PScript_CreateEx(4000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ctx_b = PScript_CreateEx(4000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ok = (len_a >= 1024 && len_a == len_b &&
                memcmp(src_a, src_b, 16) == 0 &&
                memcmp(src_a + len_a - 16, src_b + len_b - 16, 16) == 0 &&
                ctx_a != NULL && ctx_b != NULL &&
                PScript_Evaluate(ctx_a, src_a, len_a) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_a), "ALPHA1:10") == 0 &&
                PScript_Evaluate(ctx_a, src_b, len_b) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_a), "ALPHA2:10") == 0 &&
                PScript_Evaluate(ctx_b, src_b, len_b) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_b), "ALPHA2:10") == 0 &&
                PScript_Evaluate(ctx_b, src_a, len_a) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_b), "ALPHA1:10") == 0);
        PScript_Destroy(ctx_a);
        PScript_Destroy(ctx_b);
        ctx_a = NULL;
        ctx_b = NULL;
    }

    /* 2. Independent session globals, closures and native callbacks on cache hit. */
    if (ok) {
        int pos;
        int n;

        phase = "isolated-globals-closures-callbacks";
        pos = _snprintf(src_a, 32767,
                "var state=(typeof state==='number'?state:seed);"
                "function bump(k){state+=k+hostFn();return state;}");
        for (i = 0; pos > 0 && i < 32; i++) {
            n = _snprintf(src_a + pos, (size_t) (32767 - pos),
                    "function pad_%d(v){return (v+%d)^(%d);}", i, i, i + 1);
            if (n <= 0 || pos + n >= 32000) { pos = -1; break; }
            pos += n;
        }
        if (pos > 0) {
            n = _snprintf(src_a + pos, (size_t) (32767 - pos),
                    "bump(5);");
            pos = (n > 0 && pos + n < 32767) ? (pos + n) : -1;
        }
        cb_a.delta = 100;
        cb_a.calls = 0;
        cb_b.delta = 200;
        cb_b.calls = 0;
        ctx_a = PScript_CreateEx(4000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ctx_b = PScript_CreateEx(4000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ok = (pos >= 1024 && ctx_a != NULL && ctx_b != NULL &&
                PScript_SetGlobalNumber(ctx_a, "seed", -1, 10.0) == PSCRIPT_OK &&
                PScript_SetGlobalNumber(ctx_b, "seed", -1, 20.0) == PSCRIPT_OK &&
                PScript_RegisterGlobalJsonFunction(ctx_a, "hostFn", -1,
                        bc_test_native_fn, &cb_a) == PSCRIPT_OK &&
                PScript_RegisterGlobalJsonFunction(ctx_b, "hostFn", -1,
                        bc_test_native_fn, &cb_b) == PSCRIPT_OK &&
                /* ctx_a compiles & caches; ctx_b loads cached bytecode. */
                PScript_Evaluate(ctx_a, src_a, pos) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_a), "115") == 0 &&
                PScript_Evaluate(ctx_b, src_a, pos) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_b), "225") == 0 &&
                cb_a.calls == 1 && cb_b.calls == 1 &&
                /* Mutating & destroying ctx_a must not affect ctx_b. */
                PScript_CallGlobalJson(ctx_a, "bump", -1, "[1]", -1) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_a), "216") == 0);
        PScript_Destroy(ctx_a);
        ctx_a = NULL;
        ok = ok && PScript_CallGlobalJson(ctx_b, "bump", -1, "[2]", -1) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_b), "427") == 0 &&
                cb_a.calls == 2 && cb_b.calls == 2;
        PScript_Destroy(ctx_b);
        ctx_b = NULL;
    }

    /* 3. Tight heap fallback (dump skipped cleanly) and OOM non-poisoning. */
    if (ok) {
        phase = "tight-heap-fallback";
        len_a = bc_build_padded_script(src_a, 32768, "TIGHT1", 28);
        /* 140 KiB leaves < length+128 KiB free so dump is skipped cleanly. */
        ctx_tight = PScript_CreateEx(4000UL, 140UL * 1024UL);
        ok = (len_a >= 1024 && ctx_tight != NULL &&
                PScript_Evaluate(ctx_tight, src_a, len_a) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_tight), "TIGHT1:10") == 0 &&
                PScript_GetPeakMemoryUsed(ctx_tight) <=
                        PScript_GetMemoryLimit(ctx_tight));
        PScript_Destroy(ctx_tight);
        ctx_tight = NULL;
    }
    if (ok) {
        phase = "oom-non-poisoning";
        /* Populate cache for a 12 KiB script, then hit OOM in a tiny heap
         * while loading/running it, then verify a normal heap still succeeds. */
        big_len = bc_build_padded_script(big_src, 32768, "OOMCHK", 220);
        ctx_a = PScript_CreateEx(4000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ok = (big_len >= 10240 && ctx_a != NULL &&
                PScript_Evaluate(ctx_a, big_src, big_len) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_a), "OOMCHK:10") == 0);
        PScript_Destroy(ctx_a);
        ctx_a = NULL;
        if (ok) {
            ctx_tight = PScript_CreateEx(4000UL, 96UL * 1024UL);
            if (ctx_tight != NULL) {
                rc = PScript_Evaluate(ctx_tight, big_src, big_len);
                ok = (rc == PSCRIPT_ERROR_MEMORY_LIMIT || rc == PSCRIPT_OK);
                PScript_Destroy(ctx_tight);
                ctx_tight = NULL;
            }
        }
        if (ok) {
            ctx_b = PScript_CreateEx(4000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
            ok = (ctx_b != NULL &&
                    PScript_Evaluate(ctx_b, big_src, big_len) == PSCRIPT_OK &&
                    strcmp(PScript_GetResult(ctx_b), "OOMCHK:10") == 0);
            PScript_Destroy(ctx_b);
            ctx_b = NULL;
        }
    }

    /* 4. Bounded LRU eviction (> 48 distinct >= 1 KiB scripts). */
    if (ok) {
        phase = "lru-eviction";
        ctx_a = PScript_CreateEx(8000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ok = (ctx_a != NULL);
        for (i = 0; ok && i < 56; i++) {
            _snprintf(tag, sizeof(tag) - 1, "EV%04d", i);
            tag[sizeof(tag) - 1] = '\0';
            _snprintf(expected, sizeof(expected) - 1, "%s:10", tag);
            expected[sizeof(expected) - 1] = '\0';
            len_a = bc_build_padded_script(src_a, 32768, tag, 30);
            ok = (len_a >= 1024 &&
                    PScript_Evaluate(ctx_a, src_a, len_a) == PSCRIPT_OK &&
                    strcmp(PScript_GetResult(ctx_a), expected) == 0);
        }
        /* Re-evaluate evicted #0 and resident #55 on a fresh context. */
        PScript_Destroy(ctx_a);
        ctx_a = PScript_CreateEx(8000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        if (ok) {
            len_a = bc_build_padded_script(src_a, 32768, "EV0000", 30);
            len_b = bc_build_padded_script(src_b, 32768, "EV0055", 30);
            ok = (ctx_a != NULL &&
                    PScript_Evaluate(ctx_a, src_a, len_a) == PSCRIPT_OK &&
                    strcmp(PScript_GetResult(ctx_a), "EV0000:10") == 0 &&
                    PScript_Evaluate(ctx_a, src_b, len_b) == PSCRIPT_OK &&
                    strcmp(PScript_GetResult(ctx_a), "EV0055:10") == 0);
        }
        PScript_Destroy(ctx_a);
        ctx_a = NULL;
    }

    /* 5. Cold vs warm telemetry on a fresh ~24 KiB script and Browser bootstrap. */
    if (ok) {
        phase = "cold-vs-warm-telemetry";
        big_len = bc_build_padded_script(big_src, 32768, "BENCH9", 450);
        ctx_a = PScript_CreateEx(8000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        ctx_b = PScript_CreateEx(8000UL, PSCRIPT_DEFAULT_MEMORY_LIMIT_BYTES);
        memset(&perf_cold, 0, sizeof(perf_cold));
        perf_cold.size = sizeof(perf_cold);
        perf_cold.version = PSCRIPT_PERFORMANCE_VERSION;
        memset(&perf_warm, 0, sizeof(perf_warm));
        perf_warm.size = sizeof(perf_warm);
        perf_warm.version = PSCRIPT_PERFORMANCE_VERSION;
        ok = (big_len >= 20000 && ctx_a != NULL && ctx_b != NULL &&
                PScript_SetPerformanceEnabled(ctx_a, 1) == PSCRIPT_OK &&
                PScript_SetPerformanceEnabled(ctx_b, 1) == PSCRIPT_OK &&
                PScript_Evaluate(ctx_a, big_src, big_len) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_a), "BENCH9:10") == 0 &&
                PScript_GetPerformanceInfo(ctx_a, &perf_cold) == PSCRIPT_OK &&
                PScript_Evaluate(ctx_b, big_src, big_len) == PSCRIPT_OK &&
                strcmp(PScript_GetResult(ctx_b), "BENCH9:10") == 0 &&
                PScript_GetPerformanceInfo(ctx_b, &perf_warm) == PSCRIPT_OK);
        if (ok && progress != NULL) {
            _snprintf(msg, sizeof(msg) - 1,
                    "script-cache bytes=%d cold(total=%lu compile=%lu exec=%lu peak=%lu) "
                    "warm(total=%lu compile=%lu exec=%lu peak=%lu)",
                    big_len, perf_cold.last_total_ms, perf_cold.last_compile_ms,
                    perf_cold.last_execute_ms, PScript_GetPeakMemoryUsed(ctx_a),
                    perf_warm.last_total_ms, perf_warm.last_compile_ms,
                    perf_warm.last_execute_ms, PScript_GetPeakMemoryUsed(ctx_b));
            msg[sizeof(msg) - 1] = '\0';
            progress(msg);
        }
        PScript_Destroy(ctx_a);
        PScript_Destroy(ctx_b);
        ctx_a = NULL;
        ctx_b = NULL;
    }

    if (ok) {
        phase = "browser-bootstrap-warm-isolation";
        memset(&bopt, 0, sizeof(bopt));
        bopt.size = sizeof(bopt);
        bopt.version = PBROWSER_SCRIPT_BOOTSTRAP_VERSION;
        bopt.generation = 1;
        memset(&binfo1, 0, sizeof(binfo1));
        binfo1.size = sizeof(binfo1);
        binfo1.version = PBROWSER_SCRIPT_BOOTSTRAP_VERSION;
        memset(&binfo2, 0, sizeof(binfo2));
        binfo2.size = sizeof(binfo2);
        binfo2.version = PBROWSER_SCRIPT_BOOTSTRAP_VERSION;
        sess1 = PBrowser_ScriptSessionCreate(8000UL);
        sess2 = PBrowser_ScriptSessionCreate(8000UL);
        ok = (sess1 != NULL && sess2 != NULL &&
                PBrowser_ScriptSessionSetGlobalString(sess1,
                        "__pcoreDocumentUrl", "https://example.com/one") == PSCRIPT_OK &&
                PBrowser_ScriptSessionSetGlobalString(sess2,
                        "__pcoreDocumentUrl", "https://example.com/two") == PSCRIPT_OK &&
                PBrowser_ScriptSessionBootstrapBegin(sess1, &bopt) == PSCRIPT_OK);
        for (steps = 0; ok && steps < PBROWSER_SCRIPT_BOOTSTRAP_MAX_STEPS; steps++) {
            ok = (PBrowser_ScriptSessionBootstrapStep(sess1, 1, &binfo1) == PSCRIPT_OK);
            if (ok && binfo1.state == PBROWSER_BOOTSTRAP_COMPLETE) break;
        }
        ok = ok && binfo1.state == PBROWSER_BOOTSTRAP_COMPLETE &&
                PBrowser_ScriptSessionBootstrapBegin(sess2, &bopt) == PSCRIPT_OK;
        for (steps = 0; ok && steps < PBROWSER_SCRIPT_BOOTSTRAP_MAX_STEPS; steps++) {
            ok = (PBrowser_ScriptSessionBootstrapStep(sess2, 1, &binfo2) == PSCRIPT_OK);
            if (ok && binfo2.state == PBROWSER_BOOTSTRAP_COMPLETE) break;
        }
        ok = ok && binfo2.state == PBROWSER_BOOTSTRAP_COMPLETE &&
                PBrowser_ScriptSessionEvaluate(sess1,
                        "window.tag='S1';document.URL==='https://example.com/one'", -1) == PSCRIPT_OK &&
                strcmp(PBrowser_ScriptSessionGetResult(sess1), "true") == 0 &&
                PBrowser_ScriptSessionEvaluate(sess2,
                        "typeof window.tag==='undefined'&&document.URL==='https://example.com/two'", -1) == PSCRIPT_OK &&
                strcmp(PBrowser_ScriptSessionGetResult(sess2), "true") == 0;
        if (ok && progress != NULL) {
            _snprintf(msg, sizeof(msg) - 1,
                    "browser-bootstrap pass1(active=%lu max_step=%lu stages=%lu mem=%lu) "
                    "pass2(active=%lu max_step=%lu stages=%lu mem=%lu)",
                    binfo1.active_ms, binfo1.max_step_ms, binfo1.completed_stages,
                    PBrowser_ScriptSessionMemoryUsed(sess1),
                    binfo2.active_ms, binfo2.max_step_ms, binfo2.completed_stages,
                    PBrowser_ScriptSessionMemoryUsed(sess2));
            msg[sizeof(msg) - 1] = '\0';
            progress(msg);
        }
        PBrowser_ScriptSessionDestroy(sess1);
        PBrowser_ScriptSessionDestroy(sess2);
        sess1 = NULL;
        sess2 = NULL;
    }

    /* 6. Persistent static bootstrap bytecode cache: save, read-only load, and
     * fail-closed rejection on 1-byte payload tamper or missing file. */
    if (ok) {
        WCHAR cache_w[MAX_PATH];
        char cache_u8[MAX_PATH * 3];
        HANDLE hf;
        DWORD fsz;
        unsigned char *fbuf;
        DWORD got;
        phase = "bootstrap-static-cache-roundtrip";
#ifdef _WIN32_WCE
        _snwprintf(cache_w, MAX_PATH - 1, L"\\Temp\\positron-test1388-%lu.pbc",
                (unsigned long) GetCurrentProcessId());
#else
        {
            DWORD tlen = GetTempPathW(MAX_PATH - 40, cache_w);
            if (tlen == 0 || tlen >= MAX_PATH - 40) {
                wcscpy(cache_w, L".\\");
            }
            _snwprintf(cache_w + wcslen(cache_w),
                    (size_t) (MAX_PATH - 1 - wcslen(cache_w)),
                    L"positron-test1388-%lu.pbc",
                    (unsigned long) GetCurrentProcessId());
        }
#endif
        cache_w[MAX_PATH - 1] = L'\0';
        ok = (WideCharToMultiByte(CP_UTF8, 0, cache_w, -1, cache_u8,
                (int) sizeof(cache_u8), NULL, NULL) > 0);
        if (ok) {
            (void) DeleteFileW(cache_w);
            ok = (PBrowser_LoadBootstrapCache(cache_u8) != PBROWSER_OK &&
                    PBrowser_SaveBootstrapCache(cache_u8) == PBROWSER_OK &&
                    PBrowser_LoadBootstrapCache(cache_u8) == PBROWSER_OK);
        }
        if (ok) {
            phase = "bootstrap-static-cache-tamper-reject";
            hf = CreateFileW(cache_w, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            ok = (hf != INVALID_HANDLE_VALUE);
            if (ok) {
                fsz = GetFileSize(hf, NULL);
                fbuf = (fsz > 128 && fsz < 2048UL * 1024UL) ?
                        (unsigned char *) malloc(fsz) : NULL;
                got = 0;
                ok = (fbuf != NULL &&
                        ReadFile(hf, fbuf, fsz, &got, NULL) && got == fsz);
                if (ok) {
                    fbuf[fsz - 1] ^= 0x5AU;
                    SetFilePointer(hf, 0, NULL, FILE_BEGIN);
                    got = 0;
                    ok = (WriteFile(hf, fbuf, fsz, &got, NULL) && got == fsz);
                }
                free(fbuf);
                CloseHandle(hf);
            }
            ok = ok && (PBrowser_LoadBootstrapCache(cache_u8) != PBROWSER_OK);
        }
        (void) DeleteFileW(cache_w);
    }

    if (ctx_a != NULL) PScript_Destroy(ctx_a);
    if (ctx_b != NULL) PScript_Destroy(ctx_b);
    if (ctx_tight != NULL) PScript_Destroy(ctx_tight);
    if (sess1 != NULL) PBrowser_ScriptSessionDestroy(sess1);
    if (sess2 != NULL) PBrowser_ScriptSessionDestroy(sess2);
    if (src_a != NULL) free(src_a);
    if (src_b != NULL) free(src_b);
    if (big_src != NULL) free(big_src);
    if (!ok && error != NULL && error_capacity > 0) {
        _snprintf(error, (size_t) error_capacity - 1,
                "Bytecode cache contract failed: %s", phase);
        error[error_capacity - 1] = '\0';
    }
    return ok;
}
