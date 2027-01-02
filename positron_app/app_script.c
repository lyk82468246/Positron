/*
 * positron_app/app_script.c - private Browser ScriptSession adapter.
 */

#include <stdlib.h>
#include <string.h>
#ifdef _DEBUG
#include <stdio.h>
#endif

#include "app_debug.h"
#include "app_script.h"
#include "positron_script.h"

#define APP_SCRIPT_EVENT_MAX          64
#define APP_SCRIPT_NO_SELECT_KEY      0xffffffffUL
/* Classic third-party libraries are evaluated synchronously on the WM6 UI
 * thread.  Keep their budget finite, but allow the slowest supported device
 * enough time to initialize the bounded DOM/event facade.  This is an
 * application policy; the Browser/Script ABI remains caller-selected. */
#define APP_SCRIPT_EVALUATION_BUDGET_MS \
        (PSCRIPT_DEFAULT_BUDGET_MS * 8UL)

typedef struct AppScriptEventBinding AppScriptEventBinding;

struct AppScriptEventBinding {
    AppScriptEventBinding *next;
    AppScriptContext *context;
    HANDLE core_listener;
    unsigned int script_listener;
    char element_id[APP_SCRIPT_URL_MAX];
    char event_type[APP_SCRIPT_REL_MAX];
};

struct AppScriptContext {
    HANDLE document;
    HANDLE session;
    char document_url[APP_SCRIPT_URL_MAX];
    AppScriptHostCallbacks callbacks;
    AppScriptEventBinding *events;
    unsigned int next_listener;
    AppScriptPendingNavigation pending_navigation;
    int history_length;
    int history_index;
    int history_can_commit;
    int viewport_width;
    int viewport_height;
    int dpi;
    unsigned int native_select_key_index;
    char native_edit_target_id[APP_SCRIPT_URL_MAX];
    unsigned long native_button_target_token;
    unsigned long bootstrap_generation;
    int bootstrap_pending;
    int script_next;
    int script_executed;
    int script_ignored;
    int script_errors;
    int script_complete;
    AppSettingsStore *settings_store;
    AppSettingsServices settings_services;
    unsigned long settings_tab_id;
    unsigned long settings_generation;
    int settings_phase;
    AppRuntimeServices runtime_services;
    int runtime_bound;
    int cookie_registered;
};

#ifdef _DEBUG
static void app_script_debug_click(const PBrowserScriptClickEventInfo *info,
        int result, int allowed)
{
    char message[256];

    _snprintf(message, sizeof(message) - 1,
            "positron script-click type=%s x=%d y=%d result=%d allowed=%d\r\n",
            info != NULL && info->event_type != NULL ? info->event_type :
            "", info != NULL ? info->x : 0, info != NULL ? info->y : 0,
            result, allowed);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_script_debug_log_script(AppScriptContext *context, int index,
        const PCoreScriptInfo *info, const char *url, const char *type,
        const char *outcome, int result)
{
    char message[1024];
    HANDLE session;
    unsigned long memory_used;
    unsigned long memory_peak;
    unsigned long memory_limit;
    const char *error_text;

    session = context != NULL ? context->session : NULL;
    memory_used = PBrowser_ScriptSessionMemoryUsed(session);
    memory_peak = PBrowser_ScriptSessionPeakMemoryUsed(session);
    memory_limit = PBrowser_ScriptSessionMemoryLimit(session);
    error_text = PBrowser_ScriptSessionGetError(session);

    _snprintf(message, sizeof(message) - 1,
            "positron script-state page=%s index=%d kind=%d url=%s "
            "available=%d source_bytes=%d url_bytes=%d type_bytes=%d "
            "data_bytes=%d type=%s outcome=%s result=%d "
            "heap_used=%lu heap_peak=%lu heap_limit=%lu error=%s\r\n",
            context != NULL ? context->document_url : "",
            index,
            info != NULL ? info->kind : 0,
            url != NULL ? url : "",
            info != NULL ? info->available : 0,
            info != NULL ? info->source_bytes : 0,
            info != NULL ? info->url_bytes : 0,
            info != NULL ? info->type_bytes : 0,
            info != NULL ? info->data_bytes : 0,
            type != NULL ? type : "",
            outcome != NULL ? outcome : "",
            result, memory_used, memory_peak, memory_limit,
            error_text != NULL ? error_text : "");
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_script_debug_log_summary(AppScriptContext *context, int count,
        int executed, int ignored, int errors)
{
    char message[512];
    HANDLE session;
    unsigned long memory_used;
    unsigned long memory_peak;
    unsigned long memory_limit;

    session = context != NULL ? context->session : NULL;
    memory_used = PBrowser_ScriptSessionMemoryUsed(session);
    memory_peak = PBrowser_ScriptSessionPeakMemoryUsed(session);
    memory_limit = PBrowser_ScriptSessionMemoryLimit(session);

    _snprintf(message, sizeof(message) - 1,
            "positron script-summary page=%s count=%d executed=%d "
            "ignored=%d errors=%d max_source_bytes=%lu "
            "heap_used=%lu heap_peak=%lu heap_limit=%lu\r\n",
            context != NULL ? context->document_url : "",
            count, executed, ignored, errors,
            (unsigned long) PSCRIPT_MAX_SOURCE_BYTES, memory_used,
            memory_peak, memory_limit);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_script_debug_event_binding(const char *action,
        const char *element_id, const char *event_type, int capture,
        unsigned int script_listener, int core_listener)
{
    char message[448];

    _snprintf(message, sizeof(message) - 1,
            "positron script-event-bind action=%s id=%.*s type=%.*s "
            "capture=%d script=%u core=%d\r\n",
            action != NULL ? action : "unknown",
            160, element_id != NULL ? element_id : "",
            64, event_type != NULL ? event_type : "", capture ? 1 : 0,
            script_listener, core_listener ? 1 : 0);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_script_debug_event_callback(const AppScriptEventBinding *binding,
        const PCoreEventInfo *event_info, unsigned int action)
{
    char message[512];

    _snprintf(message, sizeof(message) - 1,
            "positron script-event-callback id=%.*s type=%.*s phase=%u "
            "target=%.*s current=%.*s action=%u\r\n",
            binding != NULL ? 160 : 0,
            binding != NULL ? binding->element_id : "",
            binding != NULL ? 64 : 0,
            binding != NULL ? binding->event_type : "",
            event_info != NULL ? event_info->phase : 0,
            event_info != NULL && event_info->target_id != NULL ? 160 : 0,
            event_info != NULL && event_info->target_id != NULL ?
                    event_info->target_id : "",
            event_info != NULL && event_info->current_target_id != NULL ?
                    160 : 0,
            event_info != NULL && event_info->current_target_id != NULL ?
                    event_info->current_target_id : "", action);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_script_debug_event_relation(const char *id,
        unsigned int relation, int result, const char *value)
{
#if APP_DEBUG_DOM_TRACE
    char message[384];

    _snprintf(message, sizeof(message) - 1,
            "positron script-event-relation id=%.*s relation=%u "
            "result=%d value=%.*s\r\n", 160, id != NULL ? id : "",
            relation, result, 96, value != NULL ? value : "");
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
#else
    (void) id;
    (void) relation;
    (void) result;
    (void) value;
#endif
}

static void app_script_debug_event_attribute(const char *id,
        const char *name, int result, const char *value)
{
#if APP_DEBUG_DOM_TRACE
    char message[448];

    _snprintf(message, sizeof(message) - 1,
            "positron script-event-attribute id=%.*s name=%.*s "
            "result=%d value=%.*s\r\n", 160, id != NULL ? id : "",
            96, name != NULL ? name : "", result,
            160, value != NULL ? value : "");
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
#else
    (void) id;
    (void) name;
    (void) result;
    (void) value;
#endif
}
#endif

static void app_script_copy_text(char *target, int capacity,
        const char *source)
{
    int length;

    if (target == NULL || capacity <= 0) {
        return;
    }
    target[0] = '\0';
    if (source == NULL || capacity == 1) {
        return;
    }
    length = (int) strlen(source);
    if (length >= capacity) {
        length = capacity - 1;
    }
    memcpy(target, source, (size_t) length);
    target[length] = '\0';
}

static int app_script_copy_bounded(char *target, int capacity,
        const char *source)
{
    if (target == NULL || capacity <= 0 || source == NULL ||
            (int) strlen(source) >= capacity) {
        return 1;
    }
    app_script_copy_text(target, capacity, source);
    return 0;
}

static int app_script_mutation_result(AppScriptContext *context, int result)
{
    if (result == 0) {
        if (context != NULL && context->callbacks.mutation != NULL) {
            context->callbacks.mutation(context->callbacks.pw, context);
        }
        return 1;
    }
    if (result == 2) {
        return 0;
    }
    return -1;
}

/* Resolve the ephemeral event wrapper used while a native button callback is
 * synchronously dispatching through Browser.  It deliberately compares the
 * complete bounded token against the current transaction instead of treating
 * arbitrary page strings as form-control indexes. */
static int app_script_native_button_target_index(AppScriptContext *context,
        const char *id, unsigned int *out_index)
{
    size_t prefix_length;
    size_t pos;
    unsigned long value;
    unsigned long token;
    char c;

    if (out_index != NULL) {
        *out_index = 0;
    }
    if (context == NULL || id == NULL || out_index == NULL ||
            context->native_button_target_token == 0) {
        return 0;
    }
    prefix_length = strlen(PCORE_NATIVE_BUTTON_TARGET_PREFIX);
    if (strncmp(id, PCORE_NATIVE_BUTTON_TARGET_PREFIX, prefix_length) != 0) {
        return 0;
    }
    if (id[prefix_length] == '\0') {
        return 0;
    }
    value = 0;
    pos = prefix_length;
    while (id[pos] != '\0') {
        c = id[pos++];
        if (c < '0' || c > '9') {
            return 0;
        }
        if (value > 429496729UL) {
            return 0;
        }
        value = value * 10UL + (unsigned long) (c - '0');
    }
    token = context->native_button_target_token;
    if (value == 0 || value != token || token > 0xffffffffUL) {
        return 0;
    }
    *out_index = (unsigned int) (token - 1UL);
    return 1;
}

static int app_script_native_button_target_id(AppScriptContext *context,
        char *out_id, int out_capacity)
{
    char digits[16];
    unsigned long value;
    int digit_count;
    int prefix_length;
    int i;

    if (out_id == NULL || out_capacity <= 0) {
        return 0;
    }
    out_id[0] = '\0';
    if (context == NULL || context->native_button_target_token == 0) {
        return 0;
    }
    value = context->native_button_target_token;
    digit_count = 0;
    do {
        if (digit_count >= (int) sizeof(digits)) {
            return 0;
        }
        digits[digit_count++] = (char) ('0' + (value % 10UL));
        value /= 10UL;
    } while (value != 0);
    prefix_length = (int) strlen(PCORE_NATIVE_BUTTON_TARGET_PREFIX);
    if (prefix_length + digit_count + 1 >= out_capacity) {
        return 0;
    }
    memcpy(out_id, PCORE_NATIVE_BUTTON_TARGET_PREFIX,
            (size_t) prefix_length);
    for (i = 0; i < digit_count; i++) {
        out_id[prefix_length + i] = digits[digit_count - i - 1];
    }
    out_id[prefix_length + digit_count] = '\0';
    return 1;
}

static int app_script_has_element(void *pw, const char *id)
{
    AppScriptContext *context;
    unsigned int form_index;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            id[0] == '\0') {
        return -1;
    }
    if (app_script_native_button_target_index(context, id, &form_index)) {
        return 1;
    }
    return PCore_NodeExistsById(context->document, id);
}

static int app_script_get_text(void *pw, const char *id, char *out_text,
        int out_capacity, int *out_len)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_len == NULL || out_capacity < 0 ||
            (out_text == NULL && out_capacity != 0) ||
            (out_text != NULL && out_capacity <= 0)) {
        return -1;
    }
    return PCore_NodeTextContentById(context->document, id, out_text,
            out_capacity, out_len) == 0 ? 0 : -1;
}

static int app_script_get_content_editable(void *pw, const char *id,
        int *out_editable)
{
    AppScriptContext *context;
    PCoreContentEditableInfo info;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_editable == NULL) {
        return -1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (PCore_ContentEditableInfoById(context->document, id, &info) != 0) {
        return -1;
    }
    *out_editable = info.editable ? 1 : 0;
    return *out_editable;
}

static int app_script_get_content_editable_selection(void *pw,
        const char *id, int *out_start, int *out_end, int *out_direction)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || id == NULL || out_start == NULL ||
            out_end == NULL || out_direction == NULL) {
        return -1;
    }
    if (context->callbacks.get_contenteditable_selection == NULL) {
        return 0;
    }
    return context->callbacks.get_contenteditable_selection(
            context->callbacks.pw, context, id, out_start, out_end,
            out_direction);
}

static int app_script_set_content_editable_selection(void *pw,
        const char *id, int start, int end, int direction)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || id == NULL || start < 0 || end < 0 ||
            direction < PBROWSER_SCRIPT_CONTENT_SELECTION_NONE ||
            direction > PBROWSER_SCRIPT_CONTENT_SELECTION_BACKWARD) {
        return -1;
    }
    if (context->callbacks.set_contenteditable_selection == NULL) {
        return 0;
    }
    return context->callbacks.set_contenteditable_selection(
            context->callbacks.pw, context, id, start, end, direction);
}

static int app_script_set_content_editable_text(void *pw, const char *id,
        const char *text)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            text == NULL) {
        return -1;
    }
    result = PCore_ContentEditableSetTextById(context->document, id, text);
    if (result == 0) {
        return app_script_mutation_result(context, 0);
    }
    if (result == 1 || result == 2) {
        return 0;
    }
    return -1;
}

static int app_script_get_document_title(void *pw, char *out_text,
        int out_capacity, int *out_len)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || out_len == NULL ||
            out_capacity < 0 ||
            (out_text == NULL && out_capacity != 0) ||
            (out_text != NULL && out_capacity <= 0)) {
        return -1;
    }
    return PCore_DocumentTitle(context->document, out_text, out_capacity,
            out_len) == 0 ? 0 : -1;
}

static int app_script_get_relation(void *pw, const char *id,
        unsigned int relation, unsigned int index, char *out_value,
        int out_capacity, int *out_bytes, int *out_number)
{
    AppScriptContext *context;
    unsigned int form_index;
    const char tag_name[] = "button";
    int tag_bytes;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_capacity < 0 ||
            (out_value == NULL && out_capacity != 0) ||
            (out_value != NULL && out_capacity <= 0)) {
        return -1;
    }
    /* Browser requests numeric relations with out_bytes == NULL and string
     * relations with out_number == NULL (including the size-probe call).
     * These optional outputs must retain the Core callback contract.  Requiring
     * both silently empties children/querySelector and loses delegated targets. */
    if (app_script_native_button_target_index(context, id, &form_index)) {
        if (out_bytes != NULL) {
            *out_bytes = 0;
        }
        if (out_number != NULL) {
            *out_number = 0;
        }
        if (relation == PCORE_NODE_RELATION_TAG_NAME) {
            tag_bytes = (int) strlen(tag_name);
            if (out_bytes != NULL) {
                *out_bytes = tag_bytes;
            }
            if (out_value != NULL && out_capacity > 0) {
                if (tag_bytes >= out_capacity) {
                    tag_bytes = out_capacity - 1;
                }
                memcpy(out_value, tag_name, (size_t) tag_bytes);
                out_value[tag_bytes] = '\0';
            }
#ifdef _DEBUG
            app_script_debug_event_relation(id, relation, 0, tag_name);
#endif
            return 0;
        }
#ifdef _DEBUG
        app_script_debug_event_relation(id, relation, 2, "");
#endif
        return 2;
    }
    return PCore_NodeRelationById(context->document, id, relation, index,
            out_value, out_capacity, out_bytes, out_number);
}

static int app_script_set_text(void *pw, const char *id, const char *text)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            text == NULL) {
        return -1;
    }
    result = PCore_NodeSetTextContentById(context->document, id, text);
    return app_script_mutation_result(context, result);
}

/* Browser owns wrapper reconciliation; Core owns each atomic mutation.
 * The host only maps its result and posts the existing deferred relayout. */
static int app_script_extended_write_result(AppScriptContext *context, int result)
{
    return result == 3 ? 0 : app_script_mutation_result(context, result);
}

static int app_script_set_child_text(void *pw, const char *id,
        unsigned int index, const char *text)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || text == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeSetTextChildById(context->document, id, index, text));
}

static int app_script_set_character_data(void *pw, const char *id,
        unsigned int index, unsigned int type, const char *text)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || text == NULL) return -1;
    if (type != 4 && type != 8) return 0;
    return app_script_extended_write_result(context,
            PCore_NodeSetCharacterDataChildById(context->document, id, index, text));
}

static int app_script_split_text(void *pw, const char *id,
        unsigned int index, unsigned int offset)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeSplitTextChildById(context->document, id, index, offset));
}

static int app_script_replace_whole_text(void *pw, const char *id,
        unsigned int index, const char *text)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || text == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeReplaceWholeTextChildById(context->document, id, index, text));
}

static int app_script_normalize_text(void *pw, const char *id)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeNormalizeById(context->document, id));
}

static int app_script_insert_text(void *pw, const char *id,
        unsigned int index, const char *text)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || text == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeInsertTextChildById(context->document, id, index, text));
}

static int app_script_insert_text_list(void *pw, const char *id,
        unsigned int index, const char *const *texts, unsigned int count)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || texts == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeInsertTextChildListById(context->document, id, index, texts, count));
}

static int app_script_set_inner_html(void *pw, const char *id, const char *html)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || html == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeSetInnerHTMLById(context->document, id, html));
}

static int app_script_insert_adjacent_html(void *pw, const char *id,
        unsigned int position, const char *html)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || html == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeInsertAdjacentHTMLById(context->document, id, position, html));
}

static int app_script_set_outer_html(void *pw, const char *id, const char *html)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL || html == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeSetOuterHTMLById(context->document, id, html));
}

static int app_script_create_element_child_at(void *pw, const char *parent_id,
        const char *tag_name, const char *element_id, unsigned int child_index)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || parent_id == NULL ||
            tag_name == NULL || element_id == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeCreateElementChildAtById(context->document, parent_id,
            tag_name, element_id, child_index));
}

static int app_script_create_comment_child_at(void *pw, const char *parent_id,
        unsigned int child_index, const char *data)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || parent_id == NULL ||
            data == NULL) return -1;
    return app_script_extended_write_result(context,
            PCore_NodeCreateCommentChildAtById(context->document, parent_id,
            child_index, data));
}

static int app_script_set_document_title(void *pw, const char *text)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || text == NULL) return -1;
    result = PCore_DocumentSetTitle(context->document, text);
    if (result == 0) {
        if (context->callbacks.title_changed != NULL) {
            context->callbacks.title_changed(context->callbacks.pw, context);
        }
        return 1;
    }
    if (result == 2 || result == 3) {
        return 0;
    }
    return -1;
}

static int app_script_get_value(void *pw, const char *id, char *out_value,
        int out_capacity, int *out_len)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_len == NULL || out_capacity < 0 ||
            (out_value == NULL && out_capacity != 0) ||
            (out_value != NULL && out_capacity <= 0)) {
        return -1;
    }
    return PCore_NodeValueById(context->document, id, out_value,
            out_capacity, out_len) == 0 ? 0 : -1;
}

static int app_script_set_value(void *pw, const char *id, const char *value)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            value == NULL) {
        return -1;
    }
    result = PCore_NodeSetValueById(context->document, id, value);
    if (result == 0 && context->callbacks.control_value_applied != NULL)
        context->callbacks.control_value_applied(context->callbacks.pw, context);
    return app_script_mutation_result(context, result);
}

static int app_script_get_default_value(void *pw, const char *id,
        char *out_value, int out_capacity, int *out_len)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_len == NULL || out_capacity < 0 ||
            (out_value == NULL && out_capacity != 0) ||
            (out_value != NULL && out_capacity <= 0)) {
        return -1;
    }
    return PCore_NodeDefaultValueById(context->document, id, out_value,
            out_capacity, out_len) == 0 ? 0 : -1;
}

static int app_script_set_default_value(void *pw, const char *id,
        const char *value)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            value == NULL) {
        return -1;
    }
    result = PCore_NodeSetDefaultValueById(context->document, id, value);
    return app_script_mutation_result(context, result);
}

static int app_script_get_checked(void *pw, const char *id,
        int *out_checked)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_checked == NULL) {
        return -1;
    }
    return PCore_NodeCheckedById(context->document, id, out_checked) == 0 ?
            0 : -1;
}

static int app_script_set_checked(void *pw, const char *id, int checked)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) {
        return -1;
    }
    result = PCore_NodeSetCheckedById(context->document, id,
            checked ? 1 : 0);
    return app_script_mutation_result(context, result);
}

static int app_script_get_default_checked(void *pw, const char *id,
        int *out_checked)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_checked == NULL) {
        return -1;
    }
    return PCore_NodeDefaultCheckedById(context->document, id,
            out_checked) == 0 ? 0 : -1;
}

static int app_script_set_default_checked(void *pw, const char *id,
        int checked)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) {
        return -1;
    }
    result = PCore_NodeSetDefaultCheckedById(context->document, id,
            checked ? 1 : 0);
    return app_script_mutation_result(context, result);
}

static int app_script_get_selected_index(void *pw, const char *id,
        int *out_index)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_index == NULL) {
        return -1;
    }
    return PCore_NodeSelectedIndexById(context->document, id, out_index) == 0 ?
            0 : -1;
}

static int app_script_set_selected_index(void *pw, const char *id,
        int index)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) {
        return -1;
    }
    result = PCore_NodeSetSelectedIndexById(context->document, id, index);
    return app_script_mutation_result(context, result);
}

static int app_script_get_selected(void *pw, const char *id,
        int *out_selected)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_selected == NULL) {
        return -1;
    }
    return PCore_NodeSelectedById(context->document, id, out_selected) == 0 ?
            0 : -1;
}

static int app_script_set_selected(void *pw, const char *id, int selected)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) {
        return -1;
    }
    result = PCore_NodeSetSelectedById(context->document, id,
            selected ? 1 : 0);
    return app_script_mutation_result(context, result);
}

static int app_script_get_default_selected(void *pw, const char *id,
        int *out_selected)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            out_selected == NULL) {
        return -1;
    }
    return PCore_NodeDefaultSelectedById(context->document, id,
            out_selected) == 0 ? 0 : -1;
}

static int app_script_set_default_selected(void *pw, const char *id,
        int selected)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL) {
        return -1;
    }
    result = PCore_NodeSetDefaultSelectedById(context->document, id,
            selected ? 1 : 0);
    return app_script_mutation_result(context, result);
}

static int app_script_remove_child(void *pw, const char *parent_id,
        const char *child_id)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || parent_id == NULL ||
            child_id == NULL) {
        return -1;
    }
    result = PCore_NodeRemoveChildById(context->document, parent_id,
            child_id);
    return app_script_mutation_result(context, result);
}

static int app_script_set_attribute(void *pw, const char *id,
        const char *name, const char *value)
{
    AppScriptContext *context;
    unsigned int form_index;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            name == NULL || value == NULL) {
        return -1;
    }
#ifdef _DEBUG
    {
        char message[512];

        _snprintf(message, sizeof(message) - 1,
                "positron script-attribute-set id=%.*s name=%.*s "
                "value=%.*s\r\n", 160, id, 96, name, 192, value);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
#endif
    if (app_script_native_button_target_index(context, id, &form_index)) {
        result = PCore_FormControlSetAttributeByIndex(context->document,
                form_index, name, value);
        return app_script_mutation_result(context, result);
    }
    result = PCore_NodeSetAttributeById(context->document, id, name, value);
    return app_script_mutation_result(context, result);
}

static int app_script_remove_attribute(void *pw, const char *id,
        const char *name)
{
    AppScriptContext *context;
    unsigned int form_index;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            name == NULL) {
        return -1;
    }
    if (app_script_native_button_target_index(context, id, &form_index)) {
        result = PCore_FormControlRemoveAttributeByIndex(context->document,
                form_index, name);
        return app_script_mutation_result(context, result);
    }
    result = PCore_NodeRemoveAttributeById(context->document, id, name);
    return app_script_mutation_result(context, result);
}

static int app_script_get_attribute(void *pw, const char *id,
        const char *name, char *out_value, int out_capacity, int *out_len)
{
    AppScriptContext *context;
    unsigned int form_index;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || id == NULL ||
            name == NULL || out_len == NULL || out_capacity < 0 ||
            (out_value == NULL && out_capacity != 0) ||
            (out_value != NULL && out_capacity <= 0)) {
        return -1;
    }
    if (app_script_native_button_target_index(context, id, &form_index)) {
        result = PCore_FormControlAttributeByIndex(context->document,
                form_index, name, out_value, out_capacity, out_len);
#ifdef _DEBUG
        app_script_debug_event_attribute(id, name, result,
                result == 0 && out_value != NULL ? out_value : "");
#endif
        return result == 0 ? 0 : (result == 2 ? 1 : -1);
    }
    result = PCore_NodeAttributeById(context->document, id, name,
            out_value, out_capacity, out_len);
    if (result == 0) {
        return 0;
    }
    return result == 2 ? 1 : -1;
}

static int app_script_document_write(void *pw, unsigned int script_index,
        const char *html, int append_newline)
{
    AppScriptContext *context;
    char *fragment;
    int html_length;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || html == NULL) {
        return -1;
    }
    html_length = (int) strlen(html);
    fragment = (char *) malloc((size_t) html_length +
            (append_newline ? 2U : 1U));
    if (fragment == NULL) {
        return -1;
    }
    memcpy(fragment, html, (size_t) html_length);
    if (append_newline) {
        fragment[html_length++] = '\n';
    }
    fragment[html_length] = '\0';
    result = PCore_NodeInsertHTMLAfterScriptByIndex(context->document,
            script_index, fragment);
    free(fragment);
    return app_script_mutation_result(context, result);
}

static const char *app_script_active_element(void *pw)
{
    AppScriptContext *context;
    static char id[PBROWSER_SCRIPT_ACTIVE_ELEMENT_ID_MAX];
    int bytes;

    context = (AppScriptContext *) pw;
    id[0] = '\0';
    if (context == NULL || context->document == NULL) {
        return NULL;
    }
    bytes = 0;
    if (PCore_InteractionFocusElementId(context->document, id,
            sizeof(id), &bytes) != 0 || bytes <= 0) {
        return NULL;
    }
    return id;
}

static const char *app_script_interaction_element(void *pw,
        const char *state)
{
    AppScriptContext *context;
    static char id[PBROWSER_SCRIPT_ACTIVE_ELEMENT_ID_MAX];
    unsigned int state_flag;
    int bytes;

    context = (AppScriptContext *) pw;
    id[0] = '\0';
    if (context == NULL || context->document == NULL || state == NULL) {
        return NULL;
    }
    if (strcmp(state, PBROWSER_SCRIPT_INTERACTION_ACTIVE) == 0) {
        state_flag = PCORE_INTERACTION_ACTIVE;
    } else if (strcmp(state, PBROWSER_SCRIPT_INTERACTION_HOVER) == 0) {
        state_flag = PCORE_INTERACTION_HOVER;
    } else {
        return NULL;
    }
    bytes = 0;
    if (PCore_InteractionStateElementId(context->document, state_flag,
            id, sizeof(id), &bytes) != 0 || bytes <= 0) {
        return NULL;
    }
    return id;
}

static int app_script_focus_request(void *pw,
        const PBrowserScriptFocusRequestInfo *info)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(PBrowserScriptFocusRequestInfo) ||
            info->element_id == NULL || info->element_id[0] == '\0') {
        return -1;
    }
    if (!info->focused) {
        result = PCore_InteractionClear(context->document,
                PCORE_INTERACTION_FOCUS);
        if (result < 0) {
            return -1;
        }
    } else if (PCore_InteractionFocusById(context->document,
            info->element_id) < 0) {
        return -1;
    }
    if (context->callbacks.mutation != NULL) {
        context->callbacks.mutation(context->callbacks.pw, context);
    }
    return 0;
}

static unsigned int app_script_event_callback(void *pw,
        const PCoreEventInfo *event_info)
{
    AppScriptEventBinding *binding;
    PBrowserScriptEventInfoEx browser_event_ex;
    PBrowserScriptEventInfo *browser_event;
    PCorePointerEventData ptr_data;
    unsigned int action;

    binding = (AppScriptEventBinding *) pw;
    if (binding == NULL || binding->context == NULL ||
            binding->context->session == NULL || event_info == NULL) {
        return PCORE_EVENT_ACTION_NONE;
    }
    memset(&browser_event_ex, 0, sizeof(browser_event_ex));
    browser_event_ex.size = sizeof(browser_event_ex);
    browser_event = &browser_event_ex.base;
    browser_event->size = sizeof(*browser_event);
    browser_event->phase = event_info->phase;
    browser_event->bubbles = event_info->bubbles;
    browser_event->cancelable = event_info->cancelable;
    browser_event->trusted = event_info->trusted;
    browser_event->default_prevented = event_info->default_prevented;
    browser_event->key = event_info->key;
    browser_event->key_code = event_info->key_code;
    browser_event->char_code = event_info->char_code;
    browser_event->repeat = event_info->repeat;
    browser_event->shift = event_info->shift;
    browser_event->ctrl = event_info->ctrl;
    browser_event->alt = event_info->alt;
    browser_event->input_type = event_info->input_type;
    browser_event->data = event_info->data;
    browser_event->is_composing = event_info->is_composing;
    browser_event->target_id = event_info->target_id;
    browser_event->current_target_id = event_info->current_target_id;
    memset(&ptr_data, 0, sizeof(ptr_data));
    ptr_data.struct_size = sizeof(ptr_data);
    if (binding->context->document != NULL &&
            PCore_EventGetCurrentPointerData(binding->context->document,
            &ptr_data) == 1) {
        browser_event_ex.has_pointer = 1;
        browser_event_ex.client_x = ptr_data.client_x;
        browser_event_ex.client_y = ptr_data.client_y;
        browser_event_ex.button = ptr_data.button;
        browser_event_ex.buttons = ptr_data.buttons;
        browser_event_ex.pointer_id = ptr_data.pointer_id;
        browser_event_ex.pointer_type = ptr_data.pointer_type;
        action = PBrowser_ScriptSessionDispatchEventEx(
                binding->context->session, binding->script_listener,
                binding->event_type, &browser_event_ex);
    } else {
        action = PBrowser_ScriptSessionDispatchEvent(
                binding->context->session, binding->script_listener,
                binding->event_type, browser_event);
    }
#ifdef _DEBUG
    app_script_debug_event_callback(binding, event_info, action);
#endif
    return (action & PBROWSER_SCRIPT_EVENT_ACTION_PREVENT_DEFAULT) != 0 ?
            PCORE_EVENT_ACTION_PREVENT_DEFAULT : PCORE_EVENT_ACTION_NONE;
}

static unsigned int app_script_add_event_listener(void *pw,
        const char *element_id, const char *event_type, int capture)
{
    AppScriptContext *context;
    AppScriptEventBinding *binding;
    HANDLE listener;
    unsigned int script_listener;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL ||
            context->session == NULL || element_id == NULL ||
            element_id[0] == '\0' || event_type == NULL ||
            event_type[0] == '\0') {
        return 0;
    }
    binding = (AppScriptEventBinding *) calloc(1, sizeof(*binding));
    if (binding == NULL ||
            app_script_copy_bounded(binding->element_id,
            sizeof(binding->element_id), element_id) != 0 ||
            app_script_copy_bounded(binding->event_type,
            sizeof(binding->event_type), event_type) != 0) {
        free(binding);
        return 0;
    }
    binding->context = context;
    script_listener = context->next_listener++;
    if (script_listener == 0) {
        script_listener = context->next_listener++;
    }
    binding->script_listener = script_listener;
    listener = PCore_EventListenerAdd(context->document, binding->element_id,
            binding->event_type, capture, app_script_event_callback, binding);
    if (listener == NULL) {
#ifdef _DEBUG
        app_script_debug_event_binding("failed", element_id, event_type,
                capture, script_listener, 0);
#endif
        free(binding);
        return 0;
    }
    binding->core_listener = listener;
    binding->next = context->events;
    context->events = binding;
#ifdef _DEBUG
    app_script_debug_event_binding("add", binding->element_id,
            binding->event_type, capture, script_listener, 1);
#endif
    return script_listener;
}

static int app_script_remove_event_listener(void *pw,
        unsigned int script_listener)
{
    AppScriptContext *context;
    AppScriptEventBinding *binding;
    AppScriptEventBinding *previous;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL ||
            script_listener == 0) {
        return 0;
    }
    previous = NULL;
    binding = context->events;
    while (binding != NULL && binding->script_listener != script_listener) {
        previous = binding;
        binding = binding->next;
    }
    if (binding == NULL) {
        return 0;
    }
    if (previous == NULL) {
        context->events = binding->next;
    } else {
        previous->next = binding->next;
    }
    PCore_EventListenerRemove(context->document, binding->core_listener);
    free(binding);
    return 1;
}

static int app_script_navigate(void *pw,
        const PBrowserScriptNavigationInfo *info, int *out_value)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || info == NULL || out_value == NULL ||
            info->size < sizeof(*info)) {
        return -1;
    }
    if (info->kind == PBROWSER_SCRIPT_NAVIGATION_REPLACE_STATE ||
            info->kind == PBROWSER_SCRIPT_NAVIGATION_PUSH_STATE) {
        return context->callbacks.navigate == NULL ? 0 :
                context->callbacks.navigate(context->callbacks.pw,
                context, info, out_value);
    }
    if (AppScript_QueueNavigation(context, info) != 0) {
        return 0;
    }
    if (context->callbacks.navigate != NULL) {
        result = context->callbacks.navigate(context->callbacks.pw, context,
                info, out_value);
        if (result <= 0) {
            AppScript_ClearPendingNavigation(context);
        }
        return result;
    }
    return 1;
}

static int app_script_validate_form_submit(void *pw,
        const PBrowserScriptFormSubmitInfo *info, int *out_valid)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || info == NULL || out_valid == NULL ||
            info->size < sizeof(*info) ||
            context->callbacks.validate_form_submit == NULL) {
        return -1;
    }
    *out_valid = -1;
    return context->callbacks.validate_form_submit(
            context->callbacks.pw, context, context->document, info,
            out_valid);
}

static int app_script_submit_form(void *pw,
        const PBrowserScriptFormSubmitInfo *info)
{
    AppScriptContext *context;
    AppFormRequest request;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || info == NULL || info->size < sizeof(*info) ||
            context->callbacks.submit_form == NULL) {
        return -1;
    }
    AppForms_InitRequest(&request);
    result = context->callbacks.submit_form(context->callbacks.pw,
            context, context->document, context->document_url, info,
            &request);
    if (result <= 0) {
        AppForms_ClearRequest(&request);
        return result;
    }
    if (!request.valid) {
        AppForms_ClearRequest(&request);
        return -1;
    }
    if (AppScript_QueueFormNavigation(context, &request) != 0) {
        AppForms_ClearRequest(&request);
        return -1;
    }
    if (context->callbacks.form_navigation == NULL) {
        AppScript_ClearPendingNavigation(context);
        return 0;
    }
    result = context->callbacks.form_navigation(context->callbacks.pw,
            context);
    if (result <= 0) {
        AppScript_ClearPendingNavigation(context);
    }
    return result;
}

static int app_script_submit_form_direct(void *pw,
        const PBrowserScriptFormSubmitInfo *info)
{
    AppScriptContext *context;
    AppFormRequest request;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || info == NULL || info->size < sizeof(*info) ||
            context->callbacks.submit_form_direct == NULL) {
        return -1;
    }
    AppForms_InitRequest(&request);
    result = context->callbacks.submit_form_direct(context->callbacks.pw,
            context, context->document, context->document_url, info,
            &request);
    if (result <= 0) {
        AppForms_ClearRequest(&request);
        return result;
    }
    if (!request.valid) {
        AppForms_ClearRequest(&request);
        return -1;
    }
    if (AppScript_QueueFormNavigation(context, &request) != 0) {
        AppForms_ClearRequest(&request);
        return -1;
    }
    if (context->callbacks.form_navigation == NULL) {
        AppScript_ClearPendingNavigation(context);
        return 0;
    }
    result = context->callbacks.form_navigation(context->callbacks.pw,
            context);
    if (result <= 0) {
        AppScript_ClearPendingNavigation(context);
    }
    return result;
}

static int app_script_form_data_count(void *pw, const char *form_id,
        const char *submitter_id, int *out_count)
{
    AppScriptContext *context;
    HANDLE form_data;
    PCoreFormDataInfo info;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || form_id == NULL ||
            form_id[0] == '\0' || out_count == NULL) {
        return -1;
    }
    form_data = PCore_FormDataByIdEx(context->document, form_id,
            submitter_id);
    if (form_data == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    result = PCore_FormDataInfo(form_data, &info);
    if (result != 1 || info.entry_count >
            PBROWSER_SCRIPT_FORM_DATA_MAX_ENTRIES) {
        PCore_FreeFormData(form_data);
        return 1;
    }
    *out_count = (int) info.entry_count;
    PCore_FreeFormData(form_data);
    return 0;
}

static int app_script_form_data_entry(void *pw, const char *form_id,
        const char *submitter_id, unsigned int entry_index,
        PBrowserScriptFormDataEntryInfo *out_info)
{
    AppScriptContext *context;
    HANDLE form_data;
    PCoreFormDataEntryInfo core_info;
    char name[PBROWSER_SCRIPT_FORM_DATA_NAME_MAX_BYTES + 1];
    char value[PBROWSER_SCRIPT_FORM_DATA_VALUE_MAX_BYTES + 1];
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || form_id == NULL ||
            form_id[0] == '\0' || out_info == NULL ||
            out_info->size < sizeof(*out_info) || out_info->name == NULL ||
            out_info->value == NULL || out_info->filename == NULL ||
            out_info->type == NULL || out_info->name_capacity <= 0 ||
            out_info->value_capacity <= 0 || out_info->filename_capacity <= 0 ||
            out_info->type_capacity <= 0) {
        return -1;
    }
    if (out_info->name_capacity > PBROWSER_SCRIPT_FORM_DATA_NAME_MAX_BYTES + 1 ||
            out_info->value_capacity > PBROWSER_SCRIPT_FORM_DATA_VALUE_MAX_BYTES + 1 ||
            out_info->filename_capacity > PBROWSER_SCRIPT_FORM_DATA_FILENAME_MAX_BYTES + 1 ||
            out_info->type_capacity > PBROWSER_SCRIPT_FORM_DATA_TYPE_MAX_BYTES + 1) {
        return -1;
    }
    form_data = PCore_FormDataByIdEx(context->document, form_id,
            submitter_id);
    if (form_data == NULL) {
        return 1;
    }
    memset(&core_info, 0, sizeof(core_info));
    memset(name, 0, sizeof(name));
    memset(value, 0, sizeof(value));
    result = PCore_FormDataEntryInfo(form_data, entry_index, &core_info,
            name, sizeof(name), value, sizeof(value));
    PCore_FreeFormData(form_data);
    if (result != 1 || (core_info.kind != PBROWSER_SCRIPT_FORM_DATA_STRING &&
            core_info.kind != PBROWSER_SCRIPT_FORM_DATA_FILE) ||
            core_info.name_bytes < 0 || core_info.name_bytes >=
            (int) sizeof(name) || core_info.value_bytes < 0 ||
            core_info.value_bytes >= (int) sizeof(value)) {
        return 1;
    }
    if (core_info.name_bytes >= out_info->name_capacity ||
            (core_info.kind == PBROWSER_SCRIPT_FORM_DATA_STRING &&
            core_info.value_bytes >= out_info->value_capacity) ||
            (core_info.kind == PBROWSER_SCRIPT_FORM_DATA_FILE &&
            core_info.value_bytes >= out_info->filename_capacity)) {
        return -1;
    }
    memcpy(out_info->name, name, (size_t) core_info.name_bytes + 1U);
    out_info->name_bytes = core_info.name_bytes;
    out_info->value[0] = '\0';
    out_info->value_bytes = 0;
    out_info->filename[0] = '\0';
    out_info->filename_bytes = 0;
    out_info->type[0] = '\0';
    out_info->type_bytes = 0;
    if (core_info.kind == PBROWSER_SCRIPT_FORM_DATA_FILE) {
        memcpy(out_info->filename, value, (size_t) core_info.value_bytes + 1U);
        out_info->filename_bytes = core_info.value_bytes;
    } else {
        memcpy(out_info->value, value, (size_t) core_info.value_bytes + 1U);
        out_info->value_bytes = core_info.value_bytes;
    }
    out_info->kind = core_info.kind;
    return 0;
}

static int app_script_scroll(void *pw,
        const PBrowserScriptScrollInfo *info, int *out_x, int *out_y)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->callbacks.scroll == NULL) {
        if (info == NULL || out_x == NULL || out_y == NULL) {
            return -1;
        }
        *out_x = info->scroll_x;
        *out_y = info->scroll_y;
        return 0;
    }
    return context->callbacks.scroll(context->callbacks.pw, context, info,
            out_x, out_y);
}

static int app_script_input_dispatch(void *pw,
        const PBrowserScriptInputEventInfo *info, int *out_default_allowed)
{
    AppScriptContext *context;
    PCoreInputEventDataEx data;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            info->event_type[0] == '\0' || info->input_type == NULL ||
            info->data == NULL || out_default_allowed == NULL) {
        return -1;
    }
    memset(&data, 0, sizeof(data));
    data.struct_size = sizeof(data);
    data.input_type = info->input_type;
    data.data = info->data;
    data.is_composing = info->is_composing ? 1 : 0;
    if (context->native_edit_target_id[0] != '\0') {
        result = PCore_EventDispatchInputExToId(context->document,
                context->native_edit_target_id, info->event_type,
                info->bubbles ? 1 : 0, info->cancelable ? 1 : 0, &data,
                out_default_allowed);
    } else {
        result = PCore_EventDispatchInputExAt(context->document, info->x,
                info->y, info->event_type, info->bubbles ? 1 : 0,
                info->cancelable ? 1 : 0, &data, out_default_allowed);
    }
    return result < 0 ? -1 : 0;
}

static int app_script_edit_dispatch(void *pw,
        const PBrowserScriptEditEventInfo *info)
{
    AppScriptContext *context;
    int default_allowed;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            info->event_type[0] == '\0') {
        return -1;
    }
    default_allowed = 1;
    result = PCore_EventDispatchAt(context->document, info->x, info->y,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, &default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_key_dispatch(void *pw,
        const PBrowserScriptKeyEventInfo *info, int *out_default_allowed)
{
    AppScriptContext *context;
    PCoreKeyEventDataEx data;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            out_default_allowed == NULL || info->size < sizeof(*info) ||
            info->event_type == NULL || info->event_type[0] == '\0' ||
            info->key == NULL || info->key[0] == '\0') {
        return -1;
    }
    memset(&data, 0, sizeof(data));
    data.struct_size = sizeof(data);
    data.key = info->key;
    data.key_code = info->key_code;
    data.char_code = info->char_code;
    data.repeat = info->repeat ? 1 : 0;
    data.shift = info->shift ? 1 : 0;
    data.ctrl = info->ctrl ? 1 : 0;
    data.alt = info->alt ? 1 : 0;
    data.is_composing = info->is_composing ? 1 : 0;
    *out_default_allowed = 1;
    if (context->native_select_key_index != APP_SCRIPT_NO_SELECT_KEY) {
        result = PCore_EventDispatchKeyExToSelectIndex(context->document,
                context->native_select_key_index, info->event_type,
                info->bubbles ? 1 : 0, info->cancelable ? 1 : 0, &data,
                out_default_allowed);
    } else {
        result = PCore_EventDispatchKeyExAt(context->document, info->x,
                info->y, info->event_type, info->bubbles ? 1 : 0,
                info->cancelable ? 1 : 0, &data, out_default_allowed);
    }
    return result < 0 ? -1 : 0;
}

static int app_script_document_key_dispatch(void *pw,
        const PBrowserScriptDocumentKeyEventInfo *info,
        int *out_default_allowed)
{
    AppScriptContext *context;
    PCoreKeyEventDataEx data;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            out_default_allowed == NULL || info->size < sizeof(*info) ||
            info->event_type == NULL || info->event_type[0] == '\0' ||
            info->key == NULL || info->key[0] == '\0') {
        return -1;
    }
    memset(&data, 0, sizeof(data));
    data.struct_size = sizeof(data);
    data.key = info->key;
    data.key_code = info->key_code;
    data.char_code = info->char_code;
    data.repeat = info->repeat ? 1 : 0;
    data.shift = info->shift ? 1 : 0;
    data.ctrl = info->ctrl ? 1 : 0;
    data.alt = info->alt ? 1 : 0;
    data.is_composing = info->is_composing ? 1 : 0;
    *out_default_allowed = 1;
    result = PCore_EventDispatchKeyExToDocument(context->document,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, &data, out_default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_pointer_dispatch(void *pw,
        const PBrowserScriptPointerEventInfo *info,
        int *out_default_allowed)
{
    AppScriptContext *context;
    PCorePointerEventData data;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            out_default_allowed == NULL || info->size < sizeof(*info) ||
            info->event_type == NULL || info->event_type[0] == '\0' ||
            info->pointer_type == NULL || info->pointer_type[0] == '\0') {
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
    data.shift = info->shift ? 1 : 0;
    data.ctrl = info->ctrl ? 1 : 0;
    data.alt = info->alt ? 1 : 0;
    *out_default_allowed = 1;
    result = PCore_EventDispatchPointerAt(context->document, info->x, info->y,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, &data, out_default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_focus_dispatch(void *pw,
        const PBrowserScriptFocusEventInfo *info)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            info->event_type[0] == '\0') {
        return -1;
    }
    result = PCore_EventDispatchAt(context->document, info->x, info->y,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, NULL);
    return result < 0 ? -1 : 0;
}

static int app_script_native_select_dispatch(void *pw,
        const PBrowserScriptNativeSelectEventInfo *info)
{
    AppScriptContext *context;
    int default_allowed;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            info->event_type[0] == '\0') {
        return -1;
    }
    default_allowed = 1;
    result = PCore_EventDispatchAt(context->document, info->x, info->y,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, &default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_click_dispatch(void *pw,
        const PBrowserScriptClickEventInfo *info, int *out_default_allowed)
{
    AppScriptContext *context;
    char target_id[PCORE_NATIVE_BUTTON_TARGET_MAX];
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            strcmp(info->event_type, "click") != 0 ||
            out_default_allowed == NULL) {
        return -1;
    }
    *out_default_allowed = 1;
    if (app_script_native_button_target_id(context, target_id,
            sizeof(target_id))) {
        result = PCore_EventDispatchFormControlEx(context->document,
                (unsigned int) (context->native_button_target_token - 1UL),
                target_id, info->event_type, info->bubbles ? 1 : 0,
                info->cancelable ? 1 : 0, out_default_allowed);
    } else {
        result = PCore_EventDispatchAt(context->document, info->x, info->y,
                info->event_type, info->bubbles ? 1 : 0,
                info->cancelable ? 1 : 0, out_default_allowed);
    }
#ifdef _DEBUG
    app_script_debug_click(info, result, *out_default_allowed);
#endif
    return result < 0 ? -1 : 0;
}

static int app_script_form_event_dispatch(void *pw,
        const PBrowserScriptFormEventInfo *info, int *out_default_allowed)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            (strcmp(info->event_type, "submit") != 0 &&
            strcmp(info->event_type, "reset") != 0) ||
            out_default_allowed == NULL) {
        return -1;
    }
    *out_default_allowed = 1;
    result = PCore_EventDispatchAt(context->document, info->x, info->y,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, out_default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_invalid_event_dispatch(void *pw,
        const PBrowserScriptInvalidEventInfo *info,
        int *out_default_allowed)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->event_type == NULL ||
            strcmp(info->event_type, "invalid") != 0 || info->bubbles ||
            !info->cancelable || out_default_allowed == NULL) {
        return -1;
    }
    *out_default_allowed = 1;
    result = PCore_EventDispatchAt(context->document, info->x, info->y,
            info->event_type, 0, 1, out_default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_form_event_dispatch_by_id(void *pw,
        const PBrowserScriptFormEventInfoEx *info, int *out_default_allowed)
{
    AppScriptContext *context;
    int result;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || info == NULL ||
            info->size < sizeof(*info) || info->element_id == NULL ||
            info->element_id[0] == '\0' || info->event_type == NULL ||
            (strcmp(info->event_type, "submit") != 0 &&
            strcmp(info->event_type, "reset") != 0) ||
            out_default_allowed == NULL) {
        return -1;
    }
    *out_default_allowed = 1;
    result = PCore_EventDispatchToId(context->document, info->element_id,
            info->event_type, info->bubbles ? 1 : 0,
            info->cancelable ? 1 : 0, out_default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_programmatic_click_target(void *pw,
        const char *element_id,
        PBrowserScriptProgrammaticClickTargetInfo *out_info)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->callbacks.get_programmatic_click_target ==
            NULL) {
        return -1;
    }
    return context->callbacks.get_programmatic_click_target(
            context->callbacks.pw, context, element_id, out_info);
}

static int app_script_programmatic_click_validate(void *pw,
        const PBrowserScriptProgrammaticClickInfo *info,
        const PBrowserScriptProgrammaticClickTargetInfo *target,
        int *out_valid)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->callbacks.validate_programmatic_click ==
            NULL) {
        return -1;
    }
    return context->callbacks.validate_programmatic_click(
            context->callbacks.pw, context, info, target, out_valid);
}

static int app_script_programmatic_click_default(void *pw,
        const PBrowserScriptProgrammaticClickDefaultInfo *info)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->callbacks.programmatic_click_default ==
            NULL) {
        return -1;
    }
    return context->callbacks.programmatic_click_default(
            context->callbacks.pw, context, info);
}

static int app_script_programmatic_click_generic(void *pw,
        const PBrowserScriptProgrammaticClickInfo *info)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->callbacks.programmatic_click_generic ==
            NULL) {
        return -1;
    }
    return context->callbacks.programmatic_click_generic(
            context->callbacks.pw, context, info);
}

static int app_script_programmatic_anchor_target(void *pw,
        const char *element_id,
        PBrowserScriptProgrammaticAnchorTargetInfo *out_info)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->callbacks.get_programmatic_anchor_target ==
            NULL) {
        return -1;
    }
    return context->callbacks.get_programmatic_anchor_target(
            context->callbacks.pw, context, element_id, out_info);
}

static int app_script_reset_form(void *pw, const char *form_id)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    if (context == NULL || context->document == NULL || form_id == NULL ||
            form_id[0] == '\0') {
        return -1;
    }
    if (PCore_FormResetById(context->document, form_id) != 0) {
        return 0;
    }
    if (context->callbacks.form_reset_applied != NULL) {
        context->callbacks.form_reset_applied(context->callbacks.pw,
                context);
    } else if (context->callbacks.mutation != NULL) {
        context->callbacks.mutation(context->callbacks.pw, context);
    }
    return 1;
}

static int app_script_is_http_url(const char *url)
{
    if (url == NULL) {
        return 0;
    }
    return _strnicmp(url, "http://", 7) == 0 ||
            _strnicmp(url, "https://", 8) == 0;
}

static __int64 app_script_cookie_utc_now(void)
{
    SYSTEMTIME st;
    FILETIME ft;
    ULARGE_INTEGER uli;
    static const unsigned __int64 epoch_100ns = 116444736000000000UI64;
    __int64 sec;

    GetSystemTime(&st);
    if (!SystemTimeToFileTime(&st, &ft)) {
        return 0;
    }
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    if (uli.QuadPart < epoch_100ns) {
        return 0;
    }
    sec = (__int64) ((uli.QuadPart - epoch_100ns) / 10000000UI64);
    if (sec < 0) {
        return 0;
    }
    if (sec > 253402300799I64) {
        return 253402300799I64;
    }
    return sec;
}

static int app_script_cookie_read(void *user_data, char *output,
        unsigned int capacity)
{
    AppScriptContext *context;
    PHttpCookieContext cookie_ctx;

    context = (AppScriptContext *) user_data;
    if (context == NULL || !context->cookie_registered ||
            context->callbacks.cookie_jar == NULL ||
            !app_script_is_http_url(context->document_url)) {
        return 1;
    }
    memset(&cookie_ctx, 0, sizeof(cookie_ctx));
    cookie_ctx.size = sizeof(cookie_ctx);
    cookie_ctx.version = 1;
    cookie_ctx.url = context->document_url;
    cookie_ctx.site_url = context->document_url;
    cookie_ctx.now = app_script_cookie_utc_now();
    cookie_ctx.top_level_navigation = 0;
    cookie_ctx.safe_method = 1;
    cookie_ctx.script = 1;
    cookie_ctx.redirect_cross_site = 0;
    return PHttp_CookieJarGet(context->callbacks.cookie_jar, &cookie_ctx,
            output, capacity) == PHTTP_COOKIE_OK ? 0 : 1;
}

static int app_script_cookie_write(void *user_data, const char *value,
        unsigned int bytes)
{
    AppScriptContext *context;
    PHttpCookieContext cookie_ctx;

    context = (AppScriptContext *) user_data;
    if (context == NULL || !context->cookie_registered ||
            context->callbacks.cookie_jar == NULL ||
            !app_script_is_http_url(context->document_url)) {
        return 1;
    }
    memset(&cookie_ctx, 0, sizeof(cookie_ctx));
    cookie_ctx.size = sizeof(cookie_ctx);
    cookie_ctx.version = 1;
    cookie_ctx.url = context->document_url;
    cookie_ctx.site_url = context->document_url;
    cookie_ctx.now = app_script_cookie_utc_now();
    cookie_ctx.top_level_navigation = 0;
    cookie_ctx.safe_method = 0;
    cookie_ctx.script = 1;
    cookie_ctx.redirect_cross_site = 0;
    return PHttp_CookieJarSet(context->callbacks.cookie_jar, &cookie_ctx,
            value, bytes) == PHTTP_COOKIE_OK ? 0 : 1;
}

static int app_script_query_simple(void *pw, const char *root_id,
        const char *selector, int first_only, char *out_ids,
        int out_capacity, int *out_bytes)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    return PCore_QuerySimpleSelector(context->document, PCORE_SIMPLE_QUERY_VERSION,
            root_id, selector, first_only, out_ids, out_capacity, out_bytes);
}

static int app_script_child_ids(void *pw, const char *parent_id,
        int max_children, char *out_buf, int out_cap, int *out_bytes,
        int *out_count, int *out_truncated)
{
    AppScriptContext *context;

    context = (AppScriptContext *) pw;
    return PCore_NodeChildElementIdsById(context->document, parent_id,
            max_children, out_buf, out_cap, out_bytes, out_count, out_truncated);
}

static int app_script_register_callbacks(AppScriptContext *context)
{
    PBrowserScriptDomReadCallbacksEx dom_read;
    PBrowserScriptDomRelationCallbacks relation;
    PBrowserDomQueryCallbacks query;
    PBrowserScriptDomWriteCallbacksEx13 write;
    PBrowserScriptContentEditableCallbacks content_editable;
    PBrowserScriptContentEditableSelectionCallbacks content_selection;
    PBrowserScriptDocumentWriteCallbacks document_write;
    PBrowserScriptDomMutationCallbacks mutation;
    PBrowserScriptDomAttributeCallbacks attribute;
    PBrowserScriptDomValueCallbacks value;
    PBrowserScriptDomCheckedCallbacks checked;
    PBrowserScriptFormCallbacks form;
    PBrowserScriptFormDataCallbacksEx form_data;
    PBrowserScriptFormSubmitCallbacks form_submit;
    PBrowserScriptOptionCallbacks option;
    PBrowserScriptEventCallbacks event_callbacks;
    PBrowserScriptNavigationCallbacks navigation;
    PBrowserScriptScrollCallbacks scroll;
    PBrowserScriptActiveElementCallbacks active;
    PBrowserScriptInteractionCallbacks interaction;
    PBrowserScriptFocusRequestCallbacks focus_request;
    PBrowserScriptInputCallbacks input_callbacks;
    PBrowserScriptKeyCallbacks key_callbacks;
    PBrowserScriptDocumentKeyCallbacks document_key_callbacks;
    PBrowserScriptPointerCallbacks pointer_callbacks;
    PBrowserScriptFocusCallbacks focus_callbacks;
    PBrowserScriptEditCallbacks edit_callbacks;
    PBrowserScriptNativeEditCallbacksEx native_edit_callbacks;
    PBrowserScriptNativeSelectCallbacksEx native_select_callbacks;
    PBrowserScriptClickCallbacks click_callbacks;
    PBrowserScriptFormEventCallbacks form_event;
    PBrowserScriptFormResetCallbacks form_reset;
    PBrowserScriptFormEventCallbacksEx form_event_ex;
    PBrowserScriptInvalidCallbacks invalid_callbacks;
    PBrowserScriptFormSubmitDirectCallbacks form_submit_direct;
    PBrowserScriptProgrammaticClickCallbacksEx programmatic_click;
    PBrowserScriptProgrammaticAnchorCallbacks programmatic_anchor;

    memset(&dom_read, 0, sizeof(dom_read));
    dom_read.size = sizeof(dom_read);
    dom_read.pw = context;
    dom_read.has_element = app_script_has_element;
    dom_read.get_text = app_script_get_text;
    dom_read.get_document_title = app_script_get_document_title;
    memset(&relation, 0, sizeof(relation));
    relation.size = sizeof(relation);
    memset(&query, 0, sizeof(query));
    query.size = sizeof(query);
    query.version = PBROWSER_DOM_QUERY_VERSION;
    query.pw = context;
    query.query_simple = app_script_query_simple;
    relation.pw = context;
    relation.get_relation = app_script_get_relation;
    memset(&write, 0, sizeof(write));
    write.size = sizeof(write);
    write.pw = context;
    write.set_text = app_script_set_text;
    write.set_child_text = app_script_set_child_text;
    write.set_character_data_child = app_script_set_character_data;
    write.split_text_child = app_script_split_text;
    write.replace_whole_text_child = app_script_replace_whole_text;
    write.normalize_child_text = app_script_normalize_text;
    write.insert_text_child = app_script_insert_text;
    write.insert_text_child_list = app_script_insert_text_list;
    write.set_inner_html = app_script_set_inner_html;
    write.insert_adjacent_html = app_script_insert_adjacent_html;
    write.set_outer_html = app_script_set_outer_html;
    write.create_element_child_at = app_script_create_element_child_at;
    write.create_comment_child_at = app_script_create_comment_child_at;
    write.set_document_title = app_script_set_document_title;
    memset(&content_editable, 0, sizeof(content_editable));
    content_editable.size = sizeof(content_editable);
    content_editable.pw = context;
    content_editable.get_editable = app_script_get_content_editable;
    content_editable.set_text = app_script_set_content_editable_text;
    memset(&content_selection, 0, sizeof(content_selection));
    content_selection.size = sizeof(content_selection);
    content_selection.pw = context;
    content_selection.get_selection =
            app_script_get_content_editable_selection;
    content_selection.set_selection =
            app_script_set_content_editable_selection;
    memset(&document_write, 0, sizeof(document_write));
    document_write.size = sizeof(document_write);
    document_write.pw = context;
    document_write.write = app_script_document_write;
    memset(&mutation, 0, sizeof(mutation));
    mutation.size = sizeof(mutation);
    mutation.pw = context;
    mutation.remove_child = app_script_remove_child;
    memset(&attribute, 0, sizeof(attribute));
    attribute.size = sizeof(attribute);
    attribute.pw = context;
    attribute.get_attribute = app_script_get_attribute;
    attribute.set_attribute = app_script_set_attribute;
    attribute.remove_attribute = app_script_remove_attribute;
    memset(&value, 0, sizeof(value));
    value.size = sizeof(value);
    value.pw = context;
    value.get_value = app_script_get_value;
    value.set_value = app_script_set_value;
    memset(&checked, 0, sizeof(checked));
    checked.size = sizeof(checked);
    checked.pw = context;
    checked.get_checked = app_script_get_checked;
    checked.set_checked = app_script_set_checked;
    memset(&form, 0, sizeof(form));
    form.size = sizeof(form);
    form.pw = context;
    form.get_default_value = app_script_get_default_value;
    form.set_default_value = app_script_set_default_value;
    form.get_default_checked = app_script_get_default_checked;
    form.set_default_checked = app_script_set_default_checked;
    form.get_selected_index = app_script_get_selected_index;
    form.set_selected_index = app_script_set_selected_index;
    memset(&form_data, 0, sizeof(form_data));
    form_data.size = sizeof(form_data);
    form_data.pw = context;
    form_data.get_count = app_script_form_data_count;
    form_data.get_entry = app_script_form_data_entry;
    memset(&form_submit, 0, sizeof(form_submit));
    form_submit.size = sizeof(form_submit);
    form_submit.pw = context;
    form_submit.validate_submit = app_script_validate_form_submit;
    form_submit.submit_form = app_script_submit_form;
    memset(&form_submit_direct, 0, sizeof(form_submit_direct));
    form_submit_direct.size = sizeof(form_submit_direct);
    form_submit_direct.pw = context;
    form_submit_direct.submit_form = app_script_submit_form_direct;
    memset(&form_reset, 0, sizeof(form_reset));
    form_reset.size = sizeof(form_reset);
    form_reset.pw = context;
    form_reset.reset_form = app_script_reset_form;
    memset(&option, 0, sizeof(option));
    option.size = sizeof(option);
    option.pw = context;
    option.get_selected = app_script_get_selected;
    option.set_selected = app_script_set_selected;
    option.get_default_selected = app_script_get_default_selected;
    option.set_default_selected = app_script_set_default_selected;
    memset(&event_callbacks, 0, sizeof(event_callbacks));
    event_callbacks.size = sizeof(event_callbacks);
    event_callbacks.pw = context;
    event_callbacks.add_listener = app_script_add_event_listener;
    event_callbacks.remove_listener = app_script_remove_event_listener;
    memset(&navigation, 0, sizeof(navigation));
    navigation.size = sizeof(navigation);
    navigation.pw = context;
    navigation.navigate = app_script_navigate;
    memset(&scroll, 0, sizeof(scroll));
    scroll.size = sizeof(scroll);
    scroll.pw = context;
    scroll.scroll = app_script_scroll;
    memset(&active, 0, sizeof(active));
    active.size = sizeof(active);
    active.pw = context;
    active.get_active_element = app_script_active_element;
    memset(&interaction, 0, sizeof(interaction));
    interaction.size = sizeof(interaction);
    interaction.pw = context;
    interaction.get_interaction_element = app_script_interaction_element;
    memset(&focus_request, 0, sizeof(focus_request));
    focus_request.size = sizeof(focus_request);
    focus_request.pw = context;
    focus_request.request_focus = app_script_focus_request;
    memset(&input_callbacks, 0, sizeof(input_callbacks));
    input_callbacks.size = sizeof(input_callbacks);
    input_callbacks.pw = context;
    input_callbacks.dispatch_input = app_script_input_dispatch;
    memset(&key_callbacks, 0, sizeof(key_callbacks));
    key_callbacks.size = sizeof(key_callbacks);
    key_callbacks.pw = context;
    key_callbacks.dispatch_key = app_script_key_dispatch;
    memset(&document_key_callbacks, 0, sizeof(document_key_callbacks));
    document_key_callbacks.size = sizeof(document_key_callbacks);
    document_key_callbacks.pw = context;
    document_key_callbacks.dispatch_document_key =
            app_script_document_key_dispatch;
    memset(&pointer_callbacks, 0, sizeof(pointer_callbacks));
    pointer_callbacks.size = sizeof(pointer_callbacks);
    pointer_callbacks.pw = context;
    pointer_callbacks.dispatch_pointer = app_script_pointer_dispatch;
    memset(&focus_callbacks, 0, sizeof(focus_callbacks));
    focus_callbacks.size = sizeof(focus_callbacks);
    focus_callbacks.pw = context;
    focus_callbacks.dispatch_focus = app_script_focus_dispatch;
    memset(&edit_callbacks, 0, sizeof(edit_callbacks));
    edit_callbacks.size = sizeof(edit_callbacks);
    edit_callbacks.pw = context;
    edit_callbacks.dispatch_edit = app_script_edit_dispatch;
    memset(&native_edit_callbacks, 0, sizeof(native_edit_callbacks));
    native_edit_callbacks.size = sizeof(native_edit_callbacks);
    native_edit_callbacks.pw = context;
    native_edit_callbacks.dispatch_input = app_script_input_dispatch;
    native_edit_callbacks.dispatch_change = app_script_edit_dispatch;
    memset(&native_select_callbacks, 0, sizeof(native_select_callbacks));
    native_select_callbacks.size = sizeof(native_select_callbacks);
    native_select_callbacks.pw = context;
    native_select_callbacks.dispatch_select =
            app_script_native_select_dispatch;
    memset(&click_callbacks, 0, sizeof(click_callbacks));
    click_callbacks.size = sizeof(click_callbacks);
    click_callbacks.pw = context;
    click_callbacks.dispatch_click = app_script_click_dispatch;
    memset(&form_event, 0, sizeof(form_event));
    form_event.size = sizeof(form_event);
    form_event.pw = context;
    form_event.dispatch_form_event = app_script_form_event_dispatch;
    memset(&form_event_ex, 0, sizeof(form_event_ex));
    form_event_ex.size = sizeof(form_event_ex);
    form_event_ex.pw = context;
    form_event_ex.dispatch_form_event =
            app_script_form_event_dispatch_by_id;
    memset(&invalid_callbacks, 0, sizeof(invalid_callbacks));
    invalid_callbacks.size = sizeof(invalid_callbacks);
    invalid_callbacks.pw = context;
    invalid_callbacks.dispatch_invalid = app_script_invalid_event_dispatch;
    memset(&programmatic_click, 0, sizeof(programmatic_click));
    programmatic_click.size = sizeof(programmatic_click);
    programmatic_click.pw = context;
    programmatic_click.get_target = app_script_programmatic_click_target;
    programmatic_click.validate_submit =
            app_script_programmatic_click_validate;
    programmatic_click.perform_default = app_script_programmatic_click_default;
    programmatic_click.dispatch_generic = app_script_programmatic_click_generic;
    memset(&programmatic_anchor, 0, sizeof(programmatic_anchor));
    programmatic_anchor.size = sizeof(programmatic_anchor);
    programmatic_anchor.pw = context;
    programmatic_anchor.get_target = app_script_programmatic_anchor_target;
    if (PBrowser_ScriptSessionRegisterDomReadCallbacksEx(context->session,
            &dom_read) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomRelationCallbacks(
            context->session, &relation) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomQueryCallback(context->session,
            &query) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomChildIdsCallback(context->session,
            app_script_child_ids, context) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomWriteCallbacksEx13(context->session,
            &write) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterContentEditableCallbacks(
            context->session, &content_editable) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterContentEditableSelectionCallbacks(
            context->session, &content_selection) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDocumentWriteCallbacks(
            context->session, &document_write) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomMutationCallbacks(
            context->session, &mutation) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomAttributeCallbacks(
            context->session, &attribute) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomValueCallbacks(context->session,
            &value) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDomCheckedCallbacks(
            context->session, &checked) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormCallbacks(context->session,
            &form) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormDataCallbacksEx(
            context->session, &form_data) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormSubmitDirectCallbacks(
            context->session, &form_submit_direct) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormSubmitCallbacks(
            context->session, &form_submit) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormResetCallbacks(
            context->session, &form_reset) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterOptionCallbacks(context->session,
            &option) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterEventCallbacks(context->session,
            &event_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterNavigationCallbacks(
            context->session, &navigation) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterScrollCallbacks(context->session,
            &scroll) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterActiveElementCallbacks(
            context->session, &active) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterInteractionElementCallbacks(
            context->session, &interaction) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFocusRequestCallbacks(
            context->session, &focus_request) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterInputCallbacks(context->session,
            &input_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterKeyCallbacks(context->session,
            &key_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterDocumentKeyCallbacks(context->session,
            &document_key_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterPointerCallbacks(context->session,
            &pointer_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFocusCallbacks(context->session,
            &focus_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterEditCallbacks(context->session,
            &edit_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterNativeEditCallbacksEx(
            context->session, &native_edit_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterNativeSelectCallbacksEx(
            context->session, &native_select_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterClickCallbacks(context->session,
            &click_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormEventCallbacks(
            context->session, &form_event) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterFormEventCallbacksEx(
            context->session, &form_event_ex) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterInvalidCallbacks(
            context->session, &invalid_callbacks) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterProgrammaticClickCallbacksEx(
            context->session, &programmatic_click) != PSCRIPT_OK ||
            PBrowser_ScriptSessionRegisterProgrammaticAnchorCallbacks(
            context->session, &programmatic_anchor) != PSCRIPT_OK) {
        return 1;
    }
    if (context->callbacks.cookie_jar != NULL &&
            app_script_is_http_url(context->document_url)) {
        PBrowserScriptCookieCallbacks cookie_callbacks;
        memset(&cookie_callbacks, 0, sizeof(cookie_callbacks));
        cookie_callbacks.size = sizeof(cookie_callbacks);
        cookie_callbacks.version = 1;
        cookie_callbacks.user_data = context;
        cookie_callbacks.read = app_script_cookie_read;
        cookie_callbacks.write = app_script_cookie_write;
        if (PBrowser_ScriptSessionRegisterCookieCallbacks(context->session,
                &cookie_callbacks) != PSCRIPT_OK) {
            return 1;
        }
        context->cookie_registered = 1;
    }
    return 0;
}

static AppScriptContext *app_script_create_configured(HANDLE document,
        const char *document_url, int history_length, int history_index,
        int history_can_commit, const char *history_state_json,
        int viewport_width, int viewport_height, int dpi,
        const AppScriptHostCallbacks *callbacks)
{
    AppScriptContext *context;
    double viewport_css_width;
    double viewport_css_height;
    double device_pixel_ratio;

    if (document == NULL || document_url == NULL || callbacks == NULL ||
            callbacks->size < sizeof(AppScriptHostCallbacks)) {
        return NULL;
    }
    context = (AppScriptContext *) calloc(1, sizeof(*context));
    if (context == NULL) {
        return NULL;
    }
    context->document = document;
    app_script_copy_text(context->document_url,
            sizeof(context->document_url), document_url);
    memcpy(&context->callbacks, callbacks, sizeof(context->callbacks));
    context->next_listener = 1;
    context->native_select_key_index = APP_SCRIPT_NO_SELECT_KEY;
    context->history_length = history_length < 1 ? 1 : history_length;
    context->history_index = history_index;
    if (context->history_index < 0 ||
            context->history_index >= context->history_length) {
        context->history_index = context->history_length - 1;
    }
    context->history_can_commit = history_can_commit ? 1 : 0;
    context->viewport_width = viewport_width > 0 ? viewport_width : 1;
    context->viewport_height = viewport_height > 0 ? viewport_height : 1;
    context->dpi = dpi > 0 ? dpi : 96;
    context->session = PBrowser_ScriptSessionCreateEx(
            APP_SCRIPT_EVALUATION_BUDGET_MS,
            PBROWSER_SCRIPT_APPLICATION_MEMORY_LIMIT_BYTES);
    if (context->session == NULL) {
        free(context);
        return NULL;
    }
    viewport_css_width = (double) context->viewport_width * 96.0 /
            (double) context->dpi;
    viewport_css_height = (double) context->viewport_height * 96.0 /
            (double) context->dpi;
    device_pixel_ratio = (double) context->dpi / 96.0;
    if (PBrowser_ScriptSessionSetGlobalString(context->session,
            "__pcoreWindowName", "") != PSCRIPT_OK ||
            PBrowser_ScriptSessionSetGlobalString(context->session,
            "__pcoreDocumentUrl", context->document_url) != PSCRIPT_OK ||
            PBrowser_ScriptSessionSetGlobalNumber(context->session,
            "__pcoreHistoryLength", (double) context->history_length) !=
            PSCRIPT_OK ||
            PBrowser_ScriptSessionSetGlobalJson(context->session,
            "__pcoreHistoryState", history_state_json != NULL ?
            history_state_json : "null") != PSCRIPT_OK ||
            PBrowser_ScriptSessionSetGlobalNumber(context->session,
            "__pcoreViewportWidth", viewport_css_width) != PSCRIPT_OK ||
            PBrowser_ScriptSessionSetGlobalNumber(context->session,
            "__pcoreViewportHeight", viewport_css_height) != PSCRIPT_OK ||
            PBrowser_ScriptSessionSetGlobalNumber(context->session,
            "__pcoreDevicePixelRatio", device_pixel_ratio) != PSCRIPT_OK ||
            app_script_register_callbacks(context) != 0) {
        AppScript_Destroy(context);
        return NULL;
    }
    return context;
}

AppScriptContext *AppScript_Create(HANDLE document,
        const char *document_url, int history_length, int history_index,
        int history_can_commit, const char *history_state_json,
        int viewport_width, int viewport_height, int dpi,
        const AppScriptHostCallbacks *callbacks)
{
    AppScriptContext *context;

    context = app_script_create_configured(document, document_url,
            history_length, history_index, history_can_commit, history_state_json,
            viewport_width, viewport_height, dpi, callbacks);
    if (context != NULL && PBrowser_ScriptSessionEvaluateBootstrap(
            context->session) != PSCRIPT_OK) {
        AppScript_Destroy(context);
        return NULL;
    }
    return context;
}

AppScriptContext *AppScript_CreatePending(HANDLE document,
        const char *document_url, int history_length, int history_index,
        int history_can_commit, const char *history_state_json,
        int viewport_width, int viewport_height, int dpi,
        const AppScriptHostCallbacks *callbacks, unsigned long generation)
{
    AppScriptContext *context;
    PBrowserScriptBootstrapOptions options;

    if (generation == 0) return NULL;
    context = app_script_create_configured(document, document_url,
            history_length, history_index, history_can_commit, history_state_json,
            viewport_width, viewport_height, dpi, callbacks);
    if (context == NULL) return NULL;
#ifdef _DEBUG
    /* Borrow only before Begin; do not retain the raw runtime alias. */
    if (PScript_SetPerformanceEnabled(PBrowser_ScriptSessionRuntime(
            context->session), 1) != PSCRIPT_OK) {
        AppScript_Destroy(context);
        return NULL;
    }
#endif
    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.version = PBROWSER_SCRIPT_BOOTSTRAP_VERSION;
    options.generation = generation;
    if (PBrowser_ScriptSessionBootstrapBegin(context->session, &options) !=
            PSCRIPT_OK) {
        AppScript_Destroy(context);
        return NULL;
    }
    context->bootstrap_generation = generation;
    context->bootstrap_pending = 1;
    return context;
}

int AppScript_InitializeStep(AppScriptContext *context,
        unsigned long generation)
{
    PBrowserScriptBootstrapInfo info;
    int result;
#ifdef _DEBUG
    char message[256];
#endif

    if (context == NULL || context->session == NULL ||
            !generation || generation != context->bootstrap_generation) return -1;
    if (!context->bootstrap_pending) return context->runtime_bound ?
            AppRuntimeServices_Prepare(&context->runtime_services, context->session) : 1;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.version = PBROWSER_SCRIPT_BOOTSTRAP_VERSION;
    result = PBrowser_ScriptSessionBootstrapStep(context->session,
            generation, &info);
#ifdef _DEBUG
    if (result != PSCRIPT_OK || info.state != PBROWSER_BOOTSTRAP_PENDING ||
            info.last_step_ms >= 250UL) {
        _snprintf(message, sizeof(message) - 1,
                "positron script-bootstrap gen=%lu state=%d stages=%lu "
                "active_ms=%lu last_ms=%lu max_ms=%lu result=%d\r\n",
                generation, info.state, info.completed_stages, info.active_ms,
                info.last_step_ms, info.max_step_ms, result);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
#endif
    if (result != PSCRIPT_OK) return -1;
    if (info.state == PBROWSER_BOOTSTRAP_COMPLETE) {
        context->bootstrap_pending = 0;
        return context->runtime_bound ?
                AppRuntimeServices_Prepare(&context->runtime_services, context->session) : 1;
    }
    return info.state == PBROWSER_BOOTSTRAP_PENDING ? 0 : -1;
}

static int app_script_type_equal(const char *type, int length,
        const char *expected)
{
    int i;
    char left;
    char right;

    if (type == NULL || expected == NULL ||
            (int) strlen(expected) != length) {
        return 0;
    }
    for (i = 0; i < length; i++) {
        left = type[i];
        right = expected[i];
        if (left >= 'A' && left <= 'Z') {
            left = (char) (left + ('a' - 'A'));
        }
        if (left != right) {
            return 0;
        }
    }
    return 1;
}

static int app_script_type_supported(const char *type)
{
    const char *start;
    const char *end;
    int length;

    if (type == NULL) {
        return 1;
    }
    start = type;
    while (*start == ' ' || *start == '\t' || *start == '\r' ||
            *start == '\n') {
        start++;
    }
    end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
            end[-1] == '\r' || end[-1] == '\n')) {
        end--;
    }
    length = (int) (end - start);
    return length == 0 || app_script_type_equal(start, length,
            "text/javascript") || app_script_type_equal(start, length,
            "application/javascript") || app_script_type_equal(start,
            length, "text/ecmascript") || app_script_type_equal(start,
            length, "application/ecmascript");
}

int AppScript_HasRunnableScript(HANDLE document, const char *document_url,
        int allow_external, PCoreResolveUrlFn resolve, void *resolve_pw)
{
    PCoreScriptInfo info;
    const char *data;
    char *type;
    int count;
    int i;
    int result;

    if (document == NULL) {
        return 0;
    }
    count = PCore_GetScriptCount(document);
    if (count <= 0) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        memset(&info, 0, sizeof(info));
        data = NULL;
        result = PCore_GetScript(document, (unsigned int) i, document_url,
                resolve, resolve_pw, &info, NULL, 0, NULL, 0, NULL, 0, &data);
        if (result != 0 || info.source_bytes < 0 || info.type_bytes < 0 ||
                info.data_bytes < 0) {
            continue;
        }
        if (info.kind == 1 && (info.source_bytes <= 0 ||
                info.source_bytes > (int) PSCRIPT_MAX_SOURCE_BYTES)) {
            continue;
        }
        if (info.kind == 2 && (!allow_external || !info.available ||
                info.data_bytes <= 0 ||
                info.data_bytes > (int) PSCRIPT_MAX_SOURCE_BYTES)) {
            continue;
        }
        if (info.kind != 1 && info.kind != 2) {
            continue;
        }
        if (info.type_bytes == 0) {
            return 1;
        }
        type = (char *) malloc((size_t) info.type_bytes + 1U);
        if (type == NULL) {
            return 1;
        }
        result = PCore_GetScript(document, (unsigned int) i, document_url,
                resolve, resolve_pw, &info, NULL, 0, NULL, 0, type,
                info.type_bytes + 1, &data);
        if (result == 0 && app_script_type_supported(type)) {
            free(type);
            return 1;
        }
        free(type);
    }
    return 0;
}

int AppScript_ExecuteStep(AppScriptContext *context, int allow_external,
        PCoreResolveUrlFn resolve, void *resolve_pw)
{
    PCoreScriptInfo info;
    const char *data;
    char *source;
    char *type;
    int count;
    int executed;
    int ignored;
    int errors;
    int i;
    int result;
#ifdef _DEBUG
    char debug_url[APP_SCRIPT_URL_MAX];
    PScriptPerformanceInfo performance;
    char cost_message[256];
#endif

    if (context == NULL || context->document == NULL ||
            context->session == NULL || context->bootstrap_pending) {
        return -1;
    }
    if (context->script_complete) return 1;
    count = PCore_GetScriptCount(context->document);
    if (count < 0) {
        return -1;
    }
    executed = context->script_executed;
    ignored = context->script_ignored;
    errors = context->script_errors;
    for (i = context->script_next; i < count; i++) {
        context->script_next = i + 1;
        memset(&info, 0, sizeof(info));
        data = NULL;
#ifdef _DEBUG
        debug_url[0] = '\0';
#endif
        result = PCore_GetScript(context->document, (unsigned int) i,
                context->document_url, resolve, resolve_pw, &info, NULL, 0,
#ifdef _DEBUG
                debug_url, APP_SCRIPT_URL_MAX,
#else
                NULL, 0,
#endif
                NULL, 0, &data);
        if (result != 0 || info.source_bytes < 0 ||
                info.type_bytes < 0 || info.data_bytes < 0) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, NULL,
                    "inspect-error", result);
#endif
            errors++;
            continue;
        }
        if (info.kind == 2 && (!allow_external || !info.available)) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, NULL,
                    "ignored-unavailable", 0);
#endif
            ignored++;
            continue;
        }
        if (info.kind == 1 && info.source_bytes >
                (int) PSCRIPT_MAX_SOURCE_BYTES) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, NULL,
                    "ignored-size", 0);
#endif
            ignored++;
            continue;
        }
        if (info.kind == 2 && info.data_bytes >
                (int) PSCRIPT_MAX_SOURCE_BYTES) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, NULL,
                    "ignored-size", 0);
#endif
            ignored++;
            continue;
        }
        source = info.kind == 1 ? (char *) malloc(
                (size_t) info.source_bytes + 1U) : NULL;
        type = (char *) malloc((size_t) info.type_bytes + 1U);
        if ((info.kind == 1 && source == NULL) || type == NULL) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, NULL,
                    "allocation-error", -1);
#endif
            free(source);
            free(type);
            errors++;
            continue;
        }
        result = PCore_GetScript(context->document, (unsigned int) i,
                context->document_url, resolve, resolve_pw, &info, source,
                info.source_bytes + 1, NULL, 0, type, info.type_bytes + 1,
                &data);
        if (result != 0) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, type,
                    "metadata-error", result);
#endif
            free(source);
            free(type);
            errors++;
            continue;
        }
        if (!app_script_type_supported(type)) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, type,
                    "ignored-type", 0);
#endif
            ignored++;
        } else if ((info.kind == 1 && source == NULL) ||
                (info.kind == 2 && data == NULL)) {
#ifdef _DEBUG
            app_script_debug_log_script(context, i, &info, debug_url, type,
                    "ignored-empty", 0);
#endif
            ignored++;
        } else {
            result = PBrowser_ScriptSessionSetCurrentScriptIndex(
                    context->session, i);
            if (result != PSCRIPT_OK) {
#ifdef _DEBUG
                app_script_debug_log_script(context, i, &info, debug_url,
                        type, "session-error", result);
#endif
                errors++;
            } else {
                result = PBrowser_ScriptSessionEvaluate(context->session,
                        info.kind == 1 ? source : data,
                        info.kind == 1 ? info.source_bytes : info.data_bytes);
#ifdef _DEBUG
                memset(&performance, 0, sizeof(performance));
                performance.size = sizeof(performance);
                performance.version = PSCRIPT_PERFORMANCE_VERSION;
                if (PScript_GetPerformanceInfo(PBrowser_ScriptSessionRuntime(
                        context->session), &performance) == PSCRIPT_OK &&
                        performance.enabled) {
                    _snprintf(cost_message, sizeof(cost_message) - 1,
                            "positron script-cost gen=%lu index=%d total_ms=%lu "
                            "compile_ms=%lu execute_ms=%lu callback_ms=%lu result=%d\r\n",
                            context->bootstrap_generation, i,
                            performance.last_total_ms, performance.last_compile_ms,
                            performance.last_execute_ms, performance.last_callback_ms,
                            result);
                    cost_message[sizeof(cost_message) - 1] = '\0';
                    AppDebug_Log(cost_message);
                }
#endif
                if (result != PSCRIPT_OK) {
#ifdef _DEBUG
                    app_script_debug_log_script(context, i, &info, debug_url,
                            type, "runtime-error", result);
#endif
                    errors++;
                    if (result == PSCRIPT_ERROR_FATAL) {
                        free(source);
                        free(type);
                        (void) PBrowser_ScriptSessionSetCurrentScriptIndex(
                                context->session, -1);
                        return -1;
                    }
                    /* Isolate per-script timeout/OOM/eval errors: reclaim any
                     * garbage left by the failed script and keep running later
                     * scripts (e.g. jQuery/Bootstrap after an ad/tag failure). */
                    if (PBrowser_ScriptSessionCollectGarbage(
                            context->session) != PSCRIPT_OK) {
                        free(source);
                        free(type);
                        (void) PBrowser_ScriptSessionSetCurrentScriptIndex(
                                context->session, -1);
                        return -1;
                    }
                } else {
#ifdef _DEBUG
                    app_script_debug_log_script(context, i, &info, debug_url,
                            type, "executed", result);
#endif
                    executed++;
                    {
                        unsigned long used = PBrowser_ScriptSessionMemoryUsed(
                                context->session);
                        unsigned long limit = PBrowser_ScriptSessionMemoryLimit(
                                context->session);
                        if (limit > 0 && used >= (limit >> 1)) {
                            if (PBrowser_ScriptSessionCollectGarbage(
                                    context->session) != PSCRIPT_OK) {
                                free(source);
                                free(type);
                                (void) PBrowser_ScriptSessionSetCurrentScriptIndex(
                                        context->session, -1);
                                return -1;
                            }
                        }
                    }
                }
            }
        }
        free(source);
        free(type);
        (void) PBrowser_ScriptSessionSetCurrentScriptIndex(context->session, -1);
        context->script_executed = executed;
        context->script_ignored = ignored;
        context->script_errors = errors;
        /* One complete author program at most. Its temporaries are left to
         * the bounded heap's automatic GC, as in the reference consumer. */
        return 0;
    }
    (void) PBrowser_ScriptSessionSetCurrentScriptIndex(context->session, -1);
    context->script_executed = executed;
    context->script_ignored = ignored;
    context->script_errors = errors;
#ifdef _DEBUG
    app_script_debug_log_summary(context, count, executed, ignored, errors);
#endif
    /* One batch-end collection, on its own host dispatch. */
    if (PBrowser_ScriptSessionCollectGarbage(context->session) != PSCRIPT_OK)
        return -1;
    context->script_complete = 1;
    return 1;
}

int AppScript_Evaluate(AppScriptContext *context, const char *source,
        int source_bytes)
{
    int result;

    if (context == NULL || context->session == NULL || source == NULL ||
            source_bytes <= 0 || source_bytes > (int) PSCRIPT_MAX_SOURCE_BYTES) {
        return PSCRIPT_ERROR_ARGUMENT;
    }
    result = PBrowser_ScriptSessionEvaluate(context->session, source,
            source_bytes);
#ifdef _DEBUG
    if (result != PSCRIPT_OK)
        app_script_debug_log_script(context, -1, NULL, NULL, NULL,
                "evaluate-error", result);
#endif
    return result;
}

void AppScript_Destroy(AppScriptContext *context)
{
    AppScriptEventBinding *binding;
    AppScriptEventBinding *next;

    if (context == NULL) {
        return;
    }
    AppScript_RevokeSettings(context);
    AppScript_RevokeRuntime(context);
    if (context->bootstrap_pending && context->session != NULL) {
        (void) PBrowser_ScriptSessionBootstrapCancel(context->session,
                context->bootstrap_generation);
    }
    AppScript_ClearPendingNavigation(context);
    binding = context->events;
    while (binding != NULL) {
        next = binding->next;
        if (context->document != NULL && binding->core_listener != NULL) {
            PCore_EventListenerRemove(context->document,
                    binding->core_listener);
        }
        free(binding);
        binding = next;
    }
    context->events = NULL;
    if (context->session != NULL) {
        if (context->cookie_registered) {
            (void) PBrowser_ScriptSessionUnregisterCookieCallbacks(
                    context->session);
            context->cookie_registered = 0;
        }
        (void) PBrowser_ScriptSessionResetNativeFileState(context->session);
        (void) PBrowser_ScriptSessionResetNativeFilePickerState(
                context->session);
        PBrowser_ScriptSessionDestroy(context->session);
        context->session = NULL;
    }
    free(context);
}

int AppScript_BeforeUnload(AppScriptContext *context, int *out_prevented)
{
    if (context == NULL || context->session == NULL ||
            out_prevented == NULL) {
        return 1;
    }
    if (context->settings_phase && context->bootstrap_pending) {
        *out_prevented = 0;
        return 0;
    }
    return PBrowser_ScriptSessionDispatchBeforeUnload(context->session,
            out_prevented) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_PageLifecycleComplete(AppScriptContext *context)
{
    if (context == NULL || context->session == NULL) {
        return 0;
    }
    return PBrowser_ScriptSessionDispatchPageLifecycle(context->session,
            "complete") == PSCRIPT_OK ? 0 : 1;
}

int AppScript_PageTeardown(AppScriptContext *context)
{
    if (context == NULL || context->session == NULL) {
        return 0;
    }
    AppScript_RevokeSettings(context);
    AppScript_RevokeRuntime(context);
    if (context->bootstrap_pending) return 0;
    return PBrowser_ScriptSessionDispatchPageTeardown(context->session) ==
            PSCRIPT_OK ? 0 : 1;
}

int AppScript_RunTaskCheckpoint(AppScriptContext *context,
        unsigned long now_ms)
{
    if (context == NULL || context->session == NULL ||
            context->bootstrap_pending || context->settings_phase < 0) {
        return 0;
    }
    if (context->runtime_bound && AppRuntimeServices_Pump(&context->runtime_services)) {
        AppScript_RevokeRuntime(context);
        return 1;
    }
    return PBrowser_ScriptSessionRunTaskCheckpoint(context->session, now_ms,
            now_ms, now_ms + 1UL, 8UL, PBROWSER_SCRIPT_PUMP_ALL) ==
            PSCRIPT_OK ? 0 : 1;
}

void AppScript_BindSettings(AppScriptContext *context, AppSettingsStore *store,
        unsigned long tab_id, unsigned long generation)
{
    if (context == NULL || store == NULL || !context->bootstrap_pending ||
            tab_id == 0 || generation != context->bootstrap_generation) return;
    AppSettingsServices_Init(&context->settings_services);
    context->settings_store = store;
    context->settings_tab_id = tab_id;
    context->settings_generation = generation;
    context->settings_phase = 1;
}

int AppScript_BindRuntime(AppScriptContext *context, AppRuntimeApp *app,
        unsigned long tab_id, unsigned long generation)
{
    if (!AppRuntimeApp_HasServices(app) && AppRuntimeApp_ApiVersion(app) < PRUNTIME_API_VERSION_2) return 0;
    if (AppRuntimeApp_State(app) != APP_RUNTIME_READY &&
            AppRuntimeApp_State(app) != APP_RUNTIME_OPEN) return 1;
    if (context == NULL || !context->bootstrap_pending || context->runtime_bound ||
            generation != context->bootstrap_generation) return 1;
    if (AppRuntimeServices_Begin(&context->runtime_services, app, tab_id, generation)) return 1;
    context->runtime_bound = 1;
    return 0;
}

void AppScript_RevokeRuntime(AppScriptContext *context)
{
    if (context == NULL || !context->runtime_bound) return;
    context->runtime_bound = 0;
    AppRuntimeServices_Revoke(&context->runtime_services);
}

AppRuntimeServices *AppScript_RuntimeServices(AppScriptContext *context)
{
    return context && context->runtime_bound ? &context->runtime_services : NULL;
}

int AppScript_HasActiveRuntimeWork(AppScriptContext *context)
{
    return context != NULL && context->runtime_bound &&
            AppRuntimeServices_HasPendingWork(&context->runtime_services);
}

void AppScript_RevokeSettings(AppScriptContext *context)
{
    if (context == NULL || !context->settings_phase) return;
    (void) AppSettingsServices_Revoke(&context->settings_services);
    context->settings_phase = -1;
    context->settings_store = NULL;
}

void AppScript_SettingsResult(AppScriptContext *context,
        const AppSettingsResult *result)
{
    if (context != NULL && context->settings_phase > 0 &&
            AppSettingsServices_AcceptResult(&context->settings_services,
            result) == APP_SETTINGS_SERVICES_BRIDGE_FAILED)
        AppScript_RevokeSettings(context);
}

int AppScript_SettingsStep(AppScriptContext *context)
{
    int rc;
    unsigned long delivered;

    if (context == NULL || context->settings_phase <= 0) return 0;
    if (context->settings_phase == 1) {
        rc = AppScript_InitializeStep(context, context->settings_generation);
        if (rc == 0) return 0;
        if (rc < 0 || AppSettingsServices_Register(&context->settings_services,
                context->settings_store, context->session,
                APP_SETTINGS_PAGE_EMBEDDED_SETTINGS, context->settings_tab_id,
                context->settings_generation) != APP_SETTINGS_SERVICES_OK)
            goto failed;
        (void) PBrowser_ScriptSessionNotifyResize(context->session,
                (double) context->viewport_width * 96.0 / context->dpi,
                (double) context->viewport_height * 96.0 / context->dpi,
                (double) context->dpi / 96.0);
        context->settings_phase = 2;
        return 0;
    }
    if (context->settings_phase == 2) {
        rc = AppScript_ExecuteStep(context, 0, NULL, NULL);
        if (rc == 0) return 0;
        if (rc < 0 || context->script_errors != 0) goto failed;
        if (AppScript_PageLifecycleComplete(context) != 0) goto failed;
        context->settings_phase = 3;
        return 0;
    }
    delivered = 0;
    if (AppSettingsServices_Pump(&context->settings_services, &delivered) < 0)
        goto failed;
    return 1;
failed:
    AppScript_RevokeSettings(context);
    return -1;
}

int AppScript_SetVisibility(AppScriptContext *context, int hidden)
{
    if (context == NULL || context->session == NULL) {
        return 0;
    }
    return PBrowser_ScriptSessionDispatchVisibility(context->session,
            hidden ? 1 : 0) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_SetFocus(AppScriptContext *context, int focused)
{
    if (context == NULL || context->session == NULL) {
        return 0;
    }
    return PBrowser_ScriptSessionDispatchWindowFocus(context->session,
            focused ? 1 : 0) == PSCRIPT_OK ? 0 : 1;
}

void AppScript_CollectGarbage(AppScriptContext *context)
{
    if (context == NULL || context->session == NULL) {
        return;
    }
    (void) PBrowser_ScriptSessionCollectGarbage(context->session);
}

int AppScript_NotifyScroll(AppScriptContext *context, int scroll_x,
        int scroll_y)
{
    if (context == NULL || context->session == NULL) {
        return 0;
    }
    return PBrowser_ScriptSessionNotifyScroll(context->session, scroll_x,
            scroll_y) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_NotifyElementScroll(AppScriptContext *context,
        const char *element_id, int scroll_x, int scroll_y)
{
    if (context == NULL || context->session == NULL || element_id == NULL ||
            element_id[0] == '\0' || scroll_x < 0 || scroll_y < 0) {
        return 0;
    }
    return PBrowser_ScriptSessionNotifyElementScroll(context->session,
            element_id, scroll_x, scroll_y) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_NotifyResize(AppScriptContext *context, int viewport_width,
        int viewport_height, int dpi)
{
    double css_width;
    double css_height;
    double ratio;

    if (context == NULL || context->session == NULL || viewport_width <= 0 ||
            viewport_height <= 0 || dpi <= 0) {
        return 0;
    }
    if (context->viewport_width == viewport_width &&
            context->viewport_height == viewport_height && context->dpi == dpi)
        return 0;
    css_width = (double) viewport_width * 96.0 / (double) dpi;
    css_height = (double) viewport_height * 96.0 / (double) dpi;
    ratio = (double) dpi / 96.0;
    context->viewport_width = viewport_width;
    context->viewport_height = viewport_height;
    context->dpi = dpi;
    if (context->bootstrap_pending) return 0;
    return PBrowser_ScriptSessionNotifyResize(context->session, css_width,
            css_height, ratio) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchHashNavigation(AppScriptContext *context,
        const char *url, int history_length)
{
    if (context == NULL || context->session == NULL || url == NULL ||
            url[0] == '\0' || history_length < 1) {
        return 1;
    }
    return PBrowser_ScriptSessionDispatchHashNavigation(context->session,
            url, history_length) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchHistoryTraversal(AppScriptContext *context,
        const char *state_json, const char *url)
{
    if (context == NULL || context->session == NULL || state_json == NULL ||
            url == NULL || url[0] == '\0') {
        return 1;
    }
    return PBrowser_ScriptSessionDispatchHistoryTraversal(context->session,
            state_json, url) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_GetScrollRestoration(AppScriptContext *context, int *out_mode)
{
    if (out_mode == NULL) {
        return 1;
    }
    *out_mode = PBROWSER_SCROLL_RESTORATION_AUTO;
    if (context == NULL) {
        return 0;
    }
    return PBrowser_ScriptSessionGetScrollRestoration(context->session,
            out_mode) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_SetDocumentUrl(AppScriptContext *context, const char *url)
{
    if (context == NULL || url == NULL || url[0] == '\0' ||
            strlen(url) >= sizeof(context->document_url)) {
        return 1;
    }
    app_script_copy_text(context->document_url,
            sizeof(context->document_url), url);
    return 0;
}

int AppScript_DispatchKeyEvent(AppScriptContext *context, int x, int y,
        const char *event_type, const char *key, unsigned int key_code,
        unsigned int char_code, int repeat, int shift, int ctrl, int alt,
        int is_composing, int *out_default_allowed)
{
    PBrowserScriptKeyEventInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL ||
            event_type == NULL || event_type[0] == '\0' || key == NULL ||
            key[0] == '\0' || out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = x;
    info.y = y;
    info.event_type = event_type;
    info.key = key;
    info.key_code = key_code;
    info.char_code = char_code;
    info.repeat = repeat ? 1 : 0;
    info.shift = shift ? 1 : 0;
    info.ctrl = ctrl ? 1 : 0;
    info.alt = alt ? 1 : 0;
    info.is_composing = is_composing ? 1 : 0;
    return PBrowser_ScriptSessionDispatchKeyEvent(context->session, &info,
            out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchDocumentKeyEvent(AppScriptContext *context,
        const char *event_type, const char *key, unsigned int key_code,
        unsigned int char_code, int repeat, int shift, int ctrl, int alt,
        int is_composing, int *out_default_allowed)
{
    PBrowserScriptDocumentKeyEventInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL ||
            context->bootstrap_pending ||
            event_type == NULL || event_type[0] == '\0' || key == NULL ||
            key[0] == '\0' || out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.event_type = event_type;
    info.bubbles = 1;
    info.cancelable = strcmp(event_type, "keydown") == 0 ? 1 : 0;
    info.key = key;
    info.key_code = key_code;
    info.char_code = char_code;
    info.repeat = repeat ? 1 : 0;
    info.shift = shift ? 1 : 0;
    info.ctrl = ctrl ? 1 : 0;
    info.alt = alt ? 1 : 0;
    info.is_composing = is_composing ? 1 : 0;
    return PBrowser_ScriptSessionDispatchDocumentKeyEvent(context->session,
            &info, out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchPointerEvent(AppScriptContext *context, int doc_x,
        int doc_y, const char *event_type, int client_x, int client_y,
        int button, unsigned int buttons, int pointer_id,
        const char *pointer_type, int shift, int ctrl, int alt,
        int *out_default_allowed)
{
    PBrowserScriptPointerEventInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL ||
            context->bootstrap_pending ||
            event_type == NULL || event_type[0] == '\0' ||
            pointer_type == NULL || pointer_type[0] == '\0' ||
            out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = doc_x;
    info.y = doc_y;
    info.event_type = event_type;
    info.bubbles = 1;
    info.cancelable = strcmp(event_type, "pointercancel") == 0 ? 0 : 1;
    info.client_x = client_x;
    info.client_y = client_y;
    info.button = button;
    info.buttons = buttons;
    info.pointer_id = pointer_id;
    info.pointer_type = pointer_type;
    info.shift = shift ? 1 : 0;
    info.ctrl = ctrl ? 1 : 0;
    info.alt = alt ? 1 : 0;
    return PBrowser_ScriptSessionDispatchPointerEvent(context->session,
            &info, out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchFocusEvent(AppScriptContext *context, int x, int y,
        const char *event_type, int bubbles, int cancelable)
{
    PBrowserScriptFocusEventInfo info;

    if (context == NULL || context->session == NULL || event_type == NULL ||
            event_type[0] == '\0') {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = x;
    info.y = y;
    info.event_type = event_type;
    info.bubbles = bubbles ? 1 : 0;
    info.cancelable = cancelable ? 1 : 0;
    return PBrowser_ScriptSessionDispatchFocusEvent(context->session, &info)
            == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchClickEvent(AppScriptContext *context, int x, int y,
        int *out_default_allowed)
{
    PBrowserScriptClickEventInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL ||
            out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = x;
    info.y = y;
    info.event_type = "click";
    info.bubbles = 1;
    info.cancelable = 1;
    return PBrowser_ScriptSessionDispatchClickEvent(context->session, &info,
            out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchAnchorClick(AppScriptContext *context, int x, int y,
        const char *href, const char *target, const char *rel,
        int *out_navigated)
{
    PBrowserScriptAnchorClickInfoEx info;

    if (out_navigated != NULL) {
        *out_navigated = 0;
    }
    if (context == NULL || context->session == NULL || href == NULL ||
            href[0] == '\0' || out_navigated == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = x;
    info.y = y;
    info.href = href;
    info.target = target != NULL ? target : "";
    info.rel = rel != NULL ? rel : "";
    return PBrowser_ScriptSessionDispatchAnchorClickEx(context->session,
            &info, out_navigated) == PSCRIPT_OK ? 0 : 1;
}

static int app_script_native_edit_target_push(AppScriptContext *context,
        const char *target_id, char *previous_id, int previous_capacity)
{
    if (context == NULL || previous_id == NULL || previous_capacity <= 0) {
        return 1;
    }
    app_script_copy_text(previous_id, previous_capacity,
            context->native_edit_target_id);
    if (target_id == NULL || target_id[0] == '\0') {
        context->native_edit_target_id[0] = '\0';
        return 0;
    }
    if (app_script_copy_bounded(context->native_edit_target_id,
            sizeof(context->native_edit_target_id), target_id) != 0) {
        return 1;
    }
    return 0;
}

static void app_script_native_edit_target_pop(AppScriptContext *context,
        const char *previous_id)
{
    if (context != NULL && previous_id != NULL) {
        app_script_copy_text(context->native_edit_target_id,
                sizeof(context->native_edit_target_id), previous_id);
    }
}

int AppScript_DispatchNativeEditBeforeInput(AppScriptContext *context,
        unsigned long target_token, const char *target_id, int x, int y,
        const char *input_type, const char *data, int cancelable,
        int is_composing, int *out_default_allowed)
{
    PBrowserScriptNativeEditInputInfo info;
    char previous_id[APP_SCRIPT_URL_MAX];
    int result;

    if (context == NULL || context->session == NULL || target_token == 0 ||
            input_type == NULL || data == NULL ||
            out_default_allowed == NULL ||
            app_script_native_edit_target_push(context, target_id,
            previous_id, sizeof(previous_id)) != 0) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.input_type = input_type;
    info.data = data;
    info.cancelable = cancelable ? 1 : 0;
    info.is_composing = is_composing ? 1 : 0;
    result = PBrowser_ScriptSessionDispatchNativeEditBeforeInput(
            context->session, &info, out_default_allowed) == PSCRIPT_OK ?
            0 : 1;
    app_script_native_edit_target_pop(context, previous_id);
    return result;
}

int AppScript_DispatchNativeEditInput(AppScriptContext *context,
        unsigned long target_token, const char *target_id, int x, int y,
        const char *input_type, const char *data)
{
    PBrowserScriptNativeEditInputInfo info;
    char previous_id[APP_SCRIPT_URL_MAX];
    int result;

    if (context == NULL || context->session == NULL || target_token == 0 ||
            app_script_native_edit_target_push(context, target_id,
            previous_id, sizeof(previous_id)) != 0) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.input_type = input_type;
    info.data = data;
    result = PBrowser_ScriptSessionDispatchNativeEditInput(context->session,
            &info) == PSCRIPT_OK ? 0 : 1;
    app_script_native_edit_target_pop(context, previous_id);
    return result;
}

int AppScript_DispatchNativeEditBlur(AppScriptContext *context,
        unsigned long target_token, int x, int y)
{
    PBrowserScriptNativeEditInputInfo info;

    if (context == NULL || context->session == NULL || target_token == 0) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    return PBrowser_ScriptSessionDispatchNativeEditBlur(context->session,
            &info) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_NotifyNativeContentEditableSelection(AppScriptContext *context,
        const char *element_id, int start, int end, int direction,
        int trusted)
{
    if (context == NULL || context->session == NULL || element_id == NULL ||
            element_id[0] == '\0' || start < 0 || end < start ||
            direction < PBROWSER_SCRIPT_CONTENT_SELECTION_NONE ||
            direction > PBROWSER_SCRIPT_CONTENT_SELECTION_BACKWARD) {
        return 1;
    }
    return PBrowser_ScriptSessionNotifyContentEditableSelection(
            context->session, element_id, start, end, direction,
            trusted ? 1 : 0, NULL) == PSCRIPT_OK ? 0 : 1;
}

void AppScript_ResetNativeEditState(AppScriptContext *context)
{
    if (context != NULL && context->session != NULL) {
        (void) PBrowser_ScriptSessionResetNativeEditState(context->session);
    }
}

int AppScript_DispatchNativeSelectCommit(AppScriptContext *context,
        unsigned long target_token, int x, int y, int multiple,
        int selected_index, int selected_count)
{
    PBrowserScriptNativeSelectCommitInfo info;

    if (context == NULL || context->session == NULL || target_token == 0) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.multiple = multiple ? 1 : 0;
    info.selected_index = selected_index;
    info.selected_count = selected_count;
    return PBrowser_ScriptSessionDispatchNativeSelectCommit(
            context->session, &info) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchNativeSelectInteraction(AppScriptContext *context,
        unsigned long target_token, int x, int y, int multiple,
        int selected_index, int selected_count, int phase,
        int *out_should_commit)
{
    PBrowserScriptNativeSelectInteractionInfo info;

    if (out_should_commit != NULL) {
        *out_should_commit = 0;
    }
    if (context == NULL || context->session == NULL || target_token == 0 ||
            out_should_commit == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.multiple = multiple ? 1 : 0;
    info.selected_index = selected_index;
    info.selected_count = selected_count;
    info.phase = phase;
    return PBrowser_ScriptSessionDispatchNativeSelectInteraction(
            context->session, &info, out_should_commit) == PSCRIPT_OK ?
            0 : 1;
}

int AppScript_DispatchNativeSelectFocus(AppScriptContext *context,
        unsigned long target_token, int x, int y, int focused)
{
    PBrowserScriptNativeSelectFocusInfo info;

    if (context == NULL || context->session == NULL || target_token == 0 ||
            (focused != 0 && focused != 1)) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.focused = focused;
    return PBrowser_ScriptSessionDispatchNativeSelectFocus(
            context->session, &info) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchNativeSelectKey(AppScriptContext *context,
        unsigned long target_token, int x, int y, const char *event_type,
        const char *key, unsigned int key_code, unsigned int char_code,
        int repeat, int shift, int ctrl, int alt, int is_composing,
        int *out_default_allowed)
{
    PBrowserScriptNativeSelectKeyInfo info;
    unsigned int previous_index;
    int default_allowed;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL || target_token == 0 ||
            event_type == NULL || event_type[0] == '\0' || key == NULL ||
            key[0] == '\0' || out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.event_type = event_type;
    info.key = key;
    info.key_code = key_code;
    info.char_code = char_code;
    info.repeat = repeat ? 1 : 0;
    info.shift = shift ? 1 : 0;
    info.ctrl = ctrl ? 1 : 0;
    info.alt = alt ? 1 : 0;
    info.is_composing = is_composing ? 1 : 0;
    default_allowed = 1;
    previous_index = context->native_select_key_index;
    context->native_select_key_index = (unsigned int) (target_token - 1UL);
    if (PBrowser_ScriptSessionDispatchNativeSelectKey(context->session,
            &info, &default_allowed) != PSCRIPT_OK) {
        context->native_select_key_index = previous_index;
        return 1;
    }
    context->native_select_key_index = previous_index;
    *out_default_allowed = default_allowed ? 1 : 0;
    return 0;
}

void AppScript_ResetNativeSelectState(AppScriptContext *context)
{
    if (context != NULL && context->session != NULL) {
        (void) PBrowser_ScriptSessionResetNativeSelectState(context->session);
    }
}

int AppScript_DispatchNativeToggle(AppScriptContext *context,
        unsigned long target_token, int x, int y, int phase, int kind,
        int disabled, int selected_before, int selected_after,
        int *out_default_allowed)
{
    PBrowserScriptNativeToggleInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL || target_token == 0 ||
            out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.phase = phase;
    info.kind = kind;
    info.disabled = disabled ? 1 : 0;
    info.selected_before = selected_before ? 1 : 0;
    info.selected_after = selected_after ? 1 : 0;
    return PBrowser_ScriptSessionDispatchNativeToggle(context->session, &info,
            out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

void AppScript_ResetNativeToggleState(AppScriptContext *context)
{
    if (context != NULL && context->session != NULL) {
        (void) PBrowser_ScriptSessionResetNativeToggleState(context->session);
    }
}

int AppScript_DispatchNativeButton(AppScriptContext *context,
        unsigned long target_token, int x, int y, int phase, int kind,
        int disabled, int validation_valid, int *out_default_allowed)
{
    PBrowserScriptNativeButtonInfo info;
    unsigned long previous_target_token;
    int result;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL || target_token == 0 ||
            out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.phase = phase;
    info.kind = kind;
    info.disabled = disabled ? 1 : 0;
    info.validation_valid = validation_valid ? 1 : 0;
    previous_target_token = context->native_button_target_token;
    context->native_button_target_token = target_token;
    result = PBrowser_ScriptSessionDispatchNativeButton(context->session,
            &info, out_default_allowed) == PSCRIPT_OK ? 0 : 1;
    context->native_button_target_token = previous_target_token;
    return result;
}

int AppScript_DispatchFormEvent(AppScriptContext *context, int x, int y,
        const char *event_type, int *out_default_allowed)
{
    PBrowserScriptFormEventInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 1;
    }
    if (context == NULL || context->session == NULL || event_type == NULL ||
            strcmp(event_type, "submit") != 0 ||
            out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = x;
    info.y = y;
    info.event_type = event_type;
    info.bubbles = 1;
    info.cancelable = 1;
    return PBrowser_ScriptSessionDispatchFormEvent(context->session, &info,
            out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchInvalidEvent(AppScriptContext *context, int x, int y,
        int *out_default_allowed)
{
    PBrowserScriptInvalidEventInfo info;

    if (out_default_allowed != NULL) {
        *out_default_allowed = 0;
    }
    if (context == NULL || context->session == NULL ||
            out_default_allowed == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.x = x;
    info.y = y;
    info.event_type = "invalid";
    info.bubbles = 0;
    info.cancelable = 1;
    return PBrowser_ScriptSessionDispatchInvalidEvent(context->session,
            &info, out_default_allowed) == PSCRIPT_OK ? 0 : 1;
}

void AppScript_ResetNativeButtonState(AppScriptContext *context)
{
    if (context != NULL && context->session != NULL) {
        (void) PBrowser_ScriptSessionResetNativeButtonState(context->session);
    }
}

HANDLE AppScript_Document(AppScriptContext *context)
{
    return context == NULL ? NULL : context->document;
}

HANDLE AppScript_Session(AppScriptContext *context)
{
    return context == NULL ? NULL : context->session;
}

const char *AppScript_DocumentUrl(AppScriptContext *context)
{
    return context == NULL ? NULL : context->document_url;
}

int AppScript_QueueNavigation(AppScriptContext *context,
        const PBrowserScriptNavigationInfo *info)
{
    if (context == NULL || info == NULL || info->size < sizeof(*info) ||
            ((info->url == NULL || info->url[0] == '\0') &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_BACK &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_FORWARD &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_GO) ||
            (info->url != NULL && strlen(info->url) >=
            sizeof(context->pending_navigation.url)) ||
            (info->state_json != NULL && strlen(info->state_json) >=
            sizeof(context->pending_navigation.state_json)) ||
            (info->target != NULL && strlen(info->target) >=
            sizeof(context->pending_navigation.target)) ||
            (info->rel != NULL && strlen(info->rel) >=
            sizeof(context->pending_navigation.rel)) ||
            (info->context_name != NULL && strlen(info->context_name) >=
            sizeof(context->pending_navigation.context_name))) {
        return 1;
    }
    AppScript_ClearPendingNavigation(context);
    memset(&context->pending_navigation, 0,
            sizeof(context->pending_navigation));
    context->pending_navigation.valid = 1;
    context->pending_navigation.kind = info->kind;
    context->pending_navigation.delta = info->delta;
    context->pending_navigation.target_kind = info->target_kind;
    app_script_copy_text(context->pending_navigation.url,
            sizeof(context->pending_navigation.url),
            info->url != NULL ? info->url : "");
    app_script_copy_text(context->pending_navigation.state_json,
            sizeof(context->pending_navigation.state_json),
            info->state_json != NULL ? info->state_json : "null");
    app_script_copy_text(context->pending_navigation.target,
            sizeof(context->pending_navigation.target),
            info->target != NULL ? info->target : "");
    app_script_copy_text(context->pending_navigation.rel,
            sizeof(context->pending_navigation.rel),
            info->rel != NULL ? info->rel : "");
    app_script_copy_text(context->pending_navigation.context_name,
            sizeof(context->pending_navigation.context_name),
            info->context_name != NULL ? info->context_name : "");
    return 0;
}

int AppScript_QueueFormNavigation(AppScriptContext *context,
        AppFormRequest *request)
{
    if (context == NULL || request == NULL || !request->valid) {
        return 1;
    }
    AppScript_ClearPendingNavigation(context);
    context->pending_navigation.valid = 1;
    context->pending_navigation.form_valid = 1;
    memcpy(&context->pending_navigation.form, request, sizeof(*request));
    request->body = NULL;
    request->body_bytes = 0;
    memset(request, 0, sizeof(*request));
    return 0;
}

void AppScript_ClearPendingNavigation(AppScriptContext *context)
{
    if (context != NULL) {
        AppForms_ClearRequest(&context->pending_navigation.form);
        memset(&context->pending_navigation, 0,
                sizeof(context->pending_navigation));
    }
}

int AppScript_TakeNavigation(AppScriptContext *context,
        AppScriptPendingNavigation *out_navigation)
{
    if (context == NULL || out_navigation == NULL) {
        return 1;
    }
    if (!context->pending_navigation.valid) {
        memset(out_navigation, 0, sizeof(*out_navigation));
        return 1;
    }
    memcpy(out_navigation, &context->pending_navigation,
            sizeof(*out_navigation));
    memset(&context->pending_navigation, 0,
            sizeof(context->pending_navigation));
    return 0;
}

int AppScript_HasPendingNavigation(AppScriptContext *context)
{
    return context != NULL && context->pending_navigation.valid;
}

int AppScript_CloseDialog(AppScriptContext *context, const char *dialog_id,
        const char *return_value, int *out_closed)
{
    if (context == NULL || context->session == NULL || dialog_id == NULL ||
            dialog_id[0] == '\0' || out_closed == NULL) {
        return 1;
    }
    return PBrowser_ScriptSessionCloseDialogById(context->session,
            dialog_id, return_value != NULL ? return_value : "", out_closed)
            == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchNativeFileSelection(AppScriptContext *context,
        unsigned long target_token, int x, int y, int phase)
{
    PBrowserScriptNativeFileSelectionInfo info;

    if (context == NULL || context->session == NULL || target_token == 0) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.phase = phase;
    return PBrowser_ScriptSessionDispatchNativeFileSelection(context->session,
            &info) == PSCRIPT_OK ? 0 : 1;
}

int AppScript_DispatchNativeFilePicker(AppScriptContext *context,
        unsigned long target_token, int x, int y, int phase,
        int *out_accepted)
{
    PBrowserScriptNativeFilePickerInfo info;

    if (context == NULL || context->session == NULL || target_token == 0 ||
            out_accepted == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.target_token = target_token;
    info.x = x;
    info.y = y;
    info.phase = phase;
    return PBrowser_ScriptSessionDispatchNativeFilePicker(context->session,
            &info, out_accepted) == PSCRIPT_OK ? 0 : 1;
}

void AppScript_ResetNativeFileState(AppScriptContext *context)
{
    if (context != NULL && context->session != NULL) {
        (void) PBrowser_ScriptSessionResetNativeFileState(context->session);
    }
}

void AppScript_ResetNativeFilePickerState(AppScriptContext *context)
{
    if (context != NULL && context->session != NULL) {
        (void) PBrowser_ScriptSessionResetNativeFilePickerState(
                context->session);
    }
}
