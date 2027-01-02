/*
 * pcore_select.c - CSS selection / computed style for positron_core.
 *
 * Engine layer 2 (after parse): apply a parsed stylesheet to the DOM and read
 * back computed styles via libcss's selection machinery. This file provides:
 *
 *   - a libdom-backed css_select_handler (the ~35 callbacks libcss uses to
 *     interrogate the document tree), and
 *   - PCore_ComputeColor(), the first public probe of the layer.
 *
 * The handler is modelled on NetSurf's content/handlers/css/select.c, but is
 * self-contained: it talks to libdom through core primitives only (no NetSurf
 * "corestring" table, no html-content structures). Selectors that need more
 * machinery than this first cut provides - dynamic pseudo-classes (:visited,
 * ...) - are stubbed to "no match"; :active and :hover are backed by the
 * document interaction state; type / class / id / attribute /
 * static pseudo-classes / descendant / sibling structure all work.
 *
 * C89 only.
 */

#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <limits.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>   /* malloc / free (box geometry) */

#include <dom/dom.h>
#include <dom/core/namednodemap.h>
#include <dom/html/html_button_element.h>
#include <dom/html/html_input_element.h>
#include <dom/html/html_option_element.h>
#include <dom/html/html_options_collection.h>
#include <dom/html/html_select_element.h>
#include <dom/html/html_text_area_element.h>

#include <libcss/libcss.h>
#include <libcss/fpmath.h>
#include <libwapcaplet/libwapcaplet.h>

#include "../netsurf-all-3.11/libdom/bindings/hubbub/parser.h"

#include "positron_core.h"
#include "positron_image.h"
#include "pcore_internal.h"
#include "pcore_css_cache.h"

/* Client data threaded through css_select_style into the handler. */
typedef struct pcore_select_pw {
    lwc_string *universal;   /* interned "*", for node_has_name */
    dom_node *focus_node;     /* borrowed from document interaction state */
    dom_node *active_node;
    dom_node *hover_node;
    /* Borrowed synchronously by libcss; no pointer-valued hint payloads. */
    css_hint pres_hints[12];
    struct {
        lwc_string *key;
        dom_string *val;
    } attr_names[64];
    unsigned int attr_name_count;
} pcore_select_pw;

/* libcss owns the value stored under this key. It must remain attached while
 * descendants are selected because their bloom filters borrow parent data. */
static dom_string *pcore_libcss_node_data_key = NULL;

/* Cached UA default stylesheet and constant DOM attribute/tag strings reused
 * across style passes; released in pcore_select_shutdown(). */
static HANDLE g_pcore_ua_sheet = NULL;
static int g_pcore_ua_colors_valid = 0;
static COLORREF g_pcore_ua_face = 0;
static COLORREF g_pcore_ua_text = 0;
static COLORREF g_pcore_ua_disabled_face = 0;
static COLORREF g_pcore_ua_disabled_text = 0;
static dom_string *g_pcore_str_width = NULL;
static dom_string *g_pcore_str_height = NULL;
static dom_string *g_pcore_str_bgcolor = NULL;
static dom_string *g_pcore_str_align = NULL;
static dom_string *g_pcore_str_valign = NULL;
static dom_string *g_pcore_str_cellspacing = NULL;
static dom_string *g_pcore_str_cellpadding = NULL;
static dom_string *g_pcore_str_href = NULL;
static dom_string *g_pcore_str_style = NULL;
static dom_string *g_pcore_str_style_interned = NULL;
static dom_string *g_pcore_str_link = NULL;
static dom_string *g_pcore_str_rel = NULL;
static dom_string *g_pcore_str_media = NULL;
static dom_string *g_pcore_str_disabled = NULL;

static int pcore_ensure_select_strings(void)
{
    if (g_pcore_str_width == NULL &&
            dom_string_create_interned((const uint8_t *) "width", 5,
                    &g_pcore_str_width) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_height == NULL &&
            dom_string_create_interned((const uint8_t *) "height", 6,
                    &g_pcore_str_height) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_bgcolor == NULL &&
            dom_string_create_interned((const uint8_t *) "bgcolor", 7,
                    &g_pcore_str_bgcolor) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_align == NULL &&
            dom_string_create_interned((const uint8_t *) "align", 5,
                    &g_pcore_str_align) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_valign == NULL &&
            dom_string_create_interned((const uint8_t *) "valign", 6,
                    &g_pcore_str_valign) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_cellspacing == NULL &&
            dom_string_create_interned((const uint8_t *) "cellspacing", 11,
                    &g_pcore_str_cellspacing) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_cellpadding == NULL &&
            dom_string_create_interned((const uint8_t *) "cellpadding", 11,
                    &g_pcore_str_cellpadding) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_href == NULL &&
            dom_string_create_interned((const uint8_t *) "href", 4,
                    &g_pcore_str_href) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_style == NULL &&
            dom_string_create((const uint8_t *) "style", 5,
                    &g_pcore_str_style) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_style_interned == NULL &&
            dom_string_create_interned((const uint8_t *) "style", 5,
                    &g_pcore_str_style_interned) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_link == NULL &&
            dom_string_create((const uint8_t *) "link", 4,
                    &g_pcore_str_link) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_rel == NULL &&
            dom_string_create((const uint8_t *) "rel", 3,
                    &g_pcore_str_rel) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_media == NULL &&
            dom_string_create((const uint8_t *) "media", 5,
                    &g_pcore_str_media) != DOM_NO_ERR) {
        return 1;
    }
    if (g_pcore_str_disabled == NULL &&
            dom_string_create((const uint8_t *) "disabled", 8,
                    &g_pcore_str_disabled) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

/* A device viewport is converted to CSS pixels before selection/layout, while
 * layout_document still receives the original device-pixel extent. The flag
 * is consumed by the next PCore_LayoutDocument call. Legacy PCore_SetViewport
 * callers retain the existing explicit-CSS-pixel behaviour. */
int pcore_device_viewport_pending = 0;

/* Defined by the NetSurf HTML shim and used by widgets outside libcss. */
extern css_fixed nscss_screen_dpi;

typedef struct pcore_interaction_state {
    dom_node *focus_node;
    dom_node *active_node;
    dom_node *hover_node;
} pcore_interaction_state;

static dom_string *pcore_interaction_state_key = NULL;

static int pcore_ensure_interaction_state_key(void)
{
    static const char *name = "__pcore_interaction_state__";

    if (pcore_interaction_state_key != NULL) {
        return 0;
    }
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &pcore_interaction_state_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

static void pcore_interaction_state_handler(dom_node_operation operation,
        dom_string *key, void *data, dom_node *source, dom_node *target)
{
    pcore_interaction_state *state;

    (void) key;
    (void) source;
    (void) target;
    if (operation != DOM_NODE_DELETED || data == NULL) {
        return;
    }
    state = (pcore_interaction_state *) data;
    if (state->focus_node != NULL) {
        dom_node_unref(state->focus_node);
    }
    if (state->active_node != NULL) {
        dom_node_unref(state->active_node);
    }
    if (state->hover_node != NULL) {
        dom_node_unref(state->hover_node);
    }
    free(state);
}

static pcore_interaction_state *pcore_interaction_state_get(
        dom_document *doc, int create)
{
    pcore_interaction_state *state;
    void *data;
    void *old;

    if (doc == NULL || pcore_ensure_interaction_state_key() != 0) {
        return NULL;
    }
    data = NULL;
    if (dom_node_get_user_data((dom_node *) doc,
            pcore_interaction_state_key, &data) != DOM_NO_ERR) {
        return NULL;
    }
    if (data != NULL || !create) {
        return (pcore_interaction_state *) data;
    }
    state = (pcore_interaction_state *) calloc(1, sizeof(*state));
    if (state == NULL) {
        return NULL;
    }
    old = NULL;
    if (dom_node_set_user_data((dom_node *) doc,
            pcore_interaction_state_key, state,
            pcore_interaction_state_handler, &old) != DOM_NO_ERR) {
        free(state);
        return NULL;
    }
    if (old != NULL && old != state) {
        pcore_interaction_state_handler(DOM_NODE_DELETED,
                pcore_interaction_state_key, old,
                (dom_node *) doc, NULL);
    }
    return state;
}

static int pcore_interaction_replace_node(dom_node **slot, dom_node *node)
{
    dom_node *old;

    if (*slot == node) {
        return 0;
    }
    old = *slot;
    *slot = (node != NULL) ? dom_node_ref(node) : NULL;
    if (old != NULL) {
        dom_node_unref(old);
    }
    return 1;
}

int pcore_interaction_set_node(dom_document *doc,
        unsigned int state_flags, dom_node *node)
{
    pcore_interaction_state *state;
    int changed;

    if (doc == NULL || state_flags == 0 ||
            (state_flags & ~(PCORE_INTERACTION_FOCUS |
                    PCORE_INTERACTION_ACTIVE |
                    PCORE_INTERACTION_HOVER)) != 0) {
        return -1;
    }
    state = pcore_interaction_state_get(doc, node != NULL);
    if (state == NULL) {
        return (node == NULL) ? 0 : -1;
    }
    changed = 0;
    if ((state_flags & PCORE_INTERACTION_FOCUS) != 0) {
        changed |= pcore_interaction_replace_node(
                &state->focus_node, node);
    }
    if ((state_flags & PCORE_INTERACTION_ACTIVE) != 0) {
        changed |= pcore_interaction_replace_node(
                &state->active_node, node);
    }
    if ((state_flags & PCORE_INTERACTION_HOVER) != 0) {
        changed |= pcore_interaction_replace_node(
                &state->hover_node, node);
    }
    return changed;
}

void pcore_interaction_snapshot(dom_document *doc,
        dom_node **focus_node, dom_node **active_node,
        dom_node **hover_node)
{
    pcore_interaction_state *state;

    state = pcore_interaction_state_get(doc, 0);
    if (focus_node != NULL) {
        *focus_node = (state != NULL) ? state->focus_node : NULL;
    }
    if (active_node != NULL) {
        *active_node = (state != NULL) ? state->active_node : NULL;
    }
    if (hover_node != NULL) {
        *hover_node = (state != NULL) ? state->hover_node : NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Handler callback forward declarations                               */
/* ------------------------------------------------------------------ */

static css_error node_name(void *pw, void *node, css_qname *qname);
static css_error node_classes(void *pw, void *node,
        lwc_string ***classes, uint32_t *n_classes);
static css_error node_id(void *pw, void *node, lwc_string **id);
static css_error named_ancestor_node(void *pw, void *node,
        const css_qname *qname, void **ancestor);
static css_error named_parent_node(void *pw, void *node,
        const css_qname *qname, void **parent);
static css_error named_sibling_node(void *pw, void *node,
        const css_qname *qname, void **sibling);
static css_error named_generic_sibling_node(void *pw, void *node,
        const css_qname *qname, void **sibling);
static css_error parent_node(void *pw, void *node, void **parent);
static css_error sibling_node(void *pw, void *node, void **sibling);
static css_error node_has_name(void *pw, void *node,
        const css_qname *qname, bool *match);
static css_error node_has_class(void *pw, void *node,
        lwc_string *name, bool *match);
static css_error node_has_id(void *pw, void *node,
        lwc_string *name, bool *match);
static css_error node_has_attribute(void *pw, void *node,
        const css_qname *qname, bool *match);
static css_error node_has_attribute_equal(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match);
static css_error node_has_attribute_dashmatch(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match);
static css_error node_has_attribute_includes(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match);
static css_error node_has_attribute_prefix(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match);
static css_error node_has_attribute_suffix(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match);
static css_error node_has_attribute_substring(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match);
static css_error node_is_root(void *pw, void *node, bool *match);
static css_error node_count_siblings(void *pw, void *node,
        bool same_name, bool after, int32_t *count);
static css_error node_is_empty(void *pw, void *node, bool *match);
static css_error node_is_link(void *pw, void *node, bool *match);
static css_error node_is_visited(void *pw, void *node, bool *match);
static css_error node_is_hover(void *pw, void *node, bool *match);
static css_error node_is_active(void *pw, void *node, bool *match);
static css_error node_is_focus(void *pw, void *node, bool *match);
static css_error node_is_enabled(void *pw, void *node, bool *match);
static css_error node_is_disabled(void *pw, void *node, bool *match);
static css_error node_is_checked(void *pw, void *node, bool *match);
static css_error node_is_target(void *pw, void *node, bool *match);
static css_error node_is_lang(void *pw, void *node,
        lwc_string *lang, bool *match);
static css_error node_presentational_hint(void *pw, void *node,
        uint32_t *nhints, css_hint **hints);
static css_error ua_default_for_property(void *pw, uint32_t property,
        css_hint *hint);
static css_error set_libcss_node_data(void *pw, void *node,
        void *libcss_node_data);
static css_error get_libcss_node_data(void *pw, void *node,
        void **libcss_node_data);
static bool pcore_node_name_matches(void *pw, dom_node *node,
        const css_qname *qname);

/* ------------------------------------------------------------------ */
/* Handler vtable + unit context (positional inits = C89-clean)        */
/* ------------------------------------------------------------------ */

static css_select_handler pcore_select_handler = {
    CSS_SELECT_HANDLER_VERSION_1,
    node_name,
    node_classes,
    node_id,
    named_ancestor_node,
    named_parent_node,
    named_sibling_node,
    named_generic_sibling_node,
    parent_node,
    sibling_node,
    node_has_name,
    node_has_class,
    node_has_id,
    node_has_attribute,
    node_has_attribute_equal,
    node_has_attribute_dashmatch,
    node_has_attribute_includes,
    node_has_attribute_prefix,
    node_has_attribute_suffix,
    node_has_attribute_substring,
    node_is_root,
    node_count_siblings,
    node_is_empty,
    node_is_link,
    node_is_visited,
    node_is_hover,
    node_is_active,
    node_is_focus,
    node_is_enabled,
    node_is_disabled,
    node_is_checked,
    node_is_target,
    node_is_lang,
    node_presentational_hint,
    ua_default_for_property,
    set_libcss_node_data,
    get_libcss_node_data
};

/* Unit-conversion context. Defaults to 800x600 @ 96dpi (constant expressions
 * so this is a valid static initialiser); the app overrides viewport + dpi via
 * PCore_SetViewport so styling/layout adapt to the real device. */
static css_unit_ctx pcore_unit_ctx = {
    800 * (1 << CSS_RADIX_POINT),   /* viewport_width    */
    600 * (1 << CSS_RADIX_POINT),   /* viewport_height   */
    16  * (1 << CSS_RADIX_POINT),   /* font_size_default */
    6   * (1 << CSS_RADIX_POINT),   /* font_size_minimum */
    96  * (1 << CSS_RADIX_POINT),   /* device_dpi        */
    NULL,                            /* root_style        */
    NULL,                            /* pw                */
    NULL                             /* measure           */
};

PCORE_API void PCore_SetViewport(int css_width, int css_height, int dpi)
{
    pcore_device_viewport_pending = 0;
    if (css_width > 0) {
        pcore_unit_ctx.viewport_width = css_width * (1 << CSS_RADIX_POINT);
    }
    if (css_height > 0) {
        pcore_unit_ctx.viewport_height = css_height * (1 << CSS_RADIX_POINT);
    }
    if (dpi > 0) {
        pcore_unit_ctx.device_dpi = dpi * (1 << CSS_RADIX_POINT);
        nscss_screen_dpi = dpi * (1 << CSS_RADIX_POINT);
    }
}

PCORE_API void PCore_SetDeviceViewport(int device_width, int device_height,
        int dpi)
{
    int css_width;
    int css_height;

    if (device_width <= 0 || device_height <= 0) {
        return;
    }
    if (dpi <= 0) {
        dpi = 96;
    }
    css_width = MulDiv(device_width, 96, dpi);
    css_height = MulDiv(device_height, 96, dpi);
    if (css_width < 1) {
        css_width = 1;
    }
    if (css_height < 1) {
        css_height = 1;
    }
    pcore_unit_ctx.viewport_width = css_width * (1 << CSS_RADIX_POINT);
    pcore_unit_ctx.viewport_height = css_height * (1 << CSS_RADIX_POINT);
    pcore_unit_ctx.device_dpi = dpi * (1 << CSS_RADIX_POINT);
    nscss_screen_dpi = dpi * (1 << CSS_RADIX_POINT);
    pcore_device_viewport_pending = 1;
}

/* Internal (pcore_internal.h): the engine's unit-conversion context (viewport +
 * dpi), for feeding NetSurf layout's html_content.unit_len_ctx. */
const css_unit_ctx *pcore_get_unit_ctx(void)
{
    return &pcore_unit_ctx;
}

int pcore_get_device_dpi(void)
{
    int dpi;

    dpi = FIXTOINT(pcore_unit_ctx.device_dpi);
    return (dpi > 0) ? dpi : 96;
}

/* libcss keeps CSS media-query dimensions separate from css_unit_ctx. A zero
 * media width makes every max-width query look mobile and every min-width
 * query fail, even when ordinary vw units use the right viewport. Keep both
 * sources in lockstep before selecting a document. */
static void pcore_init_screen_media(css_media *media)
{
    memset(media, 0, sizeof(*media));
    media->type = CSS_MEDIA_SCREEN;
    media->width = pcore_unit_ctx.viewport_width;
    media->height = pcore_unit_ctx.viewport_height;
    media->orientation = (media->width > media->height) ?
            CSS_MEDIA_ORIENTATION_LANDSCAPE : CSS_MEDIA_ORIENTATION_PORTRAIT;
}

/* ------------------------------------------------------------------ */
/* node name / classes / id                                            */
/* ------------------------------------------------------------------ */

static css_error node_name(void *pw, void *node, css_qname *qname)
{
    dom_node *n = (dom_node *) node;
    dom_string *name;
    dom_exception err;

    (void) pw;

    err = dom_node_get_node_name(n, &name);
    if (err != DOM_NO_ERR) {
        return CSS_NOMEM;
    }

    qname->ns = NULL;

    err = dom_string_intern(name, &qname->name);
    if (err != DOM_NO_ERR) {
        dom_string_unref(name);
        return CSS_NOMEM;
    }

    dom_string_unref(name);
    return CSS_OK;
}

static css_error node_classes(void *pw, void *node,
        lwc_string ***classes, uint32_t *n_classes)
{
    dom_node *n = (dom_node *) node;
    dom_exception err;

    (void) pw;

    *classes = NULL;
    *n_classes = 0;

    err = dom_element_get_classes(n, classes, n_classes);
    if (err != DOM_NO_ERR) {
        return CSS_NOMEM;
    }
    return CSS_OK;
}

static css_error node_id(void *pw, void *node, lwc_string **id)
{
    dom_node *n = (dom_node *) node;
    dom_string *attr;
    dom_exception err;

    (void) pw;

    *id = NULL;

    err = dom_html_element_get_id(n, &attr);
    if (err != DOM_NO_ERR) {
        return CSS_NOMEM;
    }

    if (attr != NULL) {
        err = dom_string_intern(attr, id);
        if (err != DOM_NO_ERR) {
            dom_string_unref(attr);
            return CSS_NOMEM;
        }
        dom_string_unref(attr);
    }

    return CSS_OK;
}

/* ------------------------------------------------------------------ */
/* tree navigation (core primitives; returned nodes are borrowed)      */
/* ------------------------------------------------------------------ */

/* Walk up to the first ancestor element whose name matches qname. */
static css_error named_ancestor_node(void *pw, void *node,
        const css_qname *qname, void **ancestor)
{
    dom_node *n = (dom_node *) node;
    dom_exception err;

    *ancestor = NULL;

    /* take our own ref so the unref dance below is balanced */
    n = dom_node_ref(n);

    while (n != NULL) {
        dom_node *parent;
        dom_node_type type;

        err = dom_node_get_parent_node(n, &parent);
        dom_node_unref(n);
        if (err != DOM_NO_ERR) {
            return CSS_OK;
        }
        n = parent;
        if (n == NULL) {
            break;
        }

        err = dom_node_get_node_type(n, &type);
        if (err != DOM_NO_ERR || type != DOM_ELEMENT_NODE) {
            continue;
        }

        if (pcore_node_name_matches(pw, n, qname)) {
            dom_node_unref(n);   /* return borrowed */
            *ancestor = n;
            return CSS_OK;
        }
    }

    return CSS_OK;
}

static css_error named_parent_node(void *pw, void *node,
        const css_qname *qname, void **parent)
{
    dom_node *n = (dom_node *) node;
    dom_node *p = NULL;
    dom_node_type type;
    dom_exception err;
    bool match;

    *parent = NULL;

    err = dom_node_get_parent_node(n, &p);
    if (err != DOM_NO_ERR || p == NULL) {
        return CSS_OK;
    }

    err = dom_node_get_node_type(p, &type);
    if (err != DOM_NO_ERR || type != DOM_ELEMENT_NODE) {
        dom_node_unref(p);
        return CSS_OK;
    }

    match = pcore_node_name_matches(pw, p, qname);
    dom_node_unref(p);           /* return borrowed */
    if (match) {
        *parent = p;
    }
    return CSS_OK;
}

static css_error pcore_prev_element(dom_node *start, dom_node **out)
{
    dom_node *n;
    dom_node *prev;
    dom_node_type type;
    dom_exception err;

    *out = NULL;
    err = dom_node_get_previous_sibling(start, &n);
    if (err != DOM_NO_ERR) {
        return CSS_OK;
    }

    while (n != NULL) {
        err = dom_node_get_node_type(n, &type);
        if (err != DOM_NO_ERR) {
            dom_node_unref(n);
            return CSS_OK;
        }
        if (type == DOM_ELEMENT_NODE) {
            dom_node_unref(n);       /* return borrowed */
            *out = n;
            return CSS_OK;
        }

        err = dom_node_get_previous_sibling(n, &prev);
        dom_node_unref(n);
        if (err != DOM_NO_ERR) {
            return CSS_OK;
        }
        n = prev;
    }

    return CSS_OK;
}

static bool pcore_node_name_matches(void *pw, dom_node *node,
        const css_qname *qname)
{
    pcore_select_pw *ctx = (pcore_select_pw *) pw;
    dom_string *name;
    dom_node_type type;
    dom_exception err;
    bool match;

    err = dom_node_get_node_type(node, &type);
    if (err != DOM_NO_ERR || type != DOM_ELEMENT_NODE) {
        return false;
    }

    match = false;
    if (lwc_string_isequal(qname->name, ctx->universal, &match) ==
            lwc_error_ok && match) {
        return true;
    }

    err = dom_node_get_node_name(node, &name);
    if (err != DOM_NO_ERR || name == NULL) {
        return false;
    }
    match = dom_string_caseless_lwc_isequal(name, qname->name);
    dom_string_unref(name);
    return match;
}

/* Previous element sibling, optionally requiring a matching name. */
static css_error named_sibling_node(void *pw, void *node,
        const css_qname *qname, void **sibling)
{
    dom_node *prev;

    *sibling = NULL;

    if (pcore_prev_element((dom_node *) node, &prev) != CSS_OK) {
        return CSS_OK;
    }
    if (prev != NULL && pcore_node_name_matches(pw, prev, qname)) {
        *sibling = prev;
    }
    return CSS_OK;
}

static css_error named_generic_sibling_node(void *pw, void *node,
        const css_qname *qname, void **sibling)
{
    dom_node *n;
    dom_node *prev;
    dom_exception err;

    *sibling = NULL;

    err = dom_node_get_previous_sibling((dom_node *) node, &n);
    if (err != DOM_NO_ERR) {
        return CSS_OK;
    }
    while (n != NULL) {
        if (pcore_node_name_matches(pw, n, qname)) {
            dom_node_unref(n);       /* return borrowed */
            *sibling = n;
            return CSS_OK;
        }
        err = dom_node_get_previous_sibling(n, &prev);
        dom_node_unref(n);
        if (err != DOM_NO_ERR) {
            return CSS_OK;
        }
        n = prev;
    }

    return CSS_OK;
}

static css_error parent_node(void *pw, void *node, void **parent)
{
    dom_node *n = (dom_node *) node;
    dom_node *p = NULL;
    dom_node_type type;
    dom_exception err;

    (void) pw;
    *parent = NULL;

    err = dom_node_get_parent_node(n, &p);
    if (err != DOM_NO_ERR || p == NULL) {
        return CSS_OK;
    }

    err = dom_node_get_node_type(p, &type);
    dom_node_unref(p);               /* return borrowed */
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        *parent = p;
    }
    return CSS_OK;
}

static css_error sibling_node(void *pw, void *node, void **sibling)
{
    (void) pw;
    return pcore_prev_element((dom_node *) node, (dom_node **) sibling);
}

/* ------------------------------------------------------------------ */
/* name / class / id matching                                          */
/* ------------------------------------------------------------------ */

static css_error node_has_name(void *pw, void *node,
        const css_qname *qname, bool *match)
{
    pcore_select_pw *ctx = (pcore_select_pw *) pw;
    dom_node *n = (dom_node *) node;
    lwc_error lerr;

    /* "*" matches any element */
    lerr = lwc_string_isequal(qname->name, ctx->universal, match);
    if (lerr == lwc_error_ok && *match == false) {
        dom_string *name;
        dom_exception err;

        err = dom_node_get_node_name(n, &name);
        if (err != DOM_NO_ERR) {
            return CSS_OK;
        }
        /* element names are case-insensitive in HTML */
        *match = dom_string_caseless_lwc_isequal(name, qname->name);
        dom_string_unref(name);
    }

    return CSS_OK;
}

static css_error node_has_class(void *pw, void *node,
        lwc_string *name, bool *match)
{
    dom_node *n = (dom_node *) node;

    (void) pw;

    /* libdom does the class-list parsing + comparison */
    if (dom_element_has_class(n, name, match) != DOM_NO_ERR) {
        *match = false;
    }
    return CSS_OK;
}

static css_error node_has_id(void *pw, void *node,
        lwc_string *name, bool *match)
{
    dom_node *n = (dom_node *) node;
    dom_string *attr;
    dom_exception err;

    (void) pw;
    *match = false;

    err = dom_html_element_get_id(n, &attr);
    if (err != DOM_NO_ERR) {
        return CSS_OK;
    }
    if (attr != NULL) {
        *match = dom_string_lwc_isequal(attr, name);
        dom_string_unref(attr);
    }
    return CSS_OK;
}

/* ------------------------------------------------------------------ */
/* attribute matching                                                  */
/* ------------------------------------------------------------------ */

static void pcore_attr_names_free(pcore_select_pw *ctx)
{
    unsigned int i;
    for (i = 0; i < ctx->attr_name_count; i++) {
        lwc_string_unref(ctx->attr_names[i].key);
        dom_string_unref(ctx->attr_names[i].val);
    }
    ctx->attr_name_count = 0;
}

static css_error pcore_attr_name(void *pw, const css_qname *qname,
        dom_string **name)
{
    dom_exception err;
    pcore_select_pw *ctx = (pcore_select_pw *) pw;
    unsigned int i;

    if (ctx != NULL) {
        for (i = 0; i < ctx->attr_name_count; i++) {
            if (ctx->attr_names[i].key == qname->name) {
                *name = dom_string_ref(ctx->attr_names[i].val);
                return CSS_OK;
            }
        }
    }
    err = dom_string_create_interned(
            (const uint8_t *) lwc_string_data(qname->name),
            lwc_string_length(qname->name), name);
    if (err == DOM_NO_ERR && ctx != NULL && ctx->attr_name_count < 64U) {
        i = ctx->attr_name_count++;
        ctx->attr_names[i].key = lwc_string_ref(qname->name);
        ctx->attr_names[i].val = dom_string_ref(*name);
    }
    return (err == DOM_NO_ERR) ? CSS_OK : CSS_NOMEM;
}

static css_error pcore_get_attr(void *pw, dom_node *node, const css_qname *qname,
        dom_string **value)
{
    dom_string *name;
    dom_exception err;
    css_error ret;

    *value = NULL;
    ret = pcore_attr_name(pw, qname, &name);
    if (ret != CSS_OK) {
        return ret;
    }
    err = dom_element_get_attribute(node, name, value);
    dom_string_unref(name);
    if (err != DOM_NO_ERR) {
        *value = NULL;
    }
    return CSS_OK;
}

static css_error node_has_attribute(void *pw, void *node,
        const css_qname *qname, bool *match)
{
    dom_string *name;
    dom_exception err;

    (void) pw;
    *match = false;
    if (pcore_attr_name(pw, qname, &name) != CSS_OK) {
        return CSS_NOMEM;
    }
    err = dom_element_has_attribute(node, name, match);
    dom_string_unref(name);
    if (err != DOM_NO_ERR) {
        *match = false;
    }
    return CSS_OK;
}

static css_error node_has_attribute_equal(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match)
{
    dom_string *attr;

    (void) pw;
    *match = false;
    if (lwc_string_length(value) == 0) {
        return CSS_OK;
    }
    if (pcore_get_attr(pw, node, qname, &attr) != CSS_OK) {
        return CSS_NOMEM;
    }
    if (attr != NULL) {
        *match = dom_string_caseless_lwc_isequal(attr, value);
        dom_string_unref(attr);
    }
    return CSS_OK;
}

static css_error node_has_attribute_dashmatch(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match)
{
    dom_string *attr;
    const char *data;
    const char *want;
    size_t len;
    size_t vlen;

    (void) pw;
    *match = false;
    vlen = lwc_string_length(value);
    if (vlen == 0) {
        return CSS_OK;
    }
    if (pcore_get_attr(pw, node, qname, &attr) != CSS_OK) {
        return CSS_NOMEM;
    }
    if (attr != NULL) {
        *match = dom_string_caseless_lwc_isequal(attr, value);
        if (!*match) {
            data = dom_string_data(attr);
            len = dom_string_byte_length(attr);
            want = lwc_string_data(value);
            if (len > vlen && data[vlen] == '-' &&
                    strncasecmp(data, want, vlen) == 0) {
                *match = true;
            }
        }
        dom_string_unref(attr);
    }
    return CSS_OK;
}

static css_error node_has_attribute_includes(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match)
{
    dom_string *attr;
    const char *start;
    const char *end;
    const char *p;
    size_t vlen;

    (void) pw;
    *match = false;
    vlen = lwc_string_length(value);
    if (vlen == 0) {
        return CSS_OK;
    }
    if (pcore_get_attr(pw, node, qname, &attr) != CSS_OK) {
        return CSS_NOMEM;
    }
    if (attr != NULL) {
        start = dom_string_data(attr);
        end = start + dom_string_byte_length(attr);
        for (p = start; p <= end; p++) {
            if (*p == ' ' || *p == '\0') {
                if ((size_t) (p - start) == vlen &&
                        strncasecmp(start, lwc_string_data(value),
                                vlen) == 0) {
                    *match = true;
                    break;
                }
                start = p + 1;
            }
        }
        dom_string_unref(attr);
    }
    return CSS_OK;
}

static css_error node_has_attribute_prefix(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match)
{
    dom_string *attr;
    const char *data;
    size_t len;
    size_t vlen;

    (void) pw;
    *match = false;
    vlen = lwc_string_length(value);
    if (vlen == 0) {
        return CSS_OK;
    }
    if (pcore_get_attr(pw, node, qname, &attr) != CSS_OK) {
        return CSS_NOMEM;
    }
    if (attr != NULL) {
        *match = dom_string_caseless_lwc_isequal(attr, value);
        if (!*match) {
            data = dom_string_data(attr);
            len = dom_string_byte_length(attr);
            if (len >= vlen &&
                    strncasecmp(data, lwc_string_data(value), vlen) == 0) {
                *match = true;
            }
        }
        dom_string_unref(attr);
    }
    return CSS_OK;
}

static css_error node_has_attribute_suffix(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match)
{
    dom_string *attr;
    const char *data;
    const char *start;
    size_t len;
    size_t vlen;

    (void) pw;
    *match = false;
    vlen = lwc_string_length(value);
    if (vlen == 0) {
        return CSS_OK;
    }
    if (pcore_get_attr(pw, node, qname, &attr) != CSS_OK) {
        return CSS_NOMEM;
    }
    if (attr != NULL) {
        *match = dom_string_caseless_lwc_isequal(attr, value);
        if (!*match) {
            data = dom_string_data(attr);
            len = dom_string_byte_length(attr);
            if (len >= vlen) {
                start = data + len - vlen;
                if (strncasecmp(start, lwc_string_data(value), vlen) == 0) {
                    *match = true;
                }
            }
        }
        dom_string_unref(attr);
    }
    return CSS_OK;
}

static css_error node_has_attribute_substring(void *pw, void *node,
        const css_qname *qname, lwc_string *value, bool *match)
{
    dom_string *attr;
    const char *start;
    const char *last_start;
    const char *want;
    size_t len;
    size_t vlen;

    (void) pw;
    *match = false;
    vlen = lwc_string_length(value);
    if (vlen == 0) {
        return CSS_OK;
    }
    if (pcore_get_attr(pw, node, qname, &attr) != CSS_OK) {
        return CSS_NOMEM;
    }
    if (attr != NULL) {
        *match = dom_string_caseless_lwc_isequal(attr, value);
        if (!*match) {
            start = dom_string_data(attr);
            len = dom_string_byte_length(attr);
            want = lwc_string_data(value);
            if (len >= vlen) {
                last_start = start + len - vlen;
                while (start <= last_start) {
                    if (strncasecmp(start, want, vlen) == 0) {
                        *match = true;
                        break;
                    }
                    start++;
                }
            }
        }
        dom_string_unref(attr);
    }
    return CSS_OK;
}

/* ------------------------------------------------------------------ */
/* structural pseudo-classes                                           */
/* ------------------------------------------------------------------ */

static css_error node_is_root(void *pw, void *node, bool *match)
{
    dom_node *n = (dom_node *) node;
    dom_node *parent;
    dom_node_type type;
    dom_exception err;

    (void) pw;

    err = dom_node_get_parent_node(n, &parent);
    if (err != DOM_NO_ERR) {
        return CSS_NOMEM;
    }

    if (parent != NULL) {
        err = dom_node_get_node_type(parent, &type);
        dom_node_unref(parent);
        if (err != DOM_NO_ERR) {
            return CSS_NOMEM;
        }
        if (type != DOM_DOCUMENT_NODE) {
            *match = false;
            return CSS_OK;
        }
    }

    *match = true;
    return CSS_OK;
}

static int sibling_counts(dom_node *node, bool same_name, dom_string *name)
{
    dom_node_type type;
    dom_exception err;

    if (node == NULL) {
        return 0;
    }
    err = dom_node_get_node_type(node, &type);
    if (err != DOM_NO_ERR || type != DOM_ELEMENT_NODE) {
        return 0;
    }
    if (same_name) {
        dom_string *nn = NULL;
        int ret = 0;
        err = dom_node_get_node_name(node, &nn);
        if (err == DOM_NO_ERR && nn != NULL) {
            if (dom_string_caseless_isequal(name, nn)) {
                ret = 1;
            }
            dom_string_unref(nn);
        }
        return ret;
    }
    return 1;
}

static css_error node_count_siblings(void *pw, void *node,
        bool same_name, bool after, int32_t *count)
{
    dom_node *n = (dom_node *) node;
    dom_string *name = NULL;
    dom_exception err;
    int32_t cnt = 0;

    (void) pw;

    if (same_name) {
        err = dom_node_get_node_name(n, &name);
        if (err != DOM_NO_ERR || name == NULL) {
            *count = 0;
            return CSS_OK;
        }
    }

    n = dom_node_ref(n);
    for (;;) {
        dom_node *next;

        if (after) {
            err = dom_node_get_next_sibling(n, &next);
        } else {
            err = dom_node_get_previous_sibling(n, &next);
        }
        dom_node_unref(n);
        if (err != DOM_NO_ERR) {
            break;
        }
        n = next;
        if (n == NULL) {
            break;
        }
        cnt += sibling_counts(n, same_name, name);
    }

    if (name != NULL) {
        dom_string_unref(name);
    }

    *count = cnt;
    return CSS_OK;
}

static css_error node_is_empty(void *pw, void *node, bool *match)
{
    dom_node *n = (dom_node *) node;
    dom_node *child;
    dom_exception err;

    (void) pw;
    *match = true;

    err = dom_node_get_first_child(n, &child);
    if (err != DOM_NO_ERR) {
        return CSS_OK;
    }

    while (child != NULL) {
        dom_node_type type;
        dom_node *next;

        err = dom_node_get_node_type(child, &type);
        if (err == DOM_NO_ERR &&
                (type == DOM_ELEMENT_NODE || type == DOM_TEXT_NODE)) {
            *match = false;
            dom_node_unref(child);
            return CSS_OK;
        }

        err = dom_node_get_next_sibling(child, &next);
        dom_node_unref(child);
        if (err != DOM_NO_ERR) {
            return CSS_OK;
        }
        child = next;
    }

    return CSS_OK;
}

/* ------------------------------------------------------------------ */
/* static / dynamic pseudo-classes                                    */
/* ------------------------------------------------------------------ */

static bool pcore_node_name_is(dom_node *node, const char *want)
{
    dom_string *name;
    dom_node_type type;
    dom_exception err;
    size_t want_len;
    bool match;

    err = dom_node_get_node_type(node, &type);
    if (err != DOM_NO_ERR || type != DOM_ELEMENT_NODE) {
        return false;
    }

    err = dom_node_get_node_name(node, &name);
    if (err != DOM_NO_ERR || name == NULL) {
        return false;
    }
    want_len = strlen(want);
    match = (dom_string_byte_length(name) == want_len &&
            strncasecmp(dom_string_data(name), want, want_len) == 0);
    dom_string_unref(name);
    return match;
}

static css_error node_is_link(void *pw, void *node, bool *match)
{
    dom_node *n = (dom_node *) node;
    dom_node_type type;
    dom_string *name;
    const char *data;
    size_t len;
    bool has_attr = false;

    (void) pw;
    *match = false;
    if (pcore_ensure_select_strings() != 0) {
        return CSS_OK;
    }
    if (dom_element_has_attribute(n, g_pcore_str_href, &has_attr) != DOM_NO_ERR ||
            !has_attr) {
        return CSS_OK;
    }
    if (dom_node_get_node_type(n, &type) != DOM_NO_ERR ||
            type != DOM_ELEMENT_NODE) {
        return CSS_OK;
    }
    if (dom_node_get_node_name(n, &name) != DOM_NO_ERR || name == NULL) {
        return CSS_OK;
    }
    data = dom_string_data(name);
    len = dom_string_byte_length(name);
    *match = (len == 1 && (data[0] == 'a' || data[0] == 'A')) ||
            (len == 4 && (strncasecmp(data, "area", 4) == 0 ||
                    strncasecmp(data, "link", 4) == 0));
    dom_string_unref(name);
    return CSS_OK;
}
static css_error node_is_visited(void *pw, void *node, bool *match)
{ (void) pw; (void) node; *match = false; return CSS_OK; }
static css_error node_is_hover(void *pw, void *node, bool *match)
{
    pcore_select_pw *state;

    state = (pcore_select_pw *) pw;
    *match = (state != NULL && state->hover_node == (dom_node *) node);
    return CSS_OK;
}
static css_error node_is_active(void *pw, void *node, bool *match)
{
    pcore_select_pw *state;

    state = (pcore_select_pw *) pw;
    *match = (state != NULL && state->active_node == (dom_node *) node);
    return CSS_OK;
}
static css_error node_is_focus(void *pw, void *node, bool *match)
{
    pcore_select_pw *state;

    state = (pcore_select_pw *) pw;
    *match = (state != NULL && state->focus_node == (dom_node *) node);
    return CSS_OK;
}

static int pcore_node_disabled(dom_node *node, bool *applies,
        bool *disabled)
{
    return pcore_node_effectively_disabled(node, applies, disabled);
}

static css_error node_is_enabled(void *pw, void *node, bool *match)
{
    bool applies;
    bool disabled;

    (void) pw;
    *match = false;
    if (pcore_node_disabled((dom_node *) node, &applies, &disabled) == 0 &&
            applies) {
        *match = !disabled;
    }
    return CSS_OK;
}
static css_error node_is_disabled(void *pw, void *node, bool *match)
{
    bool applies;
    bool disabled;

    (void) pw;
    *match = false;
    if (pcore_node_disabled((dom_node *) node, &applies, &disabled) == 0 &&
            applies) {
        *match = disabled;
    }
    return CSS_OK;
}
static css_error node_is_checked(void *pw, void *node, bool *match)
{
    bool checked;

    (void) pw;
    *match = false;
    checked = false;
    if (pcore_node_name_is((dom_node *) node, "input")) {
        if (dom_html_input_element_get_checked(
                (dom_html_input_element *) node, &checked) == DOM_NO_ERR) {
            *match = checked;
        }
    } else if (pcore_node_name_is((dom_node *) node, "option")) {
        if (dom_html_option_element_get_selected(
                (dom_html_option_element *) node, &checked) == DOM_NO_ERR) {
            *match = checked;
        }
    }
    return CSS_OK;
}
static css_error node_is_target(void *pw, void *node, bool *match)
{ (void) pw; (void) node; *match = false; return CSS_OK; }

static css_error node_is_lang(void *pw, void *node,
        lwc_string *lang, bool *match)
{
    dom_node *n;
    dom_string *attr_name;
    size_t want_len;
    dom_exception err;

    (void) pw;
    *match = false;
    want_len = lwc_string_length(lang);
    if (want_len == 0) {
        return CSS_OK;
    }
    err = dom_string_create_interned((const uint8_t *) "lang", 4,
            &attr_name);
    if (err != DOM_NO_ERR) {
        return CSS_NOMEM;
    }

    n = dom_node_ref((dom_node *) node);
    while (n != NULL) {
        dom_node *parent;
        dom_node_type type;

        err = dom_node_get_node_type(n, &type);
        if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
            dom_string *attr = NULL;
            if (dom_element_get_attribute(n, attr_name, &attr) ==
                    DOM_NO_ERR && attr != NULL) {
                const char *data = dom_string_data(attr);
                size_t len = dom_string_byte_length(attr);
                const char *want = lwc_string_data(lang);
                if ((len == want_len ||
                        (len > want_len && data[want_len] == '-')) &&
                        strncasecmp(data, want, want_len) == 0) {
                    *match = true;
                    dom_string_unref(attr);
                    dom_node_unref(n);
                    break;
                }
                dom_string_unref(attr);
            }
        }

        err = dom_node_get_parent_node(n, &parent);
        dom_node_unref(n);
        if (err != DOM_NO_ERR) {
            break;
        }
        n = parent;
    }

    dom_string_unref(attr_name);
    return CSS_OK;
}

/* ------------------------------------------------------------------ */
/* presentational hints + UA defaults + node data                      */
/* ------------------------------------------------------------------ */

/* HTML dimension rules, not CSS units: an initial non-negative decimal
 * prefix, optional fraction and immediate '%' marker. Thus "80px" and
 * "80em" both mean 80 CSS px, whereas signs and leading '.' are invalid.
 * Bound the source and reject unrepresentable 22:10 values, never wrap/clamp
 * malformed huge attributes into another dimension. This deliberately does
 * not implement the separate modern aspect-ratio property/source algorithm. */
static int pcore_image_dimension(dom_string *attr, css_hint_length *length)
{
    const unsigned char *text;
    size_t size;
    size_t pos;
    unsigned long integer;
    unsigned long fraction;
    unsigned long divisor;
    unsigned long fixed_fraction;
    unsigned long digit;

    size = dom_string_byte_length(attr);
    if (size == 0 || size > 128) { return 0; }
    text = (const unsigned char *) dom_string_data(attr);
    pos = 0;
    while (pos < size && (text[pos] == ' ' || text[pos] == '\t' ||
            text[pos] == '\n' || text[pos] == '\r' || text[pos] == '\f')) { pos++; }
    if (pos == size || text[pos] < '0' || text[pos] > '9') { return 0; }
    integer = 0;
    while (pos < size && text[pos] >= '0' && text[pos] <= '9') {
        digit = text[pos++] - '0';
        if (integer > ((unsigned long) (INT_MAX >> CSS_RADIX_POINT) - digit) / 10) {
            return 0;
        }
        integer = integer * 10 + digit;
    }
    fraction = 0;
    divisor = 1;
    if (pos < size && text[pos] == '.') {
        pos++;
        while (pos < size && text[pos] >= '0' && text[pos] <= '9') {
            if (divisor < 1000000UL) {
                fraction = fraction * 10 + text[pos] - '0';
                divisor *= 10;
            }
            pos++;
        }
    }
    fixed_fraction = (fraction * (1UL << CSS_RADIX_POINT) + divisor / 2) / divisor;
    if (integer * (1UL << CSS_RADIX_POINT) > (unsigned long) INT_MAX - fixed_fraction) {
        return 0;
    }
    length->value = (css_fixed) (integer * (1UL << CSS_RADIX_POINT) + fixed_fraction);
    length->unit = pos < size && text[pos] == '%' ? CSS_UNIT_PCT : CSS_UNIT_PX;
    return 1;
}

static int pcore_hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') { return (int) (c - '0'); }
    if (c >= 'a' && c <= 'f') { return (int) (c - 'a' + 10); }
    if (c >= 'A' && c <= 'F') { return (int) (c - 'A' + 10); }
    return -1;
}

static int pcore_ascii_ci_eq(const unsigned char *a, size_t alen,
        const char *lit)
{
    size_t i;
    for (i = 0; i < alen; i++) {
        unsigned char c = a[i];
        unsigned char d = (unsigned char) lit[i];
        if (d == '\0') { return 0; }
        if (c >= 'A' && c <= 'Z') { c = (unsigned char) (c + ('a' - 'A')); }
        if (c != d) { return 0; }
    }
    return lit[alen] == '\0';
}

/* Parse bounded HTML presentational color (#rgb, #rrggbb, bare 6-hex, or
 * standard HTML4 named color) into libcss AARRGGBB. */
static int pcore_parse_html_color(dom_string *attr, css_color *out_color)
{
    static const struct {
        const char *name;
        uint32_t rgb;
    } k_named_colors[] = {
        { "black",   0x000000UL }, { "silver",  0xc0c0c0UL },
        { "gray",    0x808080UL }, { "grey",    0x808080UL },
        { "white",   0xffffffUL }, { "maroon",  0x800000UL },
        { "red",     0xff0000UL }, { "purple",  0x800080UL },
        { "fuchsia", 0xff00ffUL }, { "green",   0x008000UL },
        { "lime",    0x00ff00UL }, { "olive",   0x808000UL },
        { "yellow",  0xffff00UL }, { "navy",    0x000080UL },
        { "blue",    0x0000ffUL }, { "teal",    0x008080UL },
        { "aqua",    0x00ffffUL }, { "orange",  0xffa500UL }
    };
    const unsigned char *text;
    size_t size;
    size_t start;
    size_t end;
    size_t len;
    size_t i;

    if (attr == NULL || out_color == NULL) { return 0; }
    size = dom_string_byte_length(attr);
    if (size == 0 || size > 64) { return 0; }
    text = (const unsigned char *) dom_string_data(attr);
    start = 0;
    end = size;
    while (start < end && (text[start] == ' ' || text[start] == '\t' ||
            text[start] == '\n' || text[start] == '\r' || text[start] == '\f')) {
        start++;
    }
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
            text[end - 1] == '\n' || text[end - 1] == '\r' || text[end - 1] == '\f')) {
        end--;
    }
    len = end - start;
    if (len == 0) { return 0; }
    for (i = 0; i < sizeof(k_named_colors) / sizeof(k_named_colors[0]); i++) {
        if (pcore_ascii_ci_eq(text + start, len, k_named_colors[i].name)) {
            *out_color = (css_color) (0xff000000UL | k_named_colors[i].rgb);
            return 1;
        }
    }
    if (text[start] == '#') {
        start++;
        len--;
    }
    if (len == 3) {
        int r = pcore_hex_digit(text[start]);
        int g = pcore_hex_digit(text[start + 1]);
        int b = pcore_hex_digit(text[start + 2]);
        if (r >= 0 && g >= 0 && b >= 0) {
            *out_color = (css_color) (0xff000000UL |
                    ((uint32_t) (r * 17) << 16) |
                    ((uint32_t) (g * 17) << 8) |
                    (uint32_t) (b * 17));
            return 1;
        }
    } else if (len == 6) {
        int d[6];
        for (i = 0; i < 6; i++) {
            d[i] = pcore_hex_digit(text[start + i]);
            if (d[i] < 0) { return 0; }
        }
        *out_color = (css_color) (0xff000000UL |
                ((uint32_t) ((d[0] << 4) | d[1]) << 16) |
                ((uint32_t) ((d[2] << 4) | d[3]) << 8) |
                (uint32_t) ((d[4] << 4) | d[5]));
        return 1;
    }
    return 0;
}

static int pcore_parse_nonneg_px(dom_string *attr, css_hint_length *length)
{
    css_hint_length parsed;
    if (!pcore_image_dimension(attr, &parsed) || parsed.unit != CSS_UNIT_PX) {
        return 0;
    }
    *length = parsed;
    return 1;
}

static dom_node *pcore_find_enclosing_table(dom_node *cell_node)
{
    dom_node *cur;
    dom_node *parent;
    int depth;

    cur = cell_node;
    dom_node_ref(cur);
    for (depth = 0; depth < 3; depth++) {
        parent = NULL;
        if (dom_node_get_parent_node(cur, &parent) != DOM_NO_ERR ||
                parent == NULL) {
            dom_node_unref(cur);
            return NULL;
        }
        dom_node_unref(cur);
        if (pcore_node_name_is(parent, "table")) {
            return parent;
        }
        if (!pcore_node_name_is(parent, "tr") &&
                !pcore_node_name_is(parent, "tbody") &&
                !pcore_node_name_is(parent, "thead") &&
                !pcore_node_name_is(parent, "tfoot")) {
            dom_node_unref(parent);
            return NULL;
        }
        cur = parent;
    }
    dom_node_unref(cur);
    return NULL;
}

static css_error node_presentational_hint(void *pw, void *node,
        uint32_t *nhints, css_hint **hints)
{
    pcore_select_pw *state;
    dom_node *n;
    dom_string *attr;
    dom_exception err;
    css_hint *hint;
    int is_img;
    int is_video;
    int is_table;
    int is_cell;
    int is_tr;
    int is_tsection;
    int is_body;
    int is_hr;
    int is_center;
    int allow_dim;
    int allow_bgcolor;
    int allow_text_align;
    int allow_valign;

    *nhints = 0;
    *hints = NULL;
    state = (pcore_select_pw *) pw;
    n = (dom_node *) node;
    if (state == NULL || n == NULL) {
        return CSS_OK;
    }
    is_img = pcore_node_name_is(n, "img");
    is_video = !is_img && pcore_node_name_is(n, "video");
    is_table = !is_img && !is_video && pcore_node_name_is(n, "table");
    is_cell = !is_img && !is_table &&
            (pcore_node_name_is(n, "td") || pcore_node_name_is(n, "th"));
    is_tr = !is_img && !is_table && !is_cell && pcore_node_name_is(n, "tr");
    is_tsection = !is_img && !is_table && !is_cell && !is_tr &&
            (pcore_node_name_is(n, "tbody") ||
             pcore_node_name_is(n, "thead") ||
             pcore_node_name_is(n, "tfoot"));
    is_body = !is_img && !is_table && !is_cell && !is_tr && !is_tsection &&
            pcore_node_name_is(n, "body");
    is_hr = !is_img && !is_table && !is_cell && !is_tr && !is_tsection &&
            !is_body && pcore_node_name_is(n, "hr");
    is_center = !is_img && !is_table && !is_cell && !is_tr && !is_tsection &&
            !is_body && !is_hr && pcore_node_name_is(n, "center");

    allow_dim = is_img || is_video || is_table || is_cell || is_hr;
    allow_bgcolor = is_body || is_table || is_tsection || is_tr || is_cell;
    allow_valign = is_tsection || is_tr || is_cell;
    allow_text_align = is_cell || is_tr || is_tsection ||
            pcore_node_name_is(n, "div") || pcore_node_name_is(n, "p") ||
            pcore_node_name_is(n, "caption") ||
            pcore_node_name_is(n, "h1") || pcore_node_name_is(n, "h2") ||
            pcore_node_name_is(n, "h3") || pcore_node_name_is(n, "h4") ||
            pcore_node_name_is(n, "h5") || pcore_node_name_is(n, "h6");

    if (!allow_dim && !allow_bgcolor && !allow_valign && !allow_text_align &&
            !is_center) {
        return CSS_OK;
    }
    if (pcore_ensure_select_strings() != 0) {
        return CSS_NOMEM;
    }
    memset(state->pres_hints, 0, sizeof(state->pres_hints));

    if (is_center) {
        hint = &state->pres_hints[(*nhints)++];
        hint->prop = CSS_PROP_TEXT_ALIGN;
        hint->status = CSS_TEXT_ALIGN_LIBCSS_CENTER;
    }

    if (allow_dim) {
        dom_string *attr_names[2];
        int index;
        attr_names[0] = g_pcore_str_width;
        attr_names[1] = g_pcore_str_height;
        for (index = 0; index < 2; index++) {
            attr = NULL;
            err = dom_element_get_attribute((dom_element *) n,
                    attr_names[index], &attr);
            if (err != DOM_NO_ERR) {
                if (attr != NULL) { dom_string_unref(attr); }
                return err == DOM_NO_MEM_ERR ? CSS_NOMEM : CSS_INVALID;
            }
            if (attr != NULL && *nhints < 12) {
                hint = &state->pres_hints[*nhints];
                if (pcore_image_dimension(attr, &hint->data.length)) {
                    hint->prop = index == 0 ? CSS_PROP_WIDTH : CSS_PROP_HEIGHT;
                    hint->status = index == 0 ? CSS_WIDTH_SET : CSS_HEIGHT_SET;
                    (*nhints)++;
                }
            }
            if (attr != NULL) { dom_string_unref(attr); }
        }
    }

    if (allow_bgcolor && *nhints < 12) {
        attr = NULL;
        err = dom_element_get_attribute((dom_element *) n,
                g_pcore_str_bgcolor, &attr);
        if (err == DOM_NO_ERR && attr != NULL) {
            css_color bg = 0;
            if (pcore_parse_html_color(attr, &bg)) {
                hint = &state->pres_hints[(*nhints)++];
                hint->prop = CSS_PROP_BACKGROUND_COLOR;
                hint->status = CSS_BACKGROUND_COLOR_COLOR;
                hint->data.color = bg;
            }
        }
        if (attr != NULL) { dom_string_unref(attr); }
    }

    if ((allow_text_align || is_table) && *nhints < 11) {
        attr = NULL;
        err = dom_element_get_attribute((dom_element *) n,
                g_pcore_str_align, &attr);
        if (err == DOM_NO_ERR && attr != NULL) {
            const unsigned char *d = (const unsigned char *) dom_string_data(attr);
            size_t l = dom_string_byte_length(attr);
            while (l > 0 && (*d == ' ' || *d == '\t' || *d == '\r' || *d == '\n')) {
                d++; l--;
            }
            while (l > 0 && (d[l - 1] == ' ' || d[l - 1] == '\t' ||
                    d[l - 1] == '\r' || d[l - 1] == '\n')) {
                l--;
            }
            if (is_table) {
                if (pcore_ascii_ci_eq(d, l, "center") && *nhints + 2 <= 12) {
                    hint = &state->pres_hints[(*nhints)++];
                    hint->prop = CSS_PROP_MARGIN_LEFT;
                    hint->status = CSS_MARGIN_AUTO;
                    hint = &state->pres_hints[(*nhints)++];
                    hint->prop = CSS_PROP_MARGIN_RIGHT;
                    hint->status = CSS_MARGIN_AUTO;
                } else if (pcore_ascii_ci_eq(d, l, "left")) {
                    hint = &state->pres_hints[(*nhints)++];
                    hint->prop = CSS_PROP_FLOAT;
                    hint->status = CSS_FLOAT_LEFT;
                } else if (pcore_ascii_ci_eq(d, l, "right")) {
                    hint = &state->pres_hints[(*nhints)++];
                    hint->prop = CSS_PROP_FLOAT;
                    hint->status = CSS_FLOAT_RIGHT;
                }
            } else {
                uint8_t ta = 0;
                if (pcore_ascii_ci_eq(d, l, "left")) {
                    ta = CSS_TEXT_ALIGN_LEFT;
                } else if (pcore_ascii_ci_eq(d, l, "right")) {
                    ta = CSS_TEXT_ALIGN_RIGHT;
                } else if (pcore_ascii_ci_eq(d, l, "center") ||
                        pcore_ascii_ci_eq(d, l, "middle")) {
                    ta = CSS_TEXT_ALIGN_LIBCSS_CENTER;
                } else if (pcore_ascii_ci_eq(d, l, "justify")) {
                    ta = CSS_TEXT_ALIGN_JUSTIFY;
                }
                if (ta != 0) {
                    hint = &state->pres_hints[(*nhints)++];
                    hint->prop = CSS_PROP_TEXT_ALIGN;
                    hint->status = ta;
                }
            }
        }
        if (attr != NULL) { dom_string_unref(attr); }
    }

    if (allow_valign && *nhints < 12) {
        attr = NULL;
        err = dom_element_get_attribute((dom_element *) n,
                g_pcore_str_valign, &attr);
        if (err == DOM_NO_ERR && attr != NULL) {
            const unsigned char *d = (const unsigned char *) dom_string_data(attr);
            size_t l = dom_string_byte_length(attr);
            uint8_t va = 0;
            while (l > 0 && (*d == ' ' || *d == '\t' || *d == '\r' || *d == '\n')) {
                d++; l--;
            }
            while (l > 0 && (d[l - 1] == ' ' || d[l - 1] == '\t' ||
                    d[l - 1] == '\r' || d[l - 1] == '\n')) {
                l--;
            }
            if (pcore_ascii_ci_eq(d, l, "top")) {
                va = CSS_VERTICAL_ALIGN_TOP;
            } else if (pcore_ascii_ci_eq(d, l, "middle")) {
                va = CSS_VERTICAL_ALIGN_MIDDLE;
            } else if (pcore_ascii_ci_eq(d, l, "bottom")) {
                va = CSS_VERTICAL_ALIGN_BOTTOM;
            } else if (pcore_ascii_ci_eq(d, l, "baseline")) {
                va = CSS_VERTICAL_ALIGN_BASELINE;
            }
            if (va != 0) {
                hint = &state->pres_hints[(*nhints)++];
                hint->prop = CSS_PROP_VERTICAL_ALIGN;
                hint->status = va;
            }
        }
        if (attr != NULL) { dom_string_unref(attr); }
    }

    if (is_table && *nhints < 12) {
        attr = NULL;
        err = dom_element_get_attribute((dom_element *) n,
                g_pcore_str_cellspacing, &attr);
        if (err == DOM_NO_ERR && attr != NULL) {
            css_hint_length sp;
            if (pcore_parse_nonneg_px(attr, &sp)) {
                hint = &state->pres_hints[(*nhints)++];
                hint->prop = CSS_PROP_BORDER_SPACING;
                hint->status = CSS_BORDER_SPACING_SET;
                hint->data.position.h = sp;
                hint->data.position.v = sp;
            }
        }
        if (attr != NULL) { dom_string_unref(attr); }
    }

    if (is_cell && *nhints + 4 <= 12) {
        dom_node *tbl = pcore_find_enclosing_table(n);
        if (tbl != NULL) {
            attr = NULL;
            err = dom_element_get_attribute((dom_element *) tbl,
                    g_pcore_str_cellpadding, &attr);
            if (err == DOM_NO_ERR && attr != NULL) {
                css_hint_length pad;
                if (pcore_parse_nonneg_px(attr, &pad)) {
                    static const uint32_t k_pad_props[4] = {
                        CSS_PROP_PADDING_TOP, CSS_PROP_PADDING_RIGHT,
                        CSS_PROP_PADDING_BOTTOM, CSS_PROP_PADDING_LEFT
                    };
                    int p;
                    for (p = 0; p < 4; p++) {
                        hint = &state->pres_hints[(*nhints)++];
                        hint->prop = k_pad_props[p];
                        hint->status = CSS_PADDING_SET;
                        hint->data.length = pad;
                    }
                }
            }
            if (attr != NULL) { dom_string_unref(attr); }
            dom_node_unref(tbl);
        }
    }

    if (*nhints != 0) { *hints = state->pres_hints; }
    return CSS_OK;
}

static css_error ua_default_for_property(void *pw, uint32_t property,
        css_hint *hint)
{
    (void) pw;

    if (property == CSS_PROP_COLOR) {
        hint->data.color = 0x00000000;
        hint->status = CSS_COLOR_COLOR;
    } else if (property == CSS_PROP_FONT_FAMILY) {
        hint->data.strings = NULL;
        hint->status = CSS_FONT_FAMILY_SANS_SERIF;
    } else if (property == CSS_PROP_QUOTES) {
        hint->data.strings = NULL;
        hint->status = CSS_QUOTES_NONE;
    } else if (property == CSS_PROP_VOICE_FAMILY) {
        hint->data.strings = NULL;
        hint->status = 0;
    } else {
        return CSS_INVALID;
    }

    return CSS_OK;
}

static int pcore_ensure_libcss_node_data_key(void)
{
    if (pcore_libcss_node_data_key != NULL) {
        return 0;
    }
    if (dom_string_create((const uint8_t *) "__pcore_libcss_node_data__", 26,
            &pcore_libcss_node_data_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

static void pcore_libcss_node_data_ud_handler(dom_node_operation operation,
        dom_string *key, void *data, struct dom_node *src,
        struct dom_node *dst)
{
    css_node_data_action action;

    (void) key;
    if (data == NULL) {
        return;
    }

    if (operation == DOM_NODE_CLONED) {
        action = CSS_NODE_CLONED;
    } else if (operation == DOM_NODE_RENAMED) {
        action = CSS_NODE_MODIFIED;
    } else if (operation == DOM_NODE_IMPORTED ||
            operation == DOM_NODE_ADOPTED ||
            operation == DOM_NODE_DELETED) {
        action = CSS_NODE_DELETED;
    } else {
        return;
    }

    (void) css_libcss_node_data_handler(&pcore_select_handler, action,
            NULL, src, dst, data);
}

static css_error set_libcss_node_data(void *pw, void *node,
        void *libcss_node_data)
{
    dom_exception err;
    void *old_data;

    (void) pw;
    if (node == NULL || pcore_ensure_libcss_node_data_key() != 0) {
        return CSS_NOMEM;
    }

    /* A non-NULL replacement should not normally occur in one selection
     * transaction. Handle it defensively so an old cache cannot leak. */
    if (libcss_node_data != NULL &&
            dom_node_get_user_data((dom_node *) node,
                    pcore_libcss_node_data_key, &old_data) == DOM_NO_ERR &&
            old_data != NULL && old_data != libcss_node_data) {
        void *detached = NULL;

        err = dom_node_set_user_data((dom_node *) node,
                pcore_libcss_node_data_key, NULL,
                pcore_libcss_node_data_ud_handler, &detached);
        if (err != DOM_NO_ERR) {
            return CSS_NOMEM;
        }
        if (detached != NULL) {
            (void) css_libcss_node_data_handler(&pcore_select_handler,
                    CSS_NODE_DELETED, NULL, node, NULL, detached);
        }
    }

    old_data = NULL;
    err = dom_node_set_user_data((dom_node *) node,
            pcore_libcss_node_data_key, libcss_node_data,
            pcore_libcss_node_data_ud_handler, &old_data);
    if (err != DOM_NO_ERR) {
        return CSS_NOMEM;
    }
    return CSS_OK;
}

static css_error get_libcss_node_data(void *pw, void *node,
        void **libcss_node_data)
{
    (void) pw;
    if (node == NULL || libcss_node_data == NULL ||
            pcore_ensure_libcss_node_data_key() != 0) {
        return CSS_NOMEM;
    }
    if (dom_node_get_user_data((dom_node *) node,
            pcore_libcss_node_data_key, libcss_node_data) != DOM_NO_ERR) {
        return CSS_NOMEM;
    }
    return CSS_OK;
}

/* A style transaction builds a fresh select context and may use different
 * sheets or media dimensions. Drop the previous transaction's libcss cache
 * before walking the same DOM again, then let this pass retain its own data. */
static int pcore_clear_libcss_node_data_subtree(dom_node *node)
{
    void *data = NULL;
    void *detached = NULL;
    dom_node_type type;
    dom_node *child;

    if (node == NULL || pcore_ensure_libcss_node_data_key() != 0) {
        return 1;
    }
    if (dom_node_get_node_type(node, &type) == DOM_NO_ERR &&
            type != DOM_ELEMENT_NODE && type != DOM_DOCUMENT_NODE &&
            type != DOM_DOCUMENT_FRAGMENT_NODE) {
        return 0;
    }
    if (dom_node_get_user_data(node, pcore_libcss_node_data_key,
            &data) != DOM_NO_ERR) {
        return 1;
    }
    if (data != NULL) {
        if (dom_node_set_user_data(node, pcore_libcss_node_data_key, NULL,
                pcore_libcss_node_data_ud_handler, &detached) != DOM_NO_ERR) {
            return 1;
        }
        if (detached != NULL) {
            (void) css_libcss_node_data_handler(&pcore_select_handler,
                    CSS_NODE_DELETED, NULL, node, NULL, detached);
        }
    }

    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return 1;
    }
    while (child != NULL) {
        dom_node *next;

        if (pcore_clear_libcss_node_data_subtree(child) != 0) {
            dom_node_unref(child);
            return 1;
        }
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* DOM search + public entry point                                     */
/* ------------------------------------------------------------------ */

/* Depth-first search for the first element whose name caselessly equals
 * `want`. Returns an owned ref (caller unrefs) or NULL. `node` is borrowed. */
static dom_node *find_named(dom_node *node, lwc_string *want)
{
    dom_node *child;
    dom_node_type type;
    dom_string *name;
    dom_exception err;
    bool match;

    err = dom_node_get_node_type(node, &type);
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        err = dom_node_get_node_name(node, &name);
        if (err == DOM_NO_ERR && name != NULL) {
            match = dom_string_caseless_lwc_isequal(name, want);
            dom_string_unref(name);
            if (match) {
                return dom_node_ref(node);
            }
        }
    }

    err = dom_node_get_first_child(node, &child);
    if (err != DOM_NO_ERR) {
        return NULL;
    }
    while (child != NULL) {
        dom_node *found;
        dom_node *next;

        found = find_named(child, want);
        if (found != NULL) {
            dom_node_unref(child);
            return found;
        }
        err = dom_node_get_next_sibling(child, &next);
        dom_node_unref(child);
        if (err != DOM_NO_ERR) {
            return NULL;
        }
        child = next;
    }

    return NULL;
}

PCORE_API int PCore_ComputeColor(HANDLE hDoc, HANDLE hSheet,
        const char *tag, unsigned long *out_argb)
{
    dom_document      *doc = (dom_document *) hDoc;
    css_stylesheet    *sheet = (css_stylesheet *) hSheet;
    dom_node          *root = NULL;
    dom_node          *elem = NULL;
    lwc_string        *want = NULL;
    css_select_ctx    *ctx = NULL;
    css_select_results *results = NULL;
    css_media          media;
    pcore_select_pw    pw;
    dom_exception      dexc;
    css_error          cerr;
    css_color          color;
    int                rc = 1;

    if (doc == NULL || sheet == NULL || tag == NULL || out_argb == NULL) {
        return 1;
    }

    memset(&pw, 0, sizeof(pw));
    pcore_interaction_snapshot(doc, &pw.focus_node, &pw.active_node,
            &pw.hover_node);
    if (lwc_intern_string("*", 1, &pw.universal) != lwc_error_ok) {
        return 1;
    }
    if (lwc_intern_string(tag, strlen(tag), &want) != lwc_error_ok) {
        goto cleanup;
    }

    /* locate the target element in the DOM */
    dexc = dom_document_get_document_element(doc, &root);
    if (dexc != DOM_NO_ERR || root == NULL) {
        goto cleanup;
    }
    elem = find_named(root, want);
    if (elem == NULL) {
        goto cleanup;
    }

    /* build a selection context holding the author sheet */
    if (css_select_ctx_create(&ctx) != CSS_OK) {
        goto cleanup;
    }
    if (css_select_ctx_append_sheet(ctx, sheet, CSS_ORIGIN_AUTHOR, NULL)
            != CSS_OK) {
        goto cleanup;
    }

    pcore_init_screen_media(&media);

    cerr = css_select_style(ctx, elem, &pcore_unit_ctx, &media, NULL,
            &pcore_select_handler, &pw, &results);
    if (cerr != CSS_OK || results == NULL) {
        goto cleanup;
    }
    /* The base (non-pseudo) computed style is always produced on success;
     * guard anyway so a surprise NULL surfaces as a clean failure rather
     * than crashing css_computed_color. */
    if (results->styles[CSS_PSEUDO_ELEMENT_NONE] == NULL) {
        goto cleanup;
    }

    (void) css_computed_color(results->styles[CSS_PSEUDO_ELEMENT_NONE],
            &color);
    *out_argb = (unsigned long) color;
    rc = 0;

cleanup:
    if (results != NULL) {
        css_select_results_destroy(results);
    }
    if (ctx != NULL) {
        css_select_ctx_destroy(ctx);
    }
    if (elem != NULL) {
        dom_node_unref(elem);
    }
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (want != NULL) {
        lwc_string_unref(want);
    }
    if (pw.universal != NULL) {
        lwc_string_unref(pw.universal);
    }
    pcore_attr_names_free(&pw);
    return rc;
}

/* ================================================================== */
/* Whole-document styling (milestone A): UA sheet + top-down compose   */
/* ================================================================== */

/* Minimal UA default stylesheet - enough display/box defaults that layout
 * has something sane to work with. Expanded as later milestones need it. */
static const char PCORE_UA_CSS[] =
    "html, body, div, p, h1, h2, h3, h4, h5, h6, ul, ol, dl, dd, dt,"
    " blockquote, pre, form, fieldset, address, hr, center,"
    " header, footer, section, article, nav, aside, main, figure,"
    " figcaption, hgroup, search, legend, noscript"
    " { display: block; }\n"
    "table { display: table; border-collapse: separate; border-spacing: 2px;"
    " text-align: left; }\n"
    "caption { display: table-caption; text-align: center; }\n"
    "colgroup { display: table-column-group; }\n"
    "col { display: table-column; }\n"
    "thead { display: table-header-group; }\n"
    "tbody { display: table-row-group; }\n"
    "tfoot { display: table-footer-group; }\n"
    "tr { display: table-row; }\n"
    "td, th { display: table-cell; vertical-align: inherit; }\n"
    "th { font-weight: bold; }\n"
    "head, title, meta, link, style, script, base, template, source, track { display: none; }\n"
    "video { display: inline-block; width: 300px; height: 150px;"
    " background-color: #10141a; border: 1px solid #444; }\n"
    "audio { display: none; }\n"
    "audio[controls] { display: inline-block; width: 240px; height: 36px;"
    " background-color: #20242c; border: 1px solid #555; }\n"
    "[hidden] { display: none; }\n"
    "details, dialog { display: block; }\n"
    "summary { display: list-item; }\n"
    "details:not([open]) > :not(summary) { display: none; }\n"
    "dialog:not([open]) { display: none; }\n"
    "li { display: list-item; }\n"
    "ul { padding-left: 40px; margin-top: 1.12em; margin-bottom: 1.12em;"
    " list-style-type: disc; }\n"
    "ol { padding-left: 40px; margin-top: 1.12em; margin-bottom: 1.12em;"
    " list-style-type: decimal; }\n"
    "ul ul { list-style-type: circle; }\n"
    "ul ul ul { list-style-type: square; }\n"
    "ol ul, ul ol, ul ul, ol ol { margin-top: 0; margin-bottom: 0; }\n"
    "dd { margin-left: 40px; }\n"
    "blockquote { margin-left: 40px; margin-right: 40px; }\n"
    "hr { border: 1px inset; margin-top: 0.5em; margin-bottom: 0.5em; }\n"
    "b, strong { font-weight: bold; }\n"
    "i, em { font-style: italic; }\n"
    "code, kbd, samp, tt { font-family: monospace; }\n"
    "s, strike, del { text-decoration: line-through; }\n"
    "u, ins { text-decoration: underline; }\n"
    "small { font-size: smaller; }\n"
    "sub { vertical-align: sub; font-size: smaller; }\n"
    "sup { vertical-align: super; font-size: smaller; }\n"
    "a { color: #0000ee; text-decoration: underline; }\n"
    "input[type=hidden] { display: none; }\n"
    "input[type=button], input[type=reset], input[type=submit], button {"
    " background-color:#d9d9d9; color:#000; text-align:center;"
    " border:2px outset #d9d9d9; padding:1px 0.5em; margin:1px;"
    " line-height:1.33; }\n"
    "input[disabled], button[disabled] {"
    " background-color:#ddd; color:#333; }\n"
    "input[type=checkbox], input[type=radio] {"
    " background-color: transparent; border: none; padding: 0 0.1em;"
    " margin-right: 0.2em; }\n"
    "pre { font-family: monospace; white-space: pre; margin-bottom: 1em; }\n"
    "pre[wrap] { white-space: pre-wrap; }\n"
    "body { margin: 8px; }\n"
    "p, blockquote { margin-top: 1em; margin-bottom: 1em; }\n"
    "h1 { font-size: 2em; }\n"
    "h2 { font-size: 1.5em; }\n"
    "h3 { font-size: 1.17em; }\n";

static int pcore_color_luma(COLORREF color)
{
    return (299 * (int) GetRValue(color) +
            587 * (int) GetGValue(color) +
            114 * (int) GetBValue(color)) / 1000;
}

static int pcore_color_luma_diff(COLORREF a, COLORREF b)
{
    int diff;

    diff = pcore_color_luma(a) - pcore_color_luma(b);
    return diff < 0 ? -diff : diff;
}

static void pcore_format_hex_color(COLORREF color, char out[8])
{
    static const char hex[] = "0123456789abcdef";
    unsigned int r;
    unsigned int g;
    unsigned int b;

    r = (unsigned int) GetRValue(color);
    g = (unsigned int) GetGValue(color);
    b = (unsigned int) GetBValue(color);
    out[0] = '#';
    out[1] = hex[(r >> 4) & 0x0fu];
    out[2] = hex[r & 0x0fu];
    out[3] = hex[(g >> 4) & 0x0fu];
    out[4] = hex[g & 0x0fu];
    out[5] = hex[(b >> 4) & 0x0fu];
    out[6] = hex[b & 0x0fu];
    out[7] = '\0';
}

/* Resolve WM6 system button colors for UA-origin default button rules, falling
 * back to classic readable grays whenever an OEM/custom theme lacks contrast. */
static void pcore_resolve_button_theme(COLORREF *out_face, COLORREF *out_text,
        COLORREF *out_disabled_face, COLORREF *out_disabled_text)
{
    COLORREF face;
    COLORREF text;
    COLORREF gray;

    face = GetSysColor(COLOR_BTNFACE);
    text = GetSysColor(COLOR_BTNTEXT);
    if (pcore_color_luma_diff(face, text) < 80) {
        face = RGB(217, 217, 217);
        text = RGB(0, 0, 0);
    }
    gray = GetSysColor(COLOR_GRAYTEXT);
    if (gray == face || pcore_color_luma_diff(face, gray) < 40) {
        gray = pcore_color_luma(face) >= 128 ?
                RGB(102, 102, 102) : RGB(170, 170, 170);
    }
    *out_face = face;
    *out_text = text;
    *out_disabled_face = face;
    *out_disabled_text = gray;
}

static HANDLE pcore_get_ua_sheet(void)
{
    COLORREF face;
    COLORREF text;
    COLORREF disabled_face;
    COLORREF disabled_text;
    char ua_buffer[sizeof(PCORE_UA_CSS) + 512];
    char hex_face[8];
    char hex_text[8];
    char hex_dis_face[8];
    char hex_dis_text[8];
    HANDLE sheet;

    pcore_resolve_button_theme(&face, &text, &disabled_face, &disabled_text);
    if (g_pcore_ua_sheet != NULL && g_pcore_ua_colors_valid &&
            g_pcore_ua_face == face && g_pcore_ua_text == text &&
            g_pcore_ua_disabled_face == disabled_face &&
            g_pcore_ua_disabled_text == disabled_text) {
        return g_pcore_ua_sheet;
    }
    pcore_format_hex_color(face, hex_face);
    pcore_format_hex_color(text, hex_text);
    pcore_format_hex_color(disabled_face, hex_dis_face);
    pcore_format_hex_color(disabled_text, hex_dis_text);
    strcpy(ua_buffer, PCORE_UA_CSS);
    strcat(ua_buffer,
            "input[type=button], input[type=reset], input[type=submit], button {"
            " background-color:");
    strcat(ua_buffer, hex_face);
    strcat(ua_buffer, "; color:");
    strcat(ua_buffer, hex_text);
    strcat(ua_buffer, "; border-color:");
    strcat(ua_buffer, hex_face);
    strcat(ua_buffer, "; }\n"
            "input[type=button]:active, input[type=reset]:active,"
            " input[type=submit]:active, button:active {"
            " border-style:inset; }\n"
            "input[disabled], button[disabled] { background-color:");
    strcat(ua_buffer, hex_dis_face);
    strcat(ua_buffer, "; color:");
    strcat(ua_buffer, hex_dis_text);
    strcat(ua_buffer, "; }\n");
    sheet = PCore_ParseCSS(ua_buffer, 0, "positron:ua-default.css");
    if (sheet == NULL) {
        /* Fallback to static UA CSS if dynamic themed parse fails. */
        if (g_pcore_ua_sheet != NULL) {
            return g_pcore_ua_sheet;
        }
        sheet = PCore_ParseCSS(PCORE_UA_CSS, 0, "positron:ua-default.css");
    }
    if (sheet != NULL) {
        if (g_pcore_ua_sheet != NULL) {
            PCore_FreeStylesheet(g_pcore_ua_sheet);
        }
        g_pcore_ua_sheet = sheet;
        g_pcore_ua_face = face;
        g_pcore_ua_text = text;
        g_pcore_ua_disabled_face = disabled_face;
        g_pcore_ua_disabled_text = disabled_text;
        g_pcore_ua_colors_valid = 1;
    }
    return g_pcore_ua_sheet;
}

void pcore_select_shutdown(void)
{
    pcore_css_cache_shutdown();
    if (g_pcore_ua_sheet != NULL) {
        PCore_FreeStylesheet(g_pcore_ua_sheet);
        g_pcore_ua_sheet = NULL;
    }
    g_pcore_ua_colors_valid = 0;
    if (g_pcore_str_width != NULL) {
        dom_string_unref(g_pcore_str_width);
        g_pcore_str_width = NULL;
    }
    if (g_pcore_str_height != NULL) {
        dom_string_unref(g_pcore_str_height);
        g_pcore_str_height = NULL;
    }
    if (g_pcore_str_bgcolor != NULL) {
        dom_string_unref(g_pcore_str_bgcolor);
        g_pcore_str_bgcolor = NULL;
    }
    if (g_pcore_str_align != NULL) {
        dom_string_unref(g_pcore_str_align);
        g_pcore_str_align = NULL;
    }
    if (g_pcore_str_valign != NULL) {
        dom_string_unref(g_pcore_str_valign);
        g_pcore_str_valign = NULL;
    }
    if (g_pcore_str_cellspacing != NULL) {
        dom_string_unref(g_pcore_str_cellspacing);
        g_pcore_str_cellspacing = NULL;
    }
    if (g_pcore_str_cellpadding != NULL) {
        dom_string_unref(g_pcore_str_cellpadding);
        g_pcore_str_cellpadding = NULL;
    }
    if (g_pcore_str_href != NULL) {
        dom_string_unref(g_pcore_str_href);
        g_pcore_str_href = NULL;
    }
    if (g_pcore_str_style != NULL) {
        dom_string_unref(g_pcore_str_style);
        g_pcore_str_style = NULL;
    }
    if (g_pcore_str_style_interned != NULL) {
        dom_string_unref(g_pcore_str_style_interned);
        g_pcore_str_style_interned = NULL;
    }
    if (g_pcore_str_link != NULL) {
        dom_string_unref(g_pcore_str_link);
        g_pcore_str_link = NULL;
    }
    if (g_pcore_str_rel != NULL) {
        dom_string_unref(g_pcore_str_rel);
        g_pcore_str_rel = NULL;
    }
    if (g_pcore_str_media != NULL) {
        dom_string_unref(g_pcore_str_media);
        g_pcore_str_media = NULL;
    }
    if (g_pcore_str_disabled != NULL) {
        dom_string_unref(g_pcore_str_disabled);
        g_pcore_str_disabled = NULL;
    }
}

/* libdom user-data key under which each element's css_computed_style hangs. */
static dom_string *pcore_style_key = NULL;
static dom_string *pcore_before_style_key = NULL;
static dom_string *pcore_after_style_key = NULL;
static dom_string *pcore_default_style_key = NULL;

static int pcore_ensure_style_key(void)
{
    if (pcore_style_key == NULL &&
            dom_string_create((const uint8_t *) "__pcore_style__", 15,
            &pcore_style_key) != DOM_NO_ERR) {
        return 1;
    }
    if (pcore_before_style_key == NULL &&
            dom_string_create((const uint8_t *) "__pcore_before__", 16,
            &pcore_before_style_key) != DOM_NO_ERR) {
        return 1;
    }
    if (pcore_after_style_key == NULL &&
            dom_string_create((const uint8_t *) "__pcore_after__", 15,
            &pcore_after_style_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

static int pcore_ensure_default_style_key(void)
{
    if (pcore_default_style_key != NULL) {
        return 0;
    }
    if (dom_string_create((const uint8_t *) "__pcore_default_style__", 23,
            &pcore_default_style_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

/* Internal (pcore_internal.h): read back the computed style attached to a node
 * by PCore_StyleDocument. Used by the box-tree builder in pcore_box.c. */
css_computed_style *pcore_node_computed_style(struct dom_node *node)
{
    void *sd = NULL;

    if (pcore_style_key == NULL || node == NULL) {
        return NULL;
    }
    if (dom_node_get_user_data(node, pcore_style_key, &sd) != DOM_NO_ERR) {
        return NULL;
    }
    return (css_computed_style *) sd;
}

css_computed_style *pcore_node_pseudo_style(struct dom_node *node,
        int is_after)
{
    dom_string *key;
    void *sd = NULL;

    key = is_after ? pcore_after_style_key : pcore_before_style_key;
    if (key == NULL || node == NULL) {
        return NULL;
    }
    if (dom_node_get_user_data(node, key, &sd) != DOM_NO_ERR) {
        return NULL;
    }
    return (css_computed_style *) sd;
}

css_computed_style *pcore_document_default_style(struct dom_document *doc)
{
    void *sd = NULL;

    if (pcore_default_style_key == NULL || doc == NULL) {
        return NULL;
    }
    if (dom_node_get_user_data((dom_node *) doc, pcore_default_style_key,
            &sd) != DOM_NO_ERR) {
        return NULL;
    }
    return (css_computed_style *) sd;
}

/* Free the attached computed style when libdom deletes the node (e.g. when the
 * document is destroyed), so the per-node styles do not leak. */
static void pcore_style_ud_handler(dom_node_operation op, dom_string *key,
        void *data, struct dom_node *src, struct dom_node *dst)
{
    (void) key;
    (void) src;
    (void) dst;
    if (op == DOM_NODE_DELETED && data != NULL) {
        css_computed_style_destroy((css_computed_style *) data);
    }
}

#define PCORE_INLINE_CACHE_SLOTS 256
#define PCORE_INLINE_CACHE_MAX 128
#define PCORE_INLINE_CACHE_BYTES_MAX (256U * 1024U)
#define PCORE_INLINE_CACHE_KEY_MAX 2048U

typedef struct pcore_inline_cache_entry {
    char *key;
    unsigned int len;
    unsigned int hash;
    css_stylesheet *sheet;
} pcore_inline_cache_entry;

typedef struct pcore_inline_cache {
    pcore_inline_cache_entry slots[PCORE_INLINE_CACHE_SLOTS];
    unsigned int count;
    unsigned int bytes;
} pcore_inline_cache;

static void pcore_inline_cache_destroy(pcore_inline_cache *cache)
{
    unsigned int i;
    if (cache == NULL) {
        return;
    }
    for (i = 0; i < PCORE_INLINE_CACHE_SLOTS; i++) {
        if (cache->slots[i].sheet != NULL) {
            css_stylesheet_destroy(cache->slots[i].sheet);
            free(cache->slots[i].key);
        }
    }
    free(cache);
}

/* Exact raw-byte keys are valid only in this pass's fixed resolver/vars
 * context. Failure to allocate/cache never changes parsing semantics. */
static css_stylesheet *pcore_inline_cache_parse(pcore_inline_cache *cache,
        const char *data, unsigned int len, const char *document_url,
        PCoreResolveUrlFn resolve, void *resolve_pw,
        const struct pcore_css_doc_vars *doc_vars, int *borrowed)
{
    unsigned int hash = 2166136261U;
    unsigned int i;
    unsigned int slot = 0;
    unsigned int charge;
    pcore_inline_cache_entry *entry = NULL;
    css_stylesheet *sheet;
    css_error done;
    char *key;

    *borrowed = 0;
    if (cache != NULL && len <= PCORE_INLINE_CACHE_KEY_MAX) {
        for (i = 0; i < len; i++) {
            hash = (hash ^ (unsigned char) data[i]) * 16777619U;
        }
        slot = hash & (PCORE_INLINE_CACHE_SLOTS - 1U);
        for (i = 0; i < PCORE_INLINE_CACHE_SLOTS; i++) {
            entry = &cache->slots[slot];
            if (entry->sheet == NULL) {
                break;
            }
            if (entry->hash == hash && entry->len == len &&
                    memcmp(entry->key, data, len) == 0) {
                *borrowed = 1;
                return entry->sheet;
            }
            slot = (slot + 1U) & (PCORE_INLINE_CACHE_SLOTS - 1U);
        }
    }
    sheet = pcore_parse_inline_css_vars(data, len, document_url, resolve,
            resolve_pw, doc_vars, &done);
    if (sheet != NULL && done != CSS_OK) {
        css_stylesheet_destroy(sheet);
        sheet = NULL;
    }
    if (sheet == NULL || entry == NULL || entry->sheet != NULL ||
            cache->count >= PCORE_INLINE_CACHE_MAX) {
        return sheet;
    }
    charge = 513U + 3U * len;
    if (charge > PCORE_INLINE_CACHE_BYTES_MAX - cache->bytes) {
        return sheet;
    }
    key = (char *) malloc((size_t) len + 1U);
    if (key == NULL) {
        return sheet;
    }
    memcpy(key, data, len);
    key[len] = '\0';
    entry->key = key;
    entry->len = len;
    entry->hash = hash;
    entry->sheet = sheet;
    cache->count++;
    cache->bytes += charge;
    *borrowed = 1;
    return sheet;
}

/* Style `node` (an element) and its element descendants top-down, composing
 * each selected style with `parent_style` to resolve inheritance. The computed
 * style is attached to the node via user-data. `node` is borrowed. */
static int pcore_style_subtree(css_select_ctx *ctx, pcore_select_pw *pw,
        const css_media *media, dom_node *node,
        const css_computed_style *parent_style, dom_string *style_name,
        const char *document_url, PCoreResolveUrlFn resolve,
        void *resolve_pw, const struct pcore_css_doc_vars *doc_vars,
        pcore_inline_cache *inline_cache)
{
    css_select_results *results = NULL;
    css_computed_style *node_style = NULL;
    css_stylesheet *inline_style = NULL;
    css_computed_style *base;
    int inline_borrowed = 0;
    dom_string *style_value = NULL;
    dom_node *child;
    void *old = NULL;
    dom_exception dom_err;

    if (style_name != NULL) {
        dom_err = dom_element_get_attribute(node, style_name, &style_value);
        if (dom_err != DOM_NO_ERR) {
            return 1;
        }
    }
    if (style_value != NULL) {
        inline_style = pcore_inline_cache_parse(inline_cache,
                (const char *) dom_string_data(style_value),
                (unsigned int) dom_string_byte_length(style_value),
                document_url, resolve, resolve_pw, doc_vars, &inline_borrowed);
        dom_string_unref(style_value);
        if (inline_style == NULL) {
            return 1;
        }
    }

    if (css_select_style(ctx, node, &pcore_unit_ctx, media, inline_style,
            &pcore_select_handler, pw, &results) != CSS_OK ||
            results == NULL) {
        if (inline_style != NULL && !inline_borrowed) {
            css_stylesheet_destroy(inline_style);
        }
        return 1;
    }
    if (inline_style != NULL && !inline_borrowed) {
        css_stylesheet_destroy(inline_style);
    }

    base = results->styles[CSS_PSEUDO_ELEMENT_NONE];

    if (parent_style != NULL) {
        /* Compose with the parent to fill inherited properties. */
        if (css_computed_style_compose(parent_style, base, &pcore_unit_ctx,
                &node_style) != CSS_OK) {
            css_select_results_destroy(results);
            return 1;
        }
        /* `base` is freed by results_destroy below. */
    } else {
        /* Root element: no parent. Keep the base style and detach it so
         * results_destroy does not free it. */
        node_style = base;
        results->styles[CSS_PSEUDO_ELEMENT_NONE] = NULL;
    }

    {
        int p_idx;
        for (p_idx = 0; p_idx < 2; p_idx++) {
            css_pseudo_element pe = (p_idx == 0) ? CSS_PSEUDO_ELEMENT_BEFORE :
                    CSS_PSEUDO_ELEMENT_AFTER;
            dom_string *pkey = (p_idx == 0) ? pcore_before_style_key :
                    pcore_after_style_key;
            css_computed_style *pbase = results->styles[pe];
            css_computed_style *pstyle = NULL;
            void *pold = NULL;

            if (pbase != NULL && pkey != NULL) {
                const css_computed_content_item *citems = NULL;
                uint8_t ctype = css_computed_content(pbase, &citems);
                if (ctype == CSS_CONTENT_SET) {
                    if (css_computed_style_compose(node_style, pbase,
                            &pcore_unit_ctx, &pstyle) != CSS_OK) {
                        pstyle = NULL;
                    }
                }
            }
            if (pkey != NULL) {
                if (dom_node_set_user_data(node, pkey, pstyle,
                        pcore_style_ud_handler, &pold) != DOM_NO_ERR) {
                    if (pstyle != NULL) {
                        css_computed_style_destroy(pstyle);
                    }
                } else if (pold != NULL && pold != pstyle) {
                    css_computed_style_destroy((css_computed_style *) pold);
                }
            } else if (pstyle != NULL) {
                css_computed_style_destroy(pstyle);
            }
        }
    }

    css_select_results_destroy(results);

    /* Attach to the node (handler frees it on node deletion). Re-styling
     * replaces user-data without invoking that handler, so free the previous
     * computed style here instead of leaking it on every viewport change. */
    if (dom_node_set_user_data(node, pcore_style_key, node_style,
            pcore_style_ud_handler, &old) != DOM_NO_ERR) {
        css_computed_style_destroy(node_style);
        return 1;
    }
    if (old != NULL && old != node_style) {
        css_computed_style_destroy((css_computed_style *) old);
    }

    /* Recurse into element children, passing our computed style as parent. */
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return 1;
    }
    while (child != NULL) {
        dom_node_type type;
        dom_node *next;

        if (dom_node_get_node_type(child, &type) == DOM_NO_ERR &&
                type == DOM_ELEMENT_NODE) {
            if (pcore_style_subtree(ctx, pw, media, child, node_style,
                    style_name, document_url, resolve, resolve_pw,
                    doc_vars, inline_cache) != 0) {
                dom_node_unref(child);
                return 1;
            }
        }

        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

/* External CSS bytes belong to their document. Completed, import-free parsed
 * sheets can also survive a style pass: media, class and interaction selection
 * still run every time. Import trees retain per-pass ownership. */
#define PCORE_STYLESHEET_CACHE_MAX 64
#define PCORE_STYLESHEET_CACHE_ENTRY_MAX (1024 * 1024)
#define PCORE_STYLESHEET_CACHE_BYTES_MAX (3072 * 1024)
#define PCORE_STYLESHEET_PARSED_BYTES_MAX (3072 * 1024)

typedef struct pcore_stylesheet_resource {
    struct pcore_stylesheet_resource *next;
    char *url;
    char *data;
    int len;
    css_stylesheet *parsed;
    size_t parsed_size;
    PCoreResolveUrlFn parsed_resolve;
    void *parsed_pw;
} pcore_stylesheet_resource;

typedef struct pcore_stylesheet_cache {
    pcore_stylesheet_resource *head;
    int count;
    int bytes;
    size_t parsed_bytes;
} pcore_stylesheet_cache;

#define PCORE_STYLESHEET_REFERENCE_MAX 1024
#define PCORE_STYLESHEET_URL_MAX 2048

typedef struct pcore_collect_scratch {
    char reference[PCORE_STYLESHEET_REFERENCE_MAX];
    char url[PCORE_STYLESHEET_URL_MAX];
} pcore_collect_scratch;

static dom_string *pcore_stylesheet_cache_key = NULL;

static int pcore_ensure_stylesheet_cache_key(void)
{
    static const char *name = "__pcore_stylesheet_cache__";

    if (pcore_stylesheet_cache_key != NULL) {
        return 0;
    }
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &pcore_stylesheet_cache_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

static void pcore_stylesheet_cache_free(pcore_stylesheet_cache *cache)
{
    pcore_stylesheet_resource *entry;

    if (cache == NULL) {
        return;
    }
    entry = cache->head;
    while (entry != NULL) {
        pcore_stylesheet_resource *next = entry->next;

        free(entry->url);
        free(entry->data);
        if (entry->parsed != NULL) {
            css_stylesheet_destroy(entry->parsed);
        }
        free(entry);
        entry = next;
    }
    free(cache);
}

static void pcore_stylesheet_cache_ud_handler(dom_node_operation op,
        dom_string *key, void *data, struct dom_node *src,
        struct dom_node *dst)
{
    (void) key;
    (void) src;
    (void) dst;
    if (op == DOM_NODE_DELETED && data != NULL) {
        pcore_stylesheet_cache_free((pcore_stylesheet_cache *) data);
    }
}

static pcore_stylesheet_cache *pcore_stylesheet_cache_get(
        dom_document *doc, int create)
{
    void *data = NULL;
    void *old = NULL;
    pcore_stylesheet_cache *cache;

    if (doc == NULL || pcore_ensure_stylesheet_cache_key() != 0) {
        return NULL;
    }
    if (dom_node_get_user_data((struct dom_node *) doc,
            pcore_stylesheet_cache_key, &data) != DOM_NO_ERR) {
        return NULL;
    }
    if (data != NULL) {
        return (pcore_stylesheet_cache *) data;
    }
    if (!create) {
        return NULL;
    }
    cache = (pcore_stylesheet_cache *) malloc(sizeof(*cache));
    if (cache == NULL) {
        return NULL;
    }
    cache->head = NULL;
    cache->count = 0;
    cache->bytes = 0;
    cache->parsed_bytes = 0;
    if (dom_node_set_user_data((struct dom_node *) doc,
            pcore_stylesheet_cache_key, cache,
            pcore_stylesheet_cache_ud_handler, &old) != DOM_NO_ERR) {
        free(cache);
        return NULL;
    }
    if (old != NULL && old != cache) {
        pcore_stylesheet_cache_free((pcore_stylesheet_cache *) old);
    }
    return cache;
}

static pcore_stylesheet_resource *pcore_stylesheet_cache_find(
        pcore_stylesheet_cache *cache, const char *url)
{
    pcore_stylesheet_resource *entry;

    if (cache == NULL || url == NULL) {
        return NULL;
    }
    for (entry = cache->head; entry != NULL; entry = entry->next) {
        if (strcmp(entry->url, url) == 0) {
            return entry;
        }
    }
    return NULL;
}

static int pcore_stylesheet_cache_store(pcore_stylesheet_cache *cache,
        const char *url, const char *data, int len)
{
    pcore_stylesheet_resource *entry;
    size_t url_len;

    if (cache == NULL || url == NULL || data == NULL || len < 0 ||
            cache->count >= PCORE_STYLESHEET_CACHE_MAX ||
            len > PCORE_STYLESHEET_CACHE_ENTRY_MAX ||
            cache->bytes > PCORE_STYLESHEET_CACHE_BYTES_MAX - len) {
        return 1;
    }
    entry = (pcore_stylesheet_resource *) malloc(sizeof(*entry));
    if (entry == NULL) {
        return 1;
    }
    entry->next = NULL;
    entry->url = NULL;
    entry->data = NULL;
    entry->len = 0;
    entry->parsed = NULL;
    entry->parsed_size = 0;
    entry->parsed_resolve = NULL;
    entry->parsed_pw = NULL;
    url_len = strlen(url);
    entry->url = (char *) malloc(url_len + 1);
    entry->data = (char *) malloc(len ? (size_t) len : 1);
    if (entry->url == NULL || entry->data == NULL) {
        free(entry->url);
        free(entry->data);
        free(entry);
        return 1;
    }
    memcpy(entry->url, url, url_len + 1);
    if (len) memcpy(entry->data, data, (size_t) len);
    else entry->data[0] = '\0';
    entry->len = len;
    entry->next = cache->head;
    cache->head = entry;
    cache->count++;
    cache->bytes += len;
    return 0;
}

/* Shared state for the resource-collection DFS below. */
typedef struct pcore_collect_ctx {
    css_select_ctx *ctx;
    HANDLE         *sheets;     /* parsed sheet handles, freed by caller */
    unsigned char  *borrowed;   /* document/global sheets are not freed */
    pcore_css_cache_entry **global_entries; /* borrowed global cache entries */
    int            *n;
    int             max;
    PCoreFetchFn    fetch;      /* embedder fetch for external <link> CSS */
    PCoreFreeFn     freefn;
    PCoreResolveUrlFn resolve;
    void           *pw;
    const char     *document_url;
    const char     *url_stack[16];
    pcore_stylesheet_cache *cache; /* per-document external CSS bytes */
    pcore_collect_scratch *scratch; /* one buffer set, not one per DFS frame */
    struct pcore_css_doc_vars *doc_vars; /* document-wide :root/html vars */
    dom_string     *style_name; /* interned "style" */
    dom_string     *link_name;  /* interned "link"  */
    dom_string     *rel_name;   /* interned "rel"   */
    dom_string     *href_name;  /* interned "href"  */
    dom_string     *media_name; /* interned "media" */
    dom_string     *disabled_name; /* interned "disabled" */
} pcore_collect_ctx;

#define PCORE_IMPORT_DEPTH_MAX 16

static int pcore_resolve_css_url(pcore_collect_ctx *cc, const char *base,
        const char *reference, char *out, int capacity)
{
    size_t len;

    if (cc->resolve != NULL && base != NULL &&
            cc->resolve(cc->pw, base, reference, out, capacity) == 0 &&
            out[0] != '\0') {
        return 0;
    }
    len = strlen(reference);
    if (len >= (size_t) capacity) {
        return 1;
    }
    memcpy(out, reference, len + 1);
    return 0;
}

/* Return cached bytes when possible. A successful uncached body is copied to
 * the document cache; when the cache budget is exhausted, `owned` keeps the
 * embedder buffer alive until the caller finishes parsing it. */
static int pcore_get_stylesheet_bytes(pcore_collect_ctx *cc, const char *url,
        const char **out_data, int *out_len, char **owned)
{
    pcore_stylesheet_resource *cached;
    char *data;
    int len;

    *out_data = NULL;
    *out_len = 0;
    *owned = NULL;
    cached = pcore_stylesheet_cache_find(cc->cache, url);
    if (cached != NULL) {
        *out_data = cached->data;
        *out_len = cached->len;
        return 0;
    }
    if (cc->fetch == NULL) {
        return 1;
    }
    data = NULL;
    len = 0;
    if (cc->fetch(cc->pw, url, &data, &len) != 0 || data == NULL ||
            len < 0) {
        if (data != NULL && cc->freefn != NULL) {
            cc->freefn(cc->pw, data);
        }
        return 1;
    }
    if (pcore_stylesheet_cache_store(cc->cache, url, data, len) == 0) {
        cached = pcore_stylesheet_cache_find(cc->cache, url);
        if (cc->freefn != NULL) {
            cc->freefn(cc->pw, data);
        }
        if (cached == NULL) {
            return 1;
        }
        *out_data = cached->data;
        *out_len = cached->len;
    } else {
        *out_data = data;
        *out_len = len;
        *owned = data;
    }
    return 0;
}

static css_stylesheet *pcore_record_css_sheet(pcore_collect_ctx *cc,
        const char *data, int len, const char *url, css_error *done,
        int cache_allowed)
{
    css_stylesheet *sheet;
    pcore_stylesheet_resource *entry;
    pcore_css_cache_entry *global_entry;
    pcore_css_resolve_recorder recorder;
    pcore_css_cache_hash hash;
    size_t parsed_size;
    int slot;

    hash.valid = 0;
    if (*cc->n >= cc->max || data == NULL || len < 0) {
        return NULL;
    }
    if (cache_allowed && cc->doc_vars != NULL &&
            pcore_css_doc_vars_has_other_source(cc->doc_vars, url) &&
            pcore_css_has_var_call(data, (unsigned int) len)) {
        cache_allowed = 0;
    }
    entry = cache_allowed ?
            pcore_stylesheet_cache_find(cc->cache, url) : NULL;
    if (entry != NULL && (entry->len != len ||
            (entry->data != data &&
            memcmp(entry->data, data, (size_t) len) != 0))) {
        entry = NULL;
    }
    if (entry != NULL && entry->parsed != NULL &&
            entry->parsed_resolve == cc->resolve &&
            (cc->resolve == NULL || entry->parsed_pw == cc->pw)) {
        slot = (*cc->n)++;
        cc->sheets[slot] = (HANDLE) entry->parsed;
        cc->borrowed[slot] = 1;
        if (cc->global_entries != NULL) {
            cc->global_entries[slot] = NULL;
        }
        *done = CSS_OK;
        return entry->parsed;
    }
    if (cache_allowed && len > 0 && cc->global_entries != NULL) {
        global_entry = NULL;
        sheet = pcore_css_cache_lookup(url, data, len, cc->resolve, cc->pw,
                &global_entry, &hash);
        if (sheet != NULL) {
            slot = (*cc->n)++;
            cc->sheets[slot] = (HANDLE) sheet;
            cc->borrowed[slot] = 1;
            cc->global_entries[slot] = global_entry;
            *done = CSS_OK;
            return sheet;
        }
    }
    pcore_css_resolve_recorder_init(&recorder);
    /* The parser's legacy zero-length shorthand uses strlen. Do not inspect
     * any callback byte when the explicitly fetched length is zero. */
    sheet = pcore_parse_css_recorded_vars(len ? data : "", (unsigned int) len,
            url, cc->resolve, cc->pw,
            (cache_allowed && len > 0 && cc->global_entries != NULL) ?
            &recorder : NULL,
            cache_allowed ? NULL : cc->doc_vars, done);
    if (sheet != NULL) {
        int stored_global = 0;

        slot = (*cc->n)++;
        cc->sheets[slot] = (HANDLE) sheet;
        cc->borrowed[slot] = 0;
        if (cc->global_entries != NULL) {
            cc->global_entries[slot] = NULL;
        }
        parsed_size = 0;
        if (*done == CSS_OK && cache_allowed && len > 0 &&
                cc->global_entries != NULL && !recorder.overflow &&
                css_stylesheet_size(sheet, &parsed_size) == CSS_OK) {
            global_entry = NULL;
            if (pcore_css_cache_store(url, data, len, sheet, parsed_size,
                    &recorder, &global_entry, &hash) == 0) {
                cc->borrowed[slot] = 1;
                cc->global_entries[slot] = global_entry;
                stored_global = 1;
            }
        }
        /* A new resolver parses once before replacing the old cache. The
         * collect context has one resolver identity, so the old sheet cannot
         * have been borrowed earlier in this pass when identities differ. */
        if (!stored_global && *done == CSS_OK && entry != NULL &&
                (parsed_size > 0 ||
                css_stylesheet_size(sheet, &parsed_size) == CSS_OK) &&
                parsed_size <= PCORE_STYLESHEET_PARSED_BYTES_MAX &&
                cc->cache->parsed_bytes - entry->parsed_size <=
                PCORE_STYLESHEET_PARSED_BYTES_MAX - parsed_size) {
            if (entry->parsed != NULL) {
                css_stylesheet_destroy(entry->parsed);
                cc->cache->parsed_bytes -= entry->parsed_size;
            }
            entry->parsed = sheet;
            entry->parsed_size = parsed_size;
            entry->parsed_resolve = cc->resolve;
            entry->parsed_pw = cc->pw;
            cc->cache->parsed_bytes += parsed_size;
            cc->borrowed[slot] = 1;
        }
    }
    pcore_css_resolve_recorder_free(&recorder);
    return sheet;
}

static css_stylesheet *pcore_empty_import(pcore_collect_ctx *cc,
        const char *url)
{
    static const char empty_css[] = "";
    css_error done = CSS_INVALID;
    css_stylesheet *sheet;

    sheet = pcore_record_css_sheet(cc, empty_css, 0, url, &done, 0);
    return (done == CSS_OK) ? sheet : NULL;
}

static css_stylesheet *pcore_parse_css_tree(pcore_collect_ctx *cc,
        const char *data, int len, const char *url, int depth)
{
    css_stylesheet *sheet;
    css_stylesheet *child;
    css_error done;
    css_error err;
    lwc_string *pending;
    const char *import_data;
    char *owned;
    int import_len;
    int cycle;
    int i;

    sheet = pcore_record_css_sheet(cc, data, len, url, &done, depth == 0);
    if (sheet == NULL || done == CSS_OK) {
        return sheet;
    }
    if (done != CSS_IMPORTS_PENDING) {
        return NULL;
    }
    cc->url_stack[depth] = url;
    while (css_stylesheet_next_pending_import(sheet, &pending) == CSS_OK) {
        const char *import_url;

        import_url = lwc_string_data(pending);
        child = NULL;
        cycle = depth + 1 >= PCORE_IMPORT_DEPTH_MAX;
        for (i = 0; !cycle && i <= depth; i++) {
            if (cc->url_stack[i] != NULL &&
                    strcmp(cc->url_stack[i], import_url) == 0) {
                cycle = 1;
            }
        }
        if (!cycle && pcore_get_stylesheet_bytes(cc, import_url,
                &import_data, &import_len, &owned) == 0) {
            child = pcore_parse_css_tree(cc, import_data, import_len,
                    import_url, depth + 1);
            if (owned != NULL && cc->freefn != NULL) {
                cc->freefn(cc->pw, owned);
            }
        }
        if (child == NULL) {
            child = pcore_empty_import(cc, import_url);
        }
        if (child == NULL) {
            lwc_string_unref(pending);
            cc->url_stack[depth] = NULL;
            return NULL;
        }
        err = css_stylesheet_register_import(sheet, child);
        lwc_string_unref(pending);
        if (err != CSS_OK) {
            cc->url_stack[depth] = NULL;
            return NULL;
        }
    }
    cc->url_stack[depth] = NULL;
    return sheet;
}

/* The HTML rel attribute is an ASCII-whitespace separated token list, not a
 * single case-sensitive string. Keep stylesheet selection conservative:
 * recognize the implemented stylesheet token, but leave alternate sheets
 * disabled until an explicit alternate-sheet selection policy exists. */
static int pcore_rel_has_token(dom_string *rel, const char *token)
{
    const char *data;
    size_t length;
    size_t start;
    size_t end;
    size_t token_length;
    size_t i;

    if (rel == NULL || token == NULL) {
        return 0;
    }
    data = dom_string_data(rel);
    length = dom_string_byte_length(rel);
    token_length = strlen(token);
    start = 0;
    while (start < length) {
        while (start < length && (data[start] == ' ' || data[start] == '\t' ||
                data[start] == '\r' || data[start] == '\n' ||
                data[start] == '\f')) {
            start++;
        }
        end = start;
        while (end < length && data[end] != ' ' && data[end] != '\t' &&
                data[end] != '\r' && data[end] != '\n' && data[end] != '\f') {
            end++;
        }
        if (end - start == token_length) {
            for (i = 0; i < token_length; i++) {
                char actual = data[start + i];
                char expected = token[i];

                if (actual >= 'A' && actual <= 'Z') {
                    actual = (char) (actual + ('a' - 'A'));
                }
                if (expected >= 'A' && expected <= 'Z') {
                    expected = (char) (expected + ('a' - 'A'));
                }
                if (actual != expected) {
                    break;
                }
            }
            if (i == token_length) {
                return 1;
            }
        }
        start = end;
    }
    return 0;
}

/* Collect document-wide :root/html custom properties before parsing any
 * author sheet so earlier stylesheets (e.g. /application.css before
 * /system-system.css or <head><style> before <body><style>) can expand
 * var(--...) across stylesheet boundaries. Reads only inline <style> text
 * and already-cached external bytes (never triggers extra fetch calls). */
static int pcore_import_media_is_dark_or_contrast(const char *css,
        unsigned int start, unsigned int end)
{
    unsigned int i;

    for (i = start; i + 4U <= end; i++) {
        char c0 = css[i];
        if (c0 >= 'A' && c0 <= 'Z') { c0 = (char) (c0 + ('a' - 'A')); }
        if (c0 == 'd' && i + 4U <= end) {
            char c1 = css[i + 1U];
            char c2 = css[i + 2U];
            char c3 = css[i + 3U];
            if (c1 >= 'A' && c1 <= 'Z') { c1 = (char) (c1 + ('a' - 'A')); }
            if (c2 >= 'A' && c2 <= 'Z') { c2 = (char) (c2 + ('a' - 'A')); }
            if (c3 >= 'A' && c3 <= 'Z') { c3 = (char) (c3 + ('a' - 'A')); }
            if (c1 == 'a' && c2 == 'r' && c3 == 'k') {
                return 1;
            }
        } else if (c0 == 'c' && i + 8U <= end) {
            static const char k_contrast[] = "contrast";
            unsigned int k;
            int match = 1;
            for (k = 0; k < 8U; k++) {
                char ch = css[i + k];
                if (ch >= 'A' && ch <= 'Z') { ch = (char) (ch + ('a' - 'A')); }
                if (ch != k_contrast[k]) { match = 0; break; }
            }
            if (match) {
                return 1;
            }
        }
    }
    return 0;
}

static void pcore_collect_cached_css_vars(pcore_collect_ctx *cc,
        const char *data, unsigned int len, const char *base_url,
        const char *source_url, int depth)
{
    unsigned int i = 0;

    if (cc == NULL || cc->doc_vars == NULL || data == NULL || len == 0) {
        return;
    }
    /* Follow top-level unconditional cached @import rules (e.g. Lobsters
     * system-system.css -> light-normal.css) before collecting own vars. */
    if (depth < 4 && cc->cache != NULL && cc->scratch != NULL) {
        while (i < len) {
            while (i < len && (data[i] == ' ' || data[i] == '\t' ||
                    data[i] == '\r' || data[i] == '\n' || data[i] == '\f')) {
                i++;
            }
            if (i + 1U < len && data[i] == '/' && data[i + 1U] == '*') {
                i += 2U;
                while (i + 1U < len &&
                        !(data[i] == '*' && data[i + 1U] == '/')) {
                    i++;
                }
                if (i + 1U < len) { i += 2U; }
                continue;
            }
            if (i >= len || data[i] != '@') {
                break;
            }
            if (i + 7U < len &&
                    (data[i + 1U] == 'i' || data[i + 1U] == 'I') &&
                    (data[i + 2U] == 'm' || data[i + 2U] == 'M') &&
                    (data[i + 3U] == 'p' || data[i + 3U] == 'P') &&
                    (data[i + 4U] == 'o' || data[i + 4U] == 'O') &&
                    (data[i + 5U] == 'r' || data[i + 5U] == 'R') &&
                    (data[i + 6U] == 't' || data[i + 6U] == 'T')) {
                unsigned int p = i + 7U;
                unsigned int stmt_end;
                unsigned int ref_start = 0;
                unsigned int ref_end = 0;
                unsigned int media_start = 0;
                char q = 0;

                while (p < len && (data[p] == ' ' || data[p] == '\t' ||
                        data[p] == '\r' || data[p] == '\n')) {
                    p++;
                }
                if (p + 4U < len &&
                        (data[p] == 'u' || data[p] == 'U') &&
                        (data[p + 1U] == 'r' || data[p + 1U] == 'R') &&
                        (data[p + 2U] == 'l' || data[p + 2U] == 'L') &&
                        data[p + 3U] == '(') {
                    p += 4U;
                    while (p < len && (data[p] == ' ' || data[p] == '\t')) {
                        p++;
                    }
                    if (p < len && (data[p] == '"' || data[p] == '\'')) {
                        q = data[p++];
                        ref_start = p;
                        while (p < len && data[p] != q) { p++; }
                        ref_end = p;
                        if (p < len) { p++; }
                    } else {
                        ref_start = p;
                        while (p < len && data[p] != ')' &&
                                data[p] != ' ' && data[p] != '\t') {
                            p++;
                        }
                        ref_end = p;
                    }
                    while (p < len && data[p] != ')') { p++; }
                    if (p < len) { p++; }
                } else if (p < len && (data[p] == '"' || data[p] == '\'')) {
                    q = data[p++];
                    ref_start = p;
                    while (p < len && data[p] != q) { p++; }
                    ref_end = p;
                    if (p < len) { p++; }
                }
                media_start = p;
                stmt_end = p;
                while (stmt_end < len && data[stmt_end] != ';' &&
                        data[stmt_end] != '{') {
                    stmt_end++;
                }
                if (ref_end > ref_start &&
                        !pcore_import_media_is_dark_or_contrast(data,
                                media_start, stmt_end)) {
                    unsigned int rl = ref_end - ref_start;
                    char ref_buf[512];
                    char url_buf[1024];
                    if (rl < sizeof(ref_buf)) {
                        memcpy(ref_buf, data + ref_start, rl);
                        ref_buf[rl] = '\0';
                        if (pcore_resolve_css_url(cc, base_url, ref_buf,
                                url_buf, (int) sizeof(url_buf)) == 0) {
                            pcore_stylesheet_resource *imp =
                                    pcore_stylesheet_cache_find(cc->cache,
                                            url_buf);
                            if (imp != NULL && imp->data != NULL &&
                                    imp->len > 0) {
                                pcore_collect_cached_css_vars(cc, imp->data,
                                        (unsigned int) imp->len, url_buf,
                                        url_buf, depth + 1);
                            }
                        }
                    }
                }
                i = (stmt_end < len && data[stmt_end] == ';') ?
                        stmt_end + 1U : stmt_end;
                continue;
            }
            /* Skip other prelude at-rules like @charset / @namespace */
            while (i < len && data[i] != ';' && data[i] != '{') { i++; }
            if (i < len && data[i] == ';') {
                i++;
                continue;
            }
            break;
        }
    }
    pcore_css_doc_vars_collect(cc->doc_vars, data, len, source_url);
}

static void pcore_collect_doc_vars(pcore_collect_ctx *cc, dom_node *node)
{
    dom_node *child;
    dom_node_type type;
    dom_string *name;
    dom_exception err;

    if (cc == NULL || cc->doc_vars == NULL || node == NULL) {
        return;
    }
    err = dom_node_get_node_type(node, &type);
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        bool is_style = false;
        bool is_link = false;

        err = dom_node_get_node_name(node, &name);
        if (err == DOM_NO_ERR && name != NULL) {
            is_style = dom_string_caseless_isequal(name, cc->style_name);
            if (!is_style && cc->link_name != NULL) {
                is_link = dom_string_caseless_isequal(name, cc->link_name);
            }
            dom_string_unref(name);
        }
        if (is_style) {
            dom_string *css = NULL;
            if (dom_node_get_text_content(node, &css) == DOM_NO_ERR &&
                    css != NULL) {
                pcore_collect_cached_css_vars(cc, dom_string_data(css),
                        (unsigned int) dom_string_byte_length(css),
                        (cc->document_url != NULL) ? cc->document_url :
                        "positron:inline-style", NULL, 0);
                dom_string_unref(css);
            }
            return;
        }
        if (is_link && cc->cache != NULL && cc->scratch != NULL) {
            dom_string *rel = NULL;
            dom_string *href = NULL;
            bool is_sheet = false;
            bool is_disabled = false;

            if (cc->disabled_name != NULL &&
                    dom_element_has_attribute(node, cc->disabled_name,
                    &is_disabled) != DOM_NO_ERR) {
                is_disabled = false;
            }
            if (is_disabled) {
                return;
            }
            if (dom_element_get_attribute(node, cc->rel_name, &rel) ==
                    DOM_NO_ERR && rel != NULL) {
                is_sheet = pcore_rel_has_token(rel, "stylesheet") &&
                        !pcore_rel_has_token(rel, "alternate");
                dom_string_unref(rel);
            }
            if (is_sheet &&
                    dom_element_get_attribute(node, cc->href_name, &href) ==
                    DOM_NO_ERR && href != NULL) {
                const char *hu8 = dom_string_data(href);
                size_t hl = dom_string_byte_length(href);
                if (hu8 != NULL && hl > 0) {
                    int cl = (hl < sizeof(cc->scratch->reference) - 1) ?
                            (int) hl :
                            (int) sizeof(cc->scratch->reference) - 1;
                    memcpy(cc->scratch->reference, hu8, cl);
                    cc->scratch->reference[cl] = '\0';
                    if (pcore_resolve_css_url(cc, cc->document_url,
                            cc->scratch->reference, cc->scratch->url,
                            (int) sizeof(cc->scratch->url)) == 0) {
                        pcore_stylesheet_resource *cached =
                                pcore_stylesheet_cache_find(cc->cache,
                                        cc->scratch->url);
                        if (cached != NULL && cached->data != NULL &&
                                cached->len > 0) {
                            pcore_collect_cached_css_vars(cc, cached->data,
                                    (unsigned int) cached->len,
                                    cc->scratch->url, cc->scratch->url, 0);
                        }
                    }
                }
                dom_string_unref(href);
            }
            return;
        }
        /* Collect element inline style="--custom-prop: ..." fallbacks. */
        if (g_pcore_str_style_interned != NULL) {
            dom_string *st = NULL;
            if (dom_element_get_attribute(node, g_pcore_str_style_interned,
                    &st) == DOM_NO_ERR && st != NULL) {
                pcore_css_doc_vars_collect_inline(cc->doc_vars,
                        dom_string_data(st),
                        (unsigned int) dom_string_byte_length(st));
                dom_string_unref(st);
            }
        }
    }
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        dom_node *next;
        pcore_collect_doc_vars(cc, child);
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

/* Parse CSS and its native libcss @import tree, append only the root sheet to
 * the select context, and retain every child handle for pass-end cleanup. */
static void pcore_add_author_css(pcore_collect_ctx *cc, const char *data,
        int len, const char *url, const char *media)
{
    css_stylesheet *sheet;
    const char *var_source = url;

    sheet = pcore_parse_css_tree(cc, data, len, url, 0);
    if (cc->doc_vars != NULL && data != NULL && len > 0) {
        if (var_source != NULL && cc->document_url != NULL &&
                strcmp(var_source, cc->document_url) == 0) {
            var_source = NULL;
        }
        pcore_css_doc_vars_collect(cc->doc_vars, data, (unsigned int) len,
                var_source);
    }
    if (sheet == NULL) {
        return;
    }
    css_select_ctx_append_sheet(cc->ctx, sheet, CSS_ORIGIN_AUTHOR, media);
}

/* DFS: collect author CSS from the page in document order - inline <style>
 * blocks and external <link rel="stylesheet" href> sheets (fetched via the
 * embedder callback, if provided). The element's optional media attribute is
 * passed to libcss when each sheet is attached. Parsed sheets are appended to
 * cc->ctx and recorded in cc->sheets[] for the caller to free. Letting a
 * fetched page carry both its inline and linked CSS is what makes real pages
 * look styled rather than bare. */
static void pcore_collect_resources(pcore_collect_ctx *cc, dom_node *node)
{
    dom_node *child;
    dom_node_type type;
    dom_string *name;
    dom_exception err;

    err = dom_node_get_node_type(node, &type);
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        bool is_style = false;
        bool is_link = false;

        err = dom_node_get_node_name(node, &name);
        if (err == DOM_NO_ERR && name != NULL) {
            is_style = dom_string_caseless_isequal(name, cc->style_name);
            if (!is_style && cc->link_name != NULL) {
                is_link = dom_string_caseless_isequal(name, cc->link_name);
            }
            dom_string_unref(name);
        }

        if (is_style) {
            dom_string *css = NULL;
            dom_string *media = NULL;
            if (dom_node_get_text_content(node, &css) == DOM_NO_ERR &&
                    css != NULL) {
                const char *media_value = NULL;

                if (cc->media_name != NULL &&
                        dom_element_get_attribute(node, cc->media_name,
                        &media) == DOM_NO_ERR && media != NULL) {
                    media_value = dom_string_data(media);
                }
                pcore_add_author_css(cc, dom_string_data(css),
                        (int) dom_string_byte_length(css),
                        (cc->document_url != NULL) ? cc->document_url :
                        "positron:inline-style", media_value);
                if (media != NULL) {
                    dom_string_unref(media);
                }
                dom_string_unref(css);
            }
            return;   /* don't recurse into a <style>'s text children */
        }

        if (is_link && (cc->cache != NULL || cc->fetch != NULL)) {
            dom_string *rel = NULL;
            dom_string *href = NULL;
            dom_string *media = NULL;
            bool is_sheet = false;
            bool is_disabled = false;

            if (cc->disabled_name != NULL &&
                    dom_element_has_attribute(node, cc->disabled_name,
                    &is_disabled) != DOM_NO_ERR) {
                is_disabled = false;
            }
            if (is_disabled) {
                return;   /* disabled stylesheet links are not fetched */
            }

            if (dom_element_get_attribute(node, cc->rel_name, &rel) ==
                    DOM_NO_ERR && rel != NULL) {
                is_sheet = pcore_rel_has_token(rel, "stylesheet") &&
                        !pcore_rel_has_token(rel, "alternate");
                dom_string_unref(rel);
            }
            if (is_sheet &&
                    dom_element_get_attribute(node, cc->href_name, &href) ==
                            DOM_NO_ERR && href != NULL) {
                const char *hu8 = dom_string_data(href);
                size_t hl = dom_string_byte_length(href);
                if (hu8 != NULL && hl > 0 && cc->scratch != NULL) {
                    const char *data;
                    char *owned;
                    int len;
                    int cl;

                    cl = (hl < sizeof(cc->scratch->reference) - 1) ?
                            (int) hl :
                            (int) sizeof(cc->scratch->reference) - 1;
                    memcpy(cc->scratch->reference, hu8, cl);
                    cc->scratch->reference[cl] = '\0';
                    if (pcore_resolve_css_url(cc, cc->document_url,
                            cc->scratch->reference, cc->scratch->url,
                            (int) sizeof(cc->scratch->url)) == 0 &&
                            pcore_get_stylesheet_bytes(cc, cc->scratch->url,
                            &data, &len,
                            &owned) == 0) {
                        const char *media_value = NULL;

                        if (cc->media_name != NULL &&
                                dom_element_get_attribute(node,
                                cc->media_name, &media) == DOM_NO_ERR &&
                                media != NULL) {
                            media_value = dom_string_data(media);
                        }
                        pcore_add_author_css(cc, data, len, cc->scratch->url,
                                media_value);
                        if (media != NULL) {
                            dom_string_unref(media);
                        }
                        if (owned != NULL && cc->freefn != NULL) {
                            cc->freefn(cc->pw, owned);
                        }
                    }
                }
                dom_string_unref(href);
            }
            return;   /* <link> has no element children */
        }
    }

    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        dom_node *next;

        pcore_collect_resources(cc, child);
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

PCORE_API int PCore_StyleDocument(HANDLE hDoc, HANDLE hSheet)
{
    return PCore_StyleDocumentEx(hDoc, hSheet, NULL, NULL, NULL);
}

PCORE_API int PCore_StyleDocumentEx(HANDLE hDoc, HANDLE hSheet,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch)
{
    return PCore_StyleDocumentEx2(hDoc, hSheet, NULL, NULL, fetch,
            freefn, pw_fetch);
}

PCORE_API int PCore_StyleDocumentEx2(HANDLE hDoc, HANDLE hSheet,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch)
{
    dom_document     *doc = (dom_document *) hDoc;
    css_stylesheet   *author = (css_stylesheet *) hSheet;
    HANDLE            hUA = NULL;
    css_select_ctx   *ctx = NULL;
    dom_node         *root = NULL;
    HANDLE            page_sheets[64];
    unsigned char     page_sheets_borrowed[64];
    pcore_css_cache_entry *page_sheets_global[64];
    int               n_page = 0;
    int               i;
    css_media         media;
    pcore_select_pw   pw;
    pcore_collect_ctx cc;
    css_computed_style *default_style = NULL;
    dom_string        *inline_style_name = NULL;
    void             *old_default = NULL;
    int               rc = 1;
    pcore_inline_cache *inline_cache = NULL;

    memset(&cc, 0, sizeof(cc));
    memset(page_sheets_global, 0, sizeof(page_sheets_global));

    if (doc == NULL) {
        return 1;
    }

    memset(&pw, 0, sizeof(pw));
    pcore_interaction_snapshot(doc, &pw.focus_node, &pw.active_node,
            &pw.hover_node);
    if (lwc_intern_string("*", 1, &pw.universal) != lwc_error_ok) {
        return 1;
    }
    if (pcore_ensure_style_key() != 0 ||
            pcore_ensure_libcss_node_data_key() != 0 ||
            pcore_ensure_default_style_key() != 0) {
        goto cleanup;
    }

    /* UA default sheet, parsed once and reused across style passes. */
    hUA = pcore_get_ua_sheet();
    if (hUA == NULL) {
        goto cleanup;
    }

    if (css_select_ctx_create(&ctx) != CSS_OK) {
        goto cleanup;
    }
    if (css_select_ctx_append_sheet(ctx, (css_stylesheet *) hUA,
            CSS_ORIGIN_UA, NULL) != CSS_OK) {
        goto cleanup;
    }

    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }
    if (pcore_clear_libcss_node_data_subtree(root) != 0) {
        goto cleanup;
    }

    /* Apply the page's own inline <style> and external <link> sheets. */
    if (pcore_ensure_select_strings() != 0) {
        goto cleanup;
    }
    cc.ctx = ctx;
    cc.sheets = page_sheets;
    cc.borrowed = page_sheets_borrowed;
    cc.global_entries = page_sheets_global;
    cc.n = &n_page;
    cc.max = 64;
    cc.fetch = fetch;
    cc.freefn = freefn;
    cc.resolve = resolve;
    cc.pw = pw_fetch;
    cc.document_url = document_url;
    cc.cache = pcore_stylesheet_cache_get(doc, 1);
    cc.style_name = g_pcore_str_style;
    cc.link_name = g_pcore_str_link;
    cc.rel_name = g_pcore_str_rel;
    cc.href_name = g_pcore_str_href;
    cc.media_name = g_pcore_str_media;
    cc.disabled_name = g_pcore_str_disabled;
    inline_style_name = g_pcore_str_style_interned;
    cc.scratch = (pcore_collect_scratch *) malloc(sizeof(*cc.scratch));
    if (cc.scratch == NULL) {
        goto cleanup;
    }
    cc.doc_vars = pcore_css_doc_vars_create();
    if (cc.doc_vars != NULL) {
        pcore_collect_doc_vars(&cc, root);
    }
    pcore_collect_resources(&cc, root);

    /* Optional extra author sheet supplied by the caller (may be NULL). */
    if (author != NULL) {
        css_select_ctx_append_sheet(ctx, author, CSS_ORIGIN_AUTHOR, NULL);
    }

    pcore_init_screen_media(&media);

    inline_cache = (pcore_inline_cache *) calloc(1, sizeof(*inline_cache));
    if (pcore_style_subtree(ctx, &pw, &media, root, NULL,
            inline_style_name, document_url, resolve, pw_fetch,
            cc.doc_vars, inline_cache) != 0) {
        goto cleanup;
    }
    if (css_select_default_style(ctx, &pcore_select_handler, &pw,
            &default_style) != CSS_OK || default_style == NULL) {
        goto cleanup;
    }
    if (dom_node_set_user_data((dom_node *) doc, pcore_default_style_key,
            default_style, pcore_style_ud_handler, &old_default) !=
            DOM_NO_ERR) {
        goto cleanup;
    }
    if (old_default != NULL && old_default != default_style) {
        css_computed_style_destroy((css_computed_style *) old_default);
    }
    default_style = NULL;
    rc = 0;

cleanup:
    pcore_inline_cache_destroy(inline_cache);
    pcore_css_doc_vars_destroy(cc.doc_vars);
    if (default_style != NULL) {
        css_computed_style_destroy(default_style);
    }
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (ctx != NULL) {
        css_select_ctx_destroy(ctx);   /* destroy before freeing its sheets */
    }
    for (i = 0; i < n_page; i++) {
        if (page_sheets_global[i] != NULL) {
            pcore_css_cache_release(page_sheets_global[i]);
        } else if (!page_sheets_borrowed[i]) {
            PCore_FreeStylesheet(page_sheets[i]);
        }
    }
    free(cc.scratch);
    pcore_attr_names_free(&pw);
    if (pw.universal != NULL) {
        lwc_string_unref(pw.universal);
    }
    return rc;
}

typedef struct pcore_shared_svg {
    struct pcore_shared_svg *next;
    char *url;
    int len;
    unsigned long hash_a;
    unsigned long hash_b;
    unsigned int users;
    void *svg;
    int width;
    int height;
} pcore_shared_svg;

typedef struct pcore_image_resource {
    struct pcore_image_resource *next;
    char *url;
    char *data;
    int len;
    int state;
    int retained_attempted;
    void *native_image;
    void *svg;
    pcore_shared_svg *shared_svg;
    int width;
    int height;
    PCoreImageDecodeStats decode_stats;
} pcore_image_resource;

#define PCORE_IMAGE_RESOURCE_STATE_SUCCESS 1
#define PCORE_IMAGE_RESOURCE_STATE_FAILED  2

/* CSS data-image URLs are decoded inside Core so that a host transport never
 * attempts to send `data:` through HTTP.  These limits are intentionally
 * independent: the URL protects CSS/token memory, the decoded limit protects
 * the document image cache, and the SVG limits keep a small inline icon from
 * becoming an unbounded parser workload. */
#define PCORE_DATA_IMAGE_URL_MAX_BYTES       (256 * 1024)
#define PCORE_DATA_IMAGE_DECODED_MAX_BYTES  (64 * 1024)
#define PCORE_DATA_IMAGE_SVG_ELEMENT_MAX    128
#define PCORE_DATA_IMAGE_SVG_PATH_MAX       64

typedef struct pcore_image_cache {
    pcore_image_resource *head;
} pcore_image_cache;

static dom_string *pcore_image_cache_key = NULL;
static pcore_shared_svg *pcore_shared_svg_head = NULL;

/* Script bytes are retained only by the owning document. This keeps the
 * future JavaScript consumer independent from transport and avoids a global
 * cache on a device with a small process budget. */
#define PCORE_SCRIPT_CACHE_MAX 64
#define PCORE_SCRIPT_CACHE_ENTRY_MAX (1024 * 1024)
#define PCORE_SCRIPT_CACHE_BYTES_MAX (4 * 1024 * 1024)

typedef struct pcore_script_resource {
    struct pcore_script_resource *next;
    char *url;
    char *data;
    int len;
} pcore_script_resource;

typedef struct pcore_script_cache {
    pcore_script_resource *head;
    pcore_script_resource *tail;
    int count;
    int bytes;
} pcore_script_cache;

static dom_string *pcore_script_cache_key = NULL;

static unsigned long pcore_image_hash_a(const char *data, int len)
{
    unsigned long hash = 2166136261UL;
    int i;

    for (i = 0; i < len; i++) {
        hash ^= (unsigned char) data[i];
        hash *= 16777619UL;
    }
    return hash;
}

static unsigned long pcore_image_hash_b(const char *data, int len)
{
    unsigned long hash = 5381UL;
    int i;

    for (i = 0; i < len; i++) {
        hash = ((hash << 5) + hash) ^ (unsigned char) data[i];
    }
    return hash;
}

static pcore_shared_svg *pcore_shared_svg_find(const char *url,
        const char *data, int len)
{
    pcore_shared_svg *entry;
    unsigned long hash_a;
    unsigned long hash_b;

    if (url == NULL || data == NULL || len <= 0) {
        return NULL;
    }
    hash_a = pcore_image_hash_a(data, len);
    hash_b = pcore_image_hash_b(data, len);
    for (entry = pcore_shared_svg_head; entry != NULL;
            entry = entry->next) {
        if (entry->len == len && entry->hash_a == hash_a &&
                entry->hash_b == hash_b && strcmp(entry->url, url) == 0) {
            entry->users++;
            return entry;
        }
    }
    return NULL;
}

static pcore_shared_svg *pcore_shared_svg_store(const char *url,
        const char *data, int len, void *svg, int width, int height)
{
    pcore_shared_svg *entry;
    size_t url_len;

    if (url == NULL || data == NULL || len <= 0 || svg == NULL ||
            width <= 0 || height <= 0) {
        return NULL;
    }
    entry = (pcore_shared_svg *) malloc(sizeof(*entry));
    if (entry == NULL) {
        return NULL;
    }
    url_len = strlen(url);
    entry->url = (char *) malloc(url_len + 1);
    if (entry->url == NULL) {
        free(entry);
        return NULL;
    }
    memcpy(entry->url, url, url_len + 1);
    entry->len = len;
    entry->hash_a = pcore_image_hash_a(data, len);
    entry->hash_b = pcore_image_hash_b(data, len);
    entry->users = 1;
    entry->svg = svg;
    entry->width = width;
    entry->height = height;
    entry->next = pcore_shared_svg_head;
    pcore_shared_svg_head = entry;
    return entry;
}

static void pcore_shared_svg_release(pcore_shared_svg *entry)
{
    pcore_shared_svg **link;

    if (entry == NULL || entry->users == 0) {
        return;
    }
    entry->users--;
    if (entry->users != 0) {
        return;
    }
    link = &pcore_shared_svg_head;
    while (*link != NULL && *link != entry) {
        link = &(*link)->next;
    }
    if (*link == entry) {
        *link = entry->next;
    }
    PImage_FreeSvg((PIMAGE_SVG) entry->svg);
    free(entry->url);
    free(entry);
}

void pcore_image_shared_shutdown(void)
{
    pcore_shared_svg *entry;

    entry = pcore_shared_svg_head;
    pcore_shared_svg_head = NULL;
    while (entry != NULL) {
        pcore_shared_svg *next = entry->next;

        PImage_FreeSvg((PIMAGE_SVG) entry->svg);
        free(entry->url);
        free(entry);
        entry = next;
    }
}

static int pcore_ensure_image_cache_key(void)
{
    static const char *name = "__pcore_image_cache__";

    if (pcore_image_cache_key != NULL) {
        return 0;
    }
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &pcore_image_cache_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

static void pcore_image_cache_free(pcore_image_cache *cache)
{
    pcore_image_resource *entry;

    if (cache == NULL) {
        return;
    }
    entry = cache->head;
    while (entry != NULL) {
        pcore_image_resource *next = entry->next;

        if (entry->native_image != NULL) {
            PImage_FreeBitmap((PIMAGE_BITMAP) entry->native_image);
        }
        if (entry->shared_svg != NULL) {
            pcore_shared_svg_release(entry->shared_svg);
        } else if (entry->svg != NULL) {
            PImage_FreeSvg((PIMAGE_SVG) entry->svg);
        }
        free(entry->url);
        free(entry->data);
        free(entry);
        entry = next;
    }
    free(cache);
}

static void pcore_image_cache_ud_handler(dom_node_operation op,
        dom_string *key, void *data, struct dom_node *src,
        struct dom_node *dst)
{
    (void) key;
    (void) src;
    (void) dst;
    if (op == DOM_NODE_DELETED && data != NULL) {
        pcore_image_cache_free((pcore_image_cache *) data);
    }
}

static pcore_image_cache *pcore_image_cache_get(dom_document *doc, int create)
{
    void *data = NULL;
    void *old = NULL;
    pcore_image_cache *cache;

    if (doc == NULL || pcore_ensure_image_cache_key() != 0) {
        return NULL;
    }
    if (dom_node_get_user_data((struct dom_node *) doc,
            pcore_image_cache_key, &data) != DOM_NO_ERR) {
        return NULL;
    }
    if (data != NULL) {
        return (pcore_image_cache *) data;
    }
    if (!create) {
        return NULL;
    }

    cache = (pcore_image_cache *) malloc(sizeof(*cache));
    if (cache == NULL) {
        return NULL;
    }
    cache->head = NULL;
    if (dom_node_set_user_data((struct dom_node *) doc,
            pcore_image_cache_key, cache, pcore_image_cache_ud_handler,
            &old) != DOM_NO_ERR) {
        free(cache);
        return NULL;
    }
    if (old != NULL && old != cache) {
        pcore_image_cache_free((pcore_image_cache *) old);
    }
    return cache;
}

static pcore_image_resource *pcore_image_cache_find(
        pcore_image_cache *cache, const char *url)
{
    pcore_image_resource *entry;

    if (cache == NULL || url == NULL) {
        return NULL;
    }
    for (entry = cache->head; entry != NULL; entry = entry->next) {
        if (strcmp(entry->url, url) == 0) {
            return entry;
        }
    }
    return NULL;
}

static void pcore_image_resource_reset_retained(pcore_image_resource *entry)
{
    if (entry == NULL) {
        return;
    }
    if (entry->native_image != NULL) {
        PImage_FreeBitmap((PIMAGE_BITMAP) entry->native_image);
    }
    if (entry->shared_svg != NULL) {
        pcore_shared_svg_release(entry->shared_svg);
    } else if (entry->svg != NULL) {
        PImage_FreeSvg((PIMAGE_SVG) entry->svg);
    }
    entry->retained_attempted = 0;
    entry->native_image = NULL;
    entry->svg = NULL;
    entry->shared_svg = NULL;
    entry->width = 0;
    entry->height = 0;
    memset(&entry->decode_stats, 0, sizeof(entry->decode_stats));
}

static int pcore_image_cache_store(pcore_image_cache *cache,
        const char *url, const char *data, int len)
{
    pcore_image_resource *entry;
    pcore_image_resource *existing;
    char *copy;
    size_t url_len;

    if (cache == NULL || url == NULL || data == NULL || len <= 0) {
        return 1;
    }
    copy = (char *) malloc((size_t) len);
    if (copy == NULL) {
        return 1;
    }
    memcpy(copy, data, (size_t) len);
    existing = pcore_image_cache_find(cache, url);
    if (existing != NULL) {
        if (existing->state == PCORE_IMAGE_RESOURCE_STATE_SUCCESS) {
            free(copy);
            return 0;
        }
        free(existing->data);
        existing->data = copy;
        existing->len = len;
        existing->state = PCORE_IMAGE_RESOURCE_STATE_SUCCESS;
        pcore_image_resource_reset_retained(existing);
        return 0;
    }
    entry = (pcore_image_resource *) malloc(sizeof(*entry));
    if (entry == NULL) {
        free(copy);
        return 1;
    }
    entry->next = NULL;
    entry->url = NULL;
    entry->data = copy;
    entry->len = len;
    entry->state = PCORE_IMAGE_RESOURCE_STATE_SUCCESS;
    entry->retained_attempted = 0;
    entry->native_image = NULL;
    entry->svg = NULL;
    entry->shared_svg = NULL;
    entry->width = 0;
    entry->height = 0;
    memset(&entry->decode_stats, 0, sizeof(entry->decode_stats));

    url_len = strlen(url);
    entry->url = (char *) malloc(url_len + 1);
    if (entry->url == NULL) {
        free(entry->url);
        free(entry->data);
        free(entry);
        return 1;
    }
    memcpy(entry->url, url, url_len + 1);
    entry->next = cache->head;
    cache->head = entry;
    return 0;
}

static int pcore_image_cache_store_failure(pcore_image_cache *cache,
        const char *url)
{
    pcore_image_resource *entry;
    size_t url_len;

    if (cache == NULL || url == NULL || url[0] == '\0') {
        return 1;
    }
    entry = pcore_image_cache_find(cache, url);
    if (entry != NULL) {
        return entry->state == PCORE_IMAGE_RESOURCE_STATE_FAILED ? 0 : 1;
    }
    entry = (pcore_image_resource *) malloc(sizeof(*entry));
    if (entry == NULL) {
        return 1;
    }
    memset(entry, 0, sizeof(*entry));
    url_len = strlen(url);
    entry->url = (char *) malloc(url_len + 1);
    if (entry->url == NULL) {
        free(entry);
        return 1;
    }
    memcpy(entry->url, url, url_len + 1);
    entry->state = PCORE_IMAGE_RESOURCE_STATE_FAILED;
    entry->next = cache->head;
    cache->head = entry;
    return 0;
}

static int pcore_ensure_script_cache_key(void)
{
    static const char *name = "__pcore_script_cache__";

    if (pcore_script_cache_key != NULL) {
        return 0;
    }
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &pcore_script_cache_key) != DOM_NO_ERR) {
        return 1;
    }
    return 0;
}

static void pcore_script_cache_free(pcore_script_cache *cache)
{
    pcore_script_resource *entry;

    if (cache == NULL) {
        return;
    }
    entry = cache->head;
    while (entry != NULL) {
        pcore_script_resource *next = entry->next;

        free(entry->url);
        free(entry->data);
        free(entry);
        entry = next;
    }
    free(cache);
}

static void pcore_script_cache_ud_handler(dom_node_operation op,
        dom_string *key, void *data, struct dom_node *src,
        struct dom_node *dst)
{
    (void) key;
    (void) src;
    (void) dst;
    if (op == DOM_NODE_DELETED && data != NULL) {
        pcore_script_cache_free((pcore_script_cache *) data);
    }
}

static pcore_script_cache *pcore_script_cache_get(dom_document *doc,
        int create)
{
    void *data = NULL;
    void *old = NULL;
    pcore_script_cache *cache;

    if (doc == NULL || pcore_ensure_script_cache_key() != 0) {
        return NULL;
    }
    if (dom_node_get_user_data((struct dom_node *) doc,
            pcore_script_cache_key, &data) != DOM_NO_ERR) {
        return NULL;
    }
    if (data != NULL) {
        return (pcore_script_cache *) data;
    }
    if (!create) {
        return NULL;
    }

    cache = (pcore_script_cache *) malloc(sizeof(*cache));
    if (cache == NULL) {
        return NULL;
    }
    cache->head = NULL;
    cache->tail = NULL;
    cache->count = 0;
    cache->bytes = 0;
    if (dom_node_set_user_data((struct dom_node *) doc,
            pcore_script_cache_key, cache,
            pcore_script_cache_ud_handler, &old) != DOM_NO_ERR) {
        free(cache);
        return NULL;
    }
    if (old != NULL && old != cache) {
        pcore_script_cache_free((pcore_script_cache *) old);
    }
    return cache;
}

static pcore_script_resource *pcore_script_cache_find(
        pcore_script_cache *cache, const char *url)
{
    pcore_script_resource *entry;

    if (cache == NULL || url == NULL) {
        return NULL;
    }
    for (entry = cache->head; entry != NULL; entry = entry->next) {
        if (strcmp(entry->url, url) == 0) {
            return entry;
        }
    }
    return NULL;
}

static int pcore_script_cache_store(pcore_script_cache *cache,
        const char *url, const char *data, int len)
{
    pcore_script_resource *entry;
    size_t url_len;

    if (cache == NULL || url == NULL || data == NULL || len < 0 ||
            cache->count >= PCORE_SCRIPT_CACHE_MAX ||
            len > PCORE_SCRIPT_CACHE_ENTRY_MAX ||
            cache->bytes > PCORE_SCRIPT_CACHE_BYTES_MAX - len) {
        return 1;
    }
    entry = (pcore_script_resource *) malloc(sizeof(*entry));
    if (entry == NULL) {
        return 1;
    }
    entry->next = NULL;
    entry->url = NULL;
    entry->data = NULL;
    entry->len = 0;
    url_len = strlen(url);
    entry->url = (char *) malloc(url_len + 1);
    entry->data = (char *) malloc(len ? (size_t) len : 1);
    if (entry->url == NULL || entry->data == NULL) {
        free(entry->url);
        free(entry->data);
        free(entry);
        return 1;
    }
    memcpy(entry->url, url, url_len + 1);
    if (len) memcpy(entry->data, data, (size_t) len);
    else entry->data[0] = '\0';
    entry->len = len;
    if (cache->tail != NULL) {
        cache->tail->next = entry;
    } else {
        cache->head = entry;
    }
    cache->tail = entry;
    cache->count++;
    cache->bytes += len;
    return 0;
}

static pcore_script_resource *pcore_script_cache_at(
        pcore_script_cache *cache, unsigned int index)
{
    pcore_script_resource *entry;
    unsigned int i;

    if (cache == NULL) {
        return NULL;
    }
    entry = cache->head;
    for (i = 0; entry != NULL && i < index; i++) {
        entry = entry->next;
    }
    return entry;
}

int pcore_image_resource_get(dom_document *doc, const char *url,
        const char **out_data, int *out_len)
{
    pcore_image_cache *cache;
    pcore_image_resource *entry;

    if (out_data != NULL) {
        *out_data = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0;
    }
    cache = pcore_image_cache_get(doc, 0);
    entry = pcore_image_cache_find(cache, url);
    if (entry == NULL || entry->state != PCORE_IMAGE_RESOURCE_STATE_SUCCESS) {
        return 1;
    }
    if (out_data != NULL) {
        *out_data = entry->data;
    }
    if (out_len != NULL) {
        *out_len = entry->len;
    }
    return 0;
}

int pcore_image_resource_retained_get(dom_document *doc,
        const char *url, int *out_attempted, void **out_native_image,
        void **out_svg, int *out_width, int *out_height)
{
    pcore_image_cache *cache;
    pcore_image_resource *entry;

    if (out_attempted != NULL) {
        *out_attempted = 0;
    }
    if (out_native_image != NULL) {
        *out_native_image = NULL;
    }
    if (out_svg != NULL) {
        *out_svg = NULL;
    }
    if (out_width != NULL) {
        *out_width = 0;
    }
    if (out_height != NULL) {
        *out_height = 0;
    }
    cache = pcore_image_cache_get(doc, 0);
    entry = pcore_image_cache_find(cache, url);
    if (entry == NULL) {
        return 1;
    }
    if (!entry->retained_attempted && entry->data != NULL && entry->len > 0) {
        entry->shared_svg = pcore_shared_svg_find(entry->url,
                entry->data, entry->len);
        if (entry->shared_svg != NULL) {
            entry->retained_attempted = 1;
            entry->svg = entry->shared_svg->svg;
            entry->width = entry->shared_svg->width;
            entry->height = entry->shared_svg->height;
            /* Encoded bytes are no longer needed once retained SVG is bound. */
            free(entry->data);
            entry->data = NULL;
        }
    }
    if (out_attempted != NULL) {
        *out_attempted = entry->retained_attempted;
    }
    if (out_native_image != NULL) {
        *out_native_image = entry->native_image;
    }
    if (out_svg != NULL) {
        *out_svg = entry->svg;
    }
    if (out_width != NULL) {
        *out_width = entry->width;
    }
    if (out_height != NULL) {
        *out_height = entry->height;
    }
    return 0;
}

int pcore_image_resource_retained_store(dom_document *doc,
        const char *url, void *native_image, void *svg,
        int width, int height, const PCoreImageDecodeStats *decode_stats)
{
    pcore_image_cache *cache;
    pcore_image_resource *entry;

    cache = pcore_image_cache_get(doc, 0);
    entry = pcore_image_cache_find(cache, url);
    if (entry == NULL || entry->retained_attempted) {
        return 1;
    }
    entry->retained_attempted = 1;
    entry->native_image = native_image;
    entry->svg = svg;
    entry->width = width;
    entry->height = height;
    if (svg != NULL && entry->data != NULL && entry->len > 0) {
        entry->shared_svg = pcore_shared_svg_store(entry->url,
                entry->data, entry->len, svg, width, height);
    }
    /* Release Slot-0 raw image bytes once decode has completed (retained
     * bitmap/SVG lives in positron_image's 0x42000000+ pool). */
    if (entry->data != NULL) {
        free(entry->data);
        entry->data = NULL;
    }
    if (decode_stats != NULL) {
        entry->decode_stats = *decode_stats;
    }
    return 0;
}

PCORE_API int PCore_GetImageDecodeStats(HANDLE hDoc,
        PCoreImageDecodeStats *out_stats)
{
    pcore_image_cache *cache;
    pcore_image_resource *entry;

    if (hDoc == NULL || out_stats == NULL) {
        return 1;
    }
    memset(out_stats, 0, sizeof(*out_stats));
    cache = pcore_image_cache_get((dom_document *) hDoc, 0);
    if (cache == NULL) {
        return 1;
    }
    for (entry = cache->head; entry != NULL; entry = entry->next) {
        out_stats->svg_total_ms += entry->decode_stats.svg_total_ms;
        out_stats->svg_setup_ms += entry->decode_stats.svg_setup_ms;
        out_stats->svg_parse_ms += entry->decode_stats.svg_parse_ms;
        out_stats->svg_raster_ms += entry->decode_stats.svg_raster_ms;
        out_stats->svg_creates += entry->decode_stats.svg_creates;
    }
    return 0;
}

static int pcore_data_ascii_equal(const char *left, const char *right,
        size_t length)
{
    size_t i;
    int a;
    int b;

    if (left == NULL || right == NULL) {
        return 0;
    }
    for (i = 0; i < length; i++) {
        a = (unsigned char) left[i];
        b = (unsigned char) right[i];
        if (a >= 'A' && a <= 'Z') {
            a += 'a' - 'A';
        }
        if (b >= 'A' && b <= 'Z') {
            b += 'a' - 'A';
        }
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

static int pcore_data_hex_value(int value)
{
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

/* Return 1 for a bounded image data URI (SVG or base64 PNG/JPEG/GIF/WebP/BMP),
 * 0 for a network/non-data reference, and -1 for a data URI Core must reject. */
static int pcore_data_uri_parse(const char *url, size_t url_len,
        size_t *out_payload_offset, int *out_base64, int *out_is_svg)
{
    size_t comma;
    size_t type_end;
    size_t token_start;
    size_t token_end;
    size_t i;
    size_t type_length;
    int base64;
    int is_svg = 0;
    int is_raster = 0;

    if (out_payload_offset != NULL) {
        *out_payload_offset = 0;
    }
    if (out_base64 != NULL) {
        *out_base64 = 0;
    }
    if (out_is_svg != NULL) {
        *out_is_svg = 0;
    }
    if (url == NULL || url_len < 5 ||
            !pcore_data_ascii_equal(url, "data:", 5)) {
        return 0;
    }
    if (url_len > PCORE_DATA_IMAGE_URL_MAX_BYTES) {
        return -1;
    }
    comma = 5;
    while (comma < url_len && url[comma] != ',') {
        comma++;
    }
    if (comma == url_len || comma == 5) {
        return -1;
    }
    type_end = 5;
    while (type_end < comma && url[type_end] != ';') {
        type_end++;
    }
    type_length = type_end - 5;
    if (type_length == strlen("image/svg+xml") &&
            pcore_data_ascii_equal(url + 5, "image/svg+xml", type_length)) {
        is_svg = 1;
    } else if ((type_length == 9 &&
                pcore_data_ascii_equal(url + 5, "image/png", 9)) ||
            (type_length == 10 &&
                pcore_data_ascii_equal(url + 5, "image/jpeg", 10)) ||
            (type_length == 9 &&
                pcore_data_ascii_equal(url + 5, "image/jpg", 9)) ||
            (type_length == 9 &&
                pcore_data_ascii_equal(url + 5, "image/gif", 9)) ||
            (type_length == 10 &&
                pcore_data_ascii_equal(url + 5, "image/webp", 10)) ||
            (type_length == 9 &&
                pcore_data_ascii_equal(url + 5, "image/bmp", 9))) {
        is_raster = 1;
    } else {
        return -1;
    }
    base64 = 0;
    i = type_end;
    while (i < comma) {
        if (url[i] != ';') {
            return -1;
        }
        token_start = ++i;
        while (i < comma && url[i] != ';') {
            if ((unsigned char) url[i] < 0x21 ||
                    (unsigned char) url[i] > 0x7e) {
                return -1;
            }
            i++;
        }
        token_end = i;
        if (token_end == token_start) {
            return -1;
        }
        if (token_end - token_start == 6 &&
                pcore_data_ascii_equal(url + token_start, "base64", 6)) {
            if (base64) {
                return -1;
            }
            base64 = 1;
        }
    }
    if (is_raster && !base64) {
        return -1;
    }
    if (out_payload_offset != NULL) {
        *out_payload_offset = comma + 1;
    }
    if (out_base64 != NULL) {
        *out_base64 = base64;
    }
    if (out_is_svg != NULL) {
        *out_is_svg = is_svg;
    }
    return 1;
}

static int pcore_data_uri_percent_decode(const char *payload,
        size_t payload_len, char **out_data, int *out_len)
{
    char *decoded;
    size_t i;
    size_t output;
    int high;
    int low;
    unsigned char value;

    if (out_data == NULL || out_len == NULL) {
        return -1;
    }
    *out_data = NULL;
    *out_len = 0;
    if (payload == NULL || payload_len == 0 ||
            payload_len > PCORE_DATA_IMAGE_URL_MAX_BYTES) {
        return -1;
    }
    decoded = (char *) malloc(payload_len + 1);
    if (decoded == NULL) {
        return -1;
    }
    output = 0;
    for (i = 0; i < payload_len; i++) {
        value = (unsigned char) payload[i];
        if (value == '%') {
            if (i + 2 >= payload_len) {
                free(decoded);
                return -1;
            }
            high = pcore_data_hex_value((unsigned char) payload[i + 1]);
            low = pcore_data_hex_value((unsigned char) payload[i + 2]);
            if (high < 0 || low < 0) {
                free(decoded);
                return -1;
            }
            value = (unsigned char) ((high << 4) | low);
            i += 2;
        }
        if (value == 0 || (value < 0x20 && value != '\t' &&
                value != '\r' && value != '\n') || value == 0x7f) {
            free(decoded);
            return -1;
        }
        if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
            free(decoded);
            return -1;
        }
        decoded[output++] = (char) value;
    }
    if (output == 0 || output > PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
        free(decoded);
        return -1;
    }
    decoded[output] = '\0';
    *out_data = decoded;
    *out_len = (int) output;
    return 0;
}

static int pcore_data_base64_value(int value)
{
    if (value >= 'A' && value <= 'Z') {
        return value - 'A';
    }
    if (value >= 'a' && value <= 'z') {
        return value - 'a' + 26;
    }
    if (value >= '0' && value <= '9') {
        return value - '0' + 52;
    }
    if (value == '+') {
        return 62;
    }
    if (value == '/') {
        return 63;
    }
    return -1;
}

static int pcore_data_uri_base64_decode(const char *payload,
        size_t payload_len, char **out_data, int *out_len)
{
    char *decoded;
    size_t i;
    size_t allocation;
    int quartet[4];
    int quartet_count;
    int value;
    int output;
    int finished;

    if (out_data == NULL || out_len == NULL) {
        return -1;
    }
    *out_data = NULL;
    *out_len = 0;
    if (payload == NULL || payload_len == 0 ||
            payload_len > (size_t) (PCORE_DATA_IMAGE_DECODED_MAX_BYTES * 4 /
                    3 + 8)) {
        return -1;
    }
    allocation = payload_len / 4 * 3 + 3;
    if (allocation > PCORE_DATA_IMAGE_DECODED_MAX_BYTES + 1) {
        allocation = PCORE_DATA_IMAGE_DECODED_MAX_BYTES + 1;
    }
    decoded = (char *) malloc(allocation);
    if (decoded == NULL) {
        return -1;
    }
    quartet_count = 0;
    output = 0;
    finished = 0;
    for (i = 0; i < payload_len; i++) {
        value = (unsigned char) payload[i];
        if (value == ' ' || value == '\t' || value == '\r' ||
                value == '\n') {
            continue;
        }
        if (finished) {
            free(decoded);
            return -1;
        }
        if (value == '=') {
            if (quartet_count < 2) {
                free(decoded);
                return -1;
            }
            quartet[quartet_count++] = -2;
        } else {
            value = pcore_data_base64_value(value);
            if (value < 0 || quartet_count >= 4) {
                free(decoded);
                return -1;
            }
            quartet[quartet_count++] = value;
        }
        if (quartet_count == 4) {
            if (quartet[0] < 0 || quartet[1] < 0 ||
                    (quartet[2] == -2 && quartet[3] != -2)) {
                free(decoded);
                return -1;
            }
            if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
                free(decoded);
                return -1;
            }
            decoded[output++] = (char) ((quartet[0] << 2) |
                    (quartet[1] >> 4));
            if (quartet[2] == -2) {
                finished = 1;
            } else {
                if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
                    free(decoded);
                    return -1;
                }
                decoded[output++] = (char) ((quartet[1] << 4) |
                        (quartet[2] >> 2));
                if (quartet[3] == -2) {
                    finished = 1;
                } else {
                    if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
                        free(decoded);
                        return -1;
                    }
                    decoded[output++] = (char) ((quartet[2] << 6) |
                            quartet[3]);
                }
            }
            quartet_count = 0;
        }
    }
    if (quartet_count == 1 || (finished && quartet_count != 0)) {
        free(decoded);
        return -1;
    }
    if (!finished && quartet_count == 2) {
        if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
            free(decoded);
            return -1;
        }
        decoded[output++] = (char) ((quartet[0] << 2) |
                (quartet[1] >> 4));
    } else if (!finished && quartet_count == 3) {
        if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
            free(decoded);
            return -1;
        }
        decoded[output++] = (char) ((quartet[0] << 2) |
                (quartet[1] >> 4));
        if (output >= PCORE_DATA_IMAGE_DECODED_MAX_BYTES) {
            free(decoded);
            return -1;
        }
        decoded[output++] = (char) ((quartet[1] << 4) |
                (quartet[2] >> 2));
    } else if (quartet_count != 0) {
        free(decoded);
        return -1;
    }
    if (output <= 0) {
        free(decoded);
        return -1;
    }
    decoded[output] = '\0';
    *out_data = decoded;
    *out_len = output;
    return 0;
}

static int pcore_data_svg_complexity_ok(const char *data, int len)
{
    int i;
    int elements;
    int paths;
    int is_name;

    if (data == NULL || len <= 0) {
        return 0;
    }
    elements = 0;
    paths = 0;
    is_name = 0;
    for (i = 0; i < len; i++) {
        if (data[i] != '<' || i + 1 >= len) {
            continue;
        }
        if ((data[i + 1] >= 'A' && data[i + 1] <= 'Z') ||
                (data[i + 1] >= 'a' && data[i + 1] <= 'z')) {
            elements++;
            if (elements > PCORE_DATA_IMAGE_SVG_ELEMENT_MAX) {
                return 0;
            }
        }
        if (i + 5 < len && data[i + 1] != '/' &&
                pcore_data_ascii_equal(data + i + 1, "path", 4) &&
                (data[i + 5] == ' ' || data[i + 5] == '\t' ||
                 data[i + 5] == '\r' || data[i + 5] == '\n' ||
                 data[i + 5] == '/' || data[i + 5] == '>')) {
            paths++;
            if (paths > PCORE_DATA_IMAGE_SVG_PATH_MAX) {
                return 0;
            }
        }
        if (i + 4 < len && data[i + 1] != '/' &&
                pcore_data_ascii_equal(data + i + 1, "svg", 3) &&
                (data[i + 4] == ' ' || data[i + 4] == '\t' ||
                 data[i + 4] == '\r' || data[i + 4] == '\n' ||
                 data[i + 4] == '/' || data[i + 4] == '>')) {
            is_name = 1;
        }
    }
    return is_name && elements > 0;
}

/* Decode only image/svg+xml data URLs.  The returned bytes are owned by the
 * caller and are passed to the same per-document image cache used for network
 * resources; the normal pcore_make_cached_bitmap() path then invokes
 * positron_image for SVG parsing and painting. */
static int pcore_decode_data_image_uri(const char *url, size_t url_len,
        char **out_data, int *out_len)
{
    size_t payload_offset;
    size_t payload_len;
    int base64;
    int is_svg;
    int parse_status;
    int decode_status;

    if (out_data == NULL || out_len == NULL) {
        return -1;
    }
    *out_data = NULL;
    *out_len = 0;
    parse_status = pcore_data_uri_parse(url, url_len, &payload_offset,
            &base64, &is_svg);
    if (parse_status <= 0) {
        return parse_status;
    }
    if (payload_offset > url_len) {
        return -1;
    }
    payload_len = url_len - payload_offset;
    if (base64) {
        decode_status = pcore_data_uri_base64_decode(url + payload_offset,
                payload_len, out_data, out_len);
    } else {
        decode_status = pcore_data_uri_percent_decode(url + payload_offset,
                payload_len, out_data, out_len);
    }
    if (decode_status != 0 ||
            (is_svg && !pcore_data_svg_complexity_ok(*out_data, *out_len))) {
        free(*out_data);
        *out_data = NULL;
        *out_len = 0;
        return -1;
    }
    return 1;
}

typedef struct pcore_image_fetch_ctx {
    PCoreFetchFn fetch;
    PCoreFreeFn  freefn;
    void        *pw;
    pcore_image_cache *cache;
    int          explicit_status;
    int          found;
    int          fetched;
    dom_string  *img_name;
} pcore_image_fetch_ctx;

static void pcore_fetch_image_url(pcore_image_fetch_ctx *ic,
        const char *url_data, size_t url_len)
{
    char *url;
    char *data = NULL;
    int len = 0;
    int fetch_status;
    int terminal_failure;
    int data_uri_status;
    pcore_image_resource *cached;

    if (ic == NULL || url_data == NULL || url_len == 0) {
        return;
    }
    ic->found++;
    if (url_len > PCORE_DATA_IMAGE_URL_MAX_BYTES && url_len >= 5 &&
            pcore_data_ascii_equal(url_data, "data:", 5)) {
        /* Do not allocate or retain an attacker-sized CSS URL.  The cache key
         * is deliberately not created for this case; a later scan will fail
         * closed again without growing the document cache. */
        return;
    }
    url = (char *) malloc(url_len + 1);
    if (url == NULL) {
        return;
    }
    memcpy(url, url_data, url_len);
    url[url_len] = '\0';
    cached = pcore_image_cache_find(ic->cache, url);
    if (cached != NULL) {
        if (cached->state == PCORE_IMAGE_RESOURCE_STATE_SUCCESS) {
            ic->fetched++;
        }
    } else {
        data_uri_status = pcore_decode_data_image_uri(url, url_len, &data,
                &len);
        if (data_uri_status > 0) {
            if (pcore_image_cache_store(ic->cache, url, data, len) == 0) {
                ic->fetched++;
            }
            free(data);
            data = NULL;
            len = 0;
        } else if (data_uri_status < 0) {
            (void) pcore_image_cache_store_failure(ic->cache, url);
        } else if (ic->fetch != NULL) {
            terminal_failure = 0;
            fetch_status = ic->fetch(ic->pw, url, &data, &len);
            if (ic->explicit_status &&
                    fetch_status == PCORE_IMAGE_FETCH_PENDING) {
                /* The embedder owns the pending decision.  Do not create a
                 * failed cache entry; a later scan must call it again.  A
                 * conforming callback returns no buffer in this state, but
                 * release an accidental buffer when a free callback exists. */
                if (data != NULL && ic->freefn != NULL) {
                    ic->freefn(ic->pw, data);
                }
                data = NULL;
                len = 0;
            } else if (fetch_status == PCORE_IMAGE_FETCH_READY &&
                    data != NULL && len > 0) {
                if (pcore_image_cache_store(ic->cache, url, data, len) == 0) {
                    ic->fetched++;
                }
            } else {
                /* Legacy non-zero results and all invalid/explicit terminal
                 * statuses retain the historical terminal fallback. */
                terminal_failure = 1;
            }
            if (terminal_failure) {
                (void) pcore_image_cache_store_failure(ic->cache, url);
            }
        }
    }
    if (data != NULL && ic->freefn != NULL) {
        ic->freefn(ic->pw, data);
    }
    free(url);
}

static void pcore_fetch_images_walk(pcore_image_fetch_ctx *ic, dom_node *node)
{
    dom_node_type type;
    dom_exception err;
    dom_node *child;

    err = dom_node_get_node_type(node, &type);
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        dom_string *name = NULL;
        bool is_img = false;
        css_computed_style *style;
        lwc_string *bg_uri = NULL;
        lwc_string *list_uri = NULL;

        style = pcore_node_computed_style(node);
        if (style != NULL &&
                css_computed_background_image(style, &bg_uri) ==
                CSS_BACKGROUND_IMAGE_IMAGE && bg_uri != NULL) {
            pcore_fetch_image_url(ic, lwc_string_data(bg_uri),
                    lwc_string_length(bg_uri));
        }
        {
            int pa;
            for (pa = 0; pa < 2; pa++) {
                css_computed_style *ps = pcore_node_pseudo_style(node, pa);
                lwc_string *pbg = NULL;
                if (ps != NULL &&
                        css_computed_background_image(ps, &pbg) ==
                        CSS_BACKGROUND_IMAGE_IMAGE && pbg != NULL) {
                    pcore_fetch_image_url(ic, lwc_string_data(pbg),
                            lwc_string_length(pbg));
                }
            }
        }
        if (style != NULL &&
                css_computed_display(style, false) ==
                        CSS_DISPLAY_LIST_ITEM &&
                css_computed_list_style_image(style, &list_uri) ==
                CSS_LIST_STYLE_IMAGE_URI && list_uri != NULL) {
            pcore_fetch_image_url(ic, lwc_string_data(list_uri),
                    lwc_string_length(list_uri));
        }

        err = dom_node_get_node_name(node, &name);
        if (err == DOM_NO_ERR && name != NULL) {
            is_img = dom_string_caseless_isequal(name, ic->img_name);
            dom_string_unref(name);
        }
        if (is_img) {
            char selected[PCORE_IMAGE_SOURCE_MAX_BYTES];
            int selected_bytes;

            selected_bytes = 0;
            if (pcore_image_selected_source(node, selected,
                    sizeof(selected), &selected_bytes) == 0 &&
                    selected_bytes > 0 &&
                    selected_bytes < (int) sizeof(selected) &&
                    selected[0] != '\0') {
                pcore_fetch_image_url(ic, selected,
                        strlen(selected));
            }
            return;   /* <img> is void; no useful children to scan. */
        }
    }

    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        dom_node *next;

        pcore_fetch_images_walk(ic, child);
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

static int pcore_fetch_image_resources(HANDLE hDoc, PCoreFetchFn fetch,
        PCoreFreeFn freefn, void *pw_fetch, int *out_found, int *out_fetched,
        int explicit_status)
{
    dom_document *doc = (dom_document *) hDoc;
    dom_node *root = NULL;
    pcore_image_fetch_ctx ic;
    int rc = 1;

    if (out_found != NULL) {
        *out_found = 0;
    }
    if (out_fetched != NULL) {
        *out_fetched = 0;
    }
    if (doc == NULL) {
        return 1;
    }

    ic.fetch = fetch;
    ic.freefn = freefn;
    ic.pw = pw_fetch;
    ic.cache = pcore_image_cache_get(doc, 1);
    ic.explicit_status = explicit_status;
    ic.found = 0;
    ic.fetched = 0;
    ic.img_name = NULL;

    if (ic.cache == NULL) {
        goto cleanup;
    }
    dom_string_create((const uint8_t *) "img", 3, &ic.img_name);
    if (ic.img_name == NULL) {
        goto cleanup;
    }
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }

    pcore_fetch_images_walk(&ic, root);
    if (out_found != NULL) {
        *out_found = ic.found;
    }
    if (out_fetched != NULL) {
        *out_fetched = ic.fetched;
    }
    rc = 0;

cleanup:
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (ic.img_name != NULL) {
        dom_string_unref(ic.img_name);
    }
    return rc;
}

PCORE_API int PCore_FetchImageResources(HANDLE hDoc, PCoreFetchFn fetch,
        PCoreFreeFn freefn, void *pw_fetch, int *out_found, int *out_fetched)
{
    return pcore_fetch_image_resources(hDoc, fetch, freefn, pw_fetch,
            out_found, out_fetched, 0);
}

PCORE_API int PCore_FetchImageResourcesEx(HANDLE hDoc,
        PCoreImageFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found, int *out_fetched)
{
    return pcore_fetch_image_resources(hDoc, fetch, freefn, pw_fetch,
            out_found, out_fetched, 1);
}

typedef struct pcore_script_fetch_ctx {
    PCoreFetchFn fetch;
    PCoreFreeFn freefn;
    PCoreResolveUrlFn resolve;
    void *pw;
    const char *document_url;
    pcore_script_cache *cache;
    int found;
    int fetched;
    int allow_empty;
    unsigned int flags;
    dom_string *script_name;
    dom_string *src_name;
    dom_string *type_name;
    dom_string *async_name;
} pcore_script_fetch_ctx;

static int pcore_script_type_is_classic_js(const char *data, size_t len)
{
    static const char *const k_classic_types[] = {
        "application/ecmascript",
        "application/javascript",
        "application/x-ecmascript",
        "application/x-javascript",
        "text/ecmascript",
        "text/javascript",
        "text/javascript1.0",
        "text/javascript1.1",
        "text/javascript1.2",
        "text/javascript1.3",
        "text/javascript1.4",
        "text/javascript1.5",
        "text/jscript",
        "text/livescript",
        "text/x-ecmascript",
        "text/x-javascript"
    };
    size_t start;
    size_t end;
    size_t mime_len;
    unsigned int i;

    if (data == NULL || len == 0) {
        return 1;
    }
    start = 0;
    while (start < len && (data[start] == ' ' || data[start] == '\t' ||
            data[start] == '\r' || data[start] == '\n' ||
            data[start] == '\f')) {
        start++;
    }
    end = start;
    while (end < len && data[end] != ';') {
        end++;
    }
    while (end > start && (data[end - 1] == ' ' || data[end - 1] == '\t' ||
            data[end - 1] == '\r' || data[end - 1] == '\n' ||
            data[end - 1] == '\f')) {
        end--;
    }
    mime_len = end - start;
    if (mime_len == 0) {
        return 1;
    }
    for (i = 0; i < sizeof(k_classic_types) / sizeof(k_classic_types[0]); i++) {
        const char *cand = k_classic_types[i];
        size_t j;

        if (strlen(cand) != mime_len) {
            continue;
        }
        for (j = 0; j < mime_len; j++) {
            unsigned char c = (unsigned char) data[start + j];
            if (c >= 'A' && c <= 'Z') {
                c = (unsigned char) (c + ('a' - 'A'));
            }
            if (c != (unsigned char) cand[j]) {
                break;
            }
        }
        if (j == mime_len) {
            return 1;
        }
    }
    return 0;
}

static void pcore_fetch_script_url(pcore_script_fetch_ctx *sc,
        const char *reference_data, size_t reference_len)
{
    char reference[1024];
    char url[2048];
    char *data;
    const char *resolved;
    int len;
    int copy_len;
    pcore_script_resource *cached;

    if (sc == NULL || reference_data == NULL || reference_len == 0) {
        return;
    }
    sc->found++;
    if (reference_len >= sizeof(reference)) {
        return;
    }
    copy_len = (int) reference_len;
    memcpy(reference, reference_data, (size_t) copy_len);
    reference[copy_len] = '\0';
    url[0] = '\0';
    resolved = reference;
    if (sc->resolve != NULL && sc->document_url != NULL) {
        if (sc->resolve(sc->pw, sc->document_url, reference,
                url, (int) sizeof(url)) != 0) {
            return;
        }
        resolved = url;
    }
    if (resolved == NULL || resolved[0] == '\0') {
        return;
    }
    cached = pcore_script_cache_find(sc->cache, resolved);
    if (cached != NULL) {
        if (cached->len > 0 || sc->allow_empty) sc->fetched++;
        return;
    }
    data = NULL;
    len = 0;
    if (sc->fetch != NULL &&
            sc->fetch(sc->pw, resolved, &data, &len) == 0 &&
            data != NULL && (len > 0 || (len == 0 && sc->allow_empty))) {
        if (pcore_script_cache_store(sc->cache, resolved, data, len) == 0) {
            sc->fetched++;
        }
    }
    if (data != NULL && sc->freefn != NULL) {
        sc->freefn(sc->pw, data);
    }
}

static void pcore_fetch_scripts_walk(pcore_script_fetch_ctx *sc,
        dom_node *node)
{
    dom_node_type type;
    dom_exception err;
    dom_node *child;
    dom_node *next;
    dom_string *name;
    dom_string *src;
    const char *src_data;
    size_t src_len;
    bool is_script;

    name = NULL;
    src = NULL;
    is_script = false;
    err = dom_node_get_node_type(node, &type);
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        err = dom_node_get_node_name(node, &name);
        if (err == DOM_NO_ERR && name != NULL) {
            is_script = dom_string_caseless_isequal(name,
                    sc->script_name);
            dom_string_unref(name);
            name = NULL;
        }
        if (is_script) {
            int classic_script = 1;
            bool skip_async = false;
            if (sc->type_name != NULL) {
                dom_string *script_type = NULL;
                if (dom_element_get_attribute(node, sc->type_name,
                        &script_type) == DOM_NO_ERR && script_type != NULL) {
                    classic_script = pcore_script_type_is_classic_js(
                            dom_string_data(script_type),
                            dom_string_byte_length(script_type));
                    dom_string_unref(script_type);
                }
            }
            if (classic_script &&
                    (sc->flags & PCORE_FETCH_SCRIPTS_SKIP_ASYNC) != 0 &&
                    sc->async_name != NULL) {
                if (dom_element_has_attribute(node, sc->async_name,
                        &skip_async) != DOM_NO_ERR) {
                    skip_async = false;
                }
            }
            if (classic_script && !skip_async &&
                    dom_element_get_attribute(node, sc->src_name, &src) ==
                    DOM_NO_ERR && src != NULL) {
                src_data = dom_string_data(src);
                src_len = dom_string_byte_length(src);
                if (src_data != NULL && src_len > 0) {
                    pcore_fetch_script_url(sc, src_data, src_len);
                }
                dom_string_unref(src);
            }
            return;   /* Inline script text is not a resource. */
        }
    }

    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        pcore_fetch_scripts_walk(sc, child);
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

static int pcore_fetch_script_resources(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found, int *out_fetched, int allow_empty,
        unsigned int flags);

PCORE_API int PCore_FetchScriptResources(HANDLE hDoc, PCoreFetchFn fetch,
        PCoreFreeFn freefn, void *pw_fetch, int *out_found, int *out_fetched)
{
    return PCore_FetchScriptResourcesEx(hDoc, NULL, NULL, fetch, freefn,
            pw_fetch, out_found, out_fetched);
}

PCORE_API int PCore_FetchScriptResourcesEx(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found, int *out_fetched)
{
    return pcore_fetch_script_resources(hDoc, document_url, resolve, fetch,
            freefn, pw_fetch, out_found, out_fetched, 0, 0U);
}

PCORE_API int PCore_FetchScriptResourcesEx2(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found, int *out_fetched)
{
    return pcore_fetch_script_resources(hDoc, document_url, resolve, fetch,
            freefn, pw_fetch, out_found, out_fetched, 1, 0U);
}

PCORE_API int PCore_FetchScriptResourcesEx3(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        unsigned int flags, int *out_found, int *out_fetched)
{
    return pcore_fetch_script_resources(hDoc, document_url, resolve, fetch,
            freefn, pw_fetch, out_found, out_fetched, 1, flags);
}

typedef struct pcore_prefetch_css_ctx {
    PCoreFetchFn fetch;
    PCoreFreeFn freefn;
    PCoreResolveUrlFn resolve;
    void *pw;
    const char *document_url;
    int found;
    dom_string *link_name;
    dom_string *rel_name;
    dom_string *href_name;
    dom_string *disabled_name;
} pcore_prefetch_css_ctx;

static void pcore_prefetch_css_walk(pcore_prefetch_css_ctx *pc, dom_node *node)
{
    dom_node_type type;
    dom_exception err;
    dom_node *child;
    dom_node *next;
    dom_string *name;

    err = dom_node_get_node_type(node, &type);
    if (err == DOM_NO_ERR && type == DOM_ELEMENT_NODE) {
        bool is_link = false;

        name = NULL;
        if (dom_node_get_node_name(node, &name) == DOM_NO_ERR && name != NULL) {
            is_link = dom_string_caseless_isequal(name, pc->link_name);
            dom_string_unref(name);
        }
        if (is_link) {
            dom_string *rel = NULL;
            dom_string *href = NULL;
            bool is_sheet = false;
            bool is_disabled = false;

            if (pc->disabled_name != NULL &&
                    dom_element_has_attribute(node, pc->disabled_name,
                    &is_disabled) != DOM_NO_ERR) {
                is_disabled = false;
            }
            if (is_disabled) {
                return;
            }
            if (dom_element_get_attribute(node, pc->rel_name, &rel) ==
                    DOM_NO_ERR && rel != NULL) {
                is_sheet = pcore_rel_has_token(rel, "stylesheet") &&
                        !pcore_rel_has_token(rel, "alternate");
                dom_string_unref(rel);
            }
            if (is_sheet &&
                    dom_element_get_attribute(node, pc->href_name, &href) ==
                    DOM_NO_ERR && href != NULL) {
                const char *hu8 = dom_string_data(href);
                size_t hl = dom_string_byte_length(href);
                if (hu8 != NULL && hl > 0 && hl < 1024U) {
                    char *ref_buf = (char *) malloc(hl + 1U);
                    char *url_buf = (char *) malloc(2048U);
                    if (ref_buf != NULL && url_buf != NULL) {
                        const char *resolved;
                        char *data = NULL;
                        int len = 0;

                        memcpy(ref_buf, hu8, hl);
                        ref_buf[hl] = '\0';
                        url_buf[0] = '\0';
                        resolved = ref_buf;
                        if (pc->resolve != NULL && pc->document_url != NULL) {
                            if (pc->resolve(pc->pw, pc->document_url, ref_buf,
                                    url_buf, 2048) == 0) {
                                resolved = url_buf;
                            } else {
                                resolved = NULL;
                            }
                        }
                        if (resolved != NULL && resolved[0] != '\0') {
                            pc->found++;
                            if (pc->fetch != NULL) {
                                (void) pc->fetch(pc->pw, resolved, &data, &len);
                                if (data != NULL && pc->freefn != NULL) {
                                    pc->freefn(pc->pw, data);
                                }
                            }
                        }
                    }
                    free(ref_buf);
                    free(url_buf);
                }
                dom_string_unref(href);
            }
            return;
        }
    }

    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        pcore_prefetch_css_walk(pc, child);
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

PCORE_API int PCore_PrefetchStylesheetResources(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found)
{
    dom_document *doc;
    dom_node *root;
    pcore_prefetch_css_ctx pc;
    int rc;

    if (out_found != NULL) {
        *out_found = 0;
    }
    doc = (dom_document *) hDoc;
    if (doc == NULL) {
        return 1;
    }
    memset(&pc, 0, sizeof(pc));
    pc.fetch = fetch;
    pc.freefn = freefn;
    pc.resolve = resolve;
    pc.pw = pw_fetch;
    pc.document_url = document_url;
    root = NULL;
    rc = 1;
    dom_string_create((const uint8_t *) "link", 4, &pc.link_name);
    dom_string_create((const uint8_t *) "rel", 3, &pc.rel_name);
    dom_string_create((const uint8_t *) "href", 4, &pc.href_name);
    dom_string_create((const uint8_t *) "disabled", 8, &pc.disabled_name);
    if (pc.link_name == NULL || pc.rel_name == NULL || pc.href_name == NULL) {
        goto cleanup;
    }
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }
    pcore_prefetch_css_walk(&pc, root);
    if (out_found != NULL) {
        *out_found = pc.found;
    }
    rc = 0;

cleanup:
    if (root != NULL) dom_node_unref(root);
    if (pc.link_name != NULL) dom_string_unref(pc.link_name);
    if (pc.rel_name != NULL) dom_string_unref(pc.rel_name);
    if (pc.href_name != NULL) dom_string_unref(pc.href_name);
    if (pc.disabled_name != NULL) dom_string_unref(pc.disabled_name);
    return rc;
}

static int pcore_fetch_script_resources(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found, int *out_fetched, int allow_empty,
        unsigned int flags)
{
    dom_document *doc;
    dom_node *root;
    pcore_script_fetch_ctx sc;
    int rc;

    if (out_found != NULL) {
        *out_found = 0;
    }
    if (out_fetched != NULL) {
        *out_fetched = 0;
    }
    doc = (dom_document *) hDoc;
    if (doc == NULL) {
        return 1;
    }

    memset(&sc, 0, sizeof(sc));
    sc.fetch = fetch;
    sc.freefn = freefn;
    sc.resolve = resolve;
    sc.pw = pw_fetch;
    sc.document_url = document_url;
    sc.allow_empty = allow_empty;
    sc.flags = flags;
    sc.cache = pcore_script_cache_get(doc, 1);
    sc.script_name = NULL;
    sc.src_name = NULL;
    sc.type_name = NULL;
    sc.async_name = NULL;
    root = NULL;
    rc = 1;
    if (sc.cache == NULL) {
        goto cleanup;
    }
    dom_string_create((const uint8_t *) "script", 6, &sc.script_name);
    dom_string_create((const uint8_t *) "src", 3, &sc.src_name);
    dom_string_create((const uint8_t *) "type", 4, &sc.type_name);
    if ((flags & PCORE_FETCH_SCRIPTS_SKIP_ASYNC) != 0) {
        dom_string_create((const uint8_t *) "async", 5, &sc.async_name);
    }
    if (sc.script_name == NULL || sc.src_name == NULL) {
        goto cleanup;
    }
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }
    pcore_fetch_scripts_walk(&sc, root);
    if (out_found != NULL) {
        *out_found = sc.found;
    }
    if (out_fetched != NULL) {
        *out_fetched = sc.fetched;
    }
    rc = 0;

cleanup:
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (sc.script_name != NULL) {
        dom_string_unref(sc.script_name);
    }
    if (sc.src_name != NULL) {
        dom_string_unref(sc.src_name);
    }
    if (sc.type_name != NULL) {
        dom_string_unref(sc.type_name);
    }
    if (sc.async_name != NULL) {
        dom_string_unref(sc.async_name);
    }
    return rc;
}

PCORE_API int PCore_GetScriptResourceCount(HANDLE hDoc)
{
    pcore_script_cache *cache;

    if (hDoc == NULL) {
        return -1;
    }
    cache = pcore_script_cache_get((dom_document *) hDoc, 0);
    return (cache != NULL) ? cache->count : 0;
}

PCORE_API int PCore_GetScriptResource(HANDLE hDoc, unsigned int index,
        PCoreScriptResourceInfo *out_info, char *url, int url_capacity,
        const char **out_data)
{
    pcore_script_cache *cache;
    pcore_script_resource *entry;
    size_t url_len;
    int copy_len;

    if (out_info != NULL) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (out_data != NULL) {
        *out_data = NULL;
    }
    if (hDoc == NULL) {
        return 1;
    }
    cache = pcore_script_cache_get((dom_document *) hDoc, 0);
    entry = pcore_script_cache_at(cache, index);
    if (entry == NULL) {
        return 1;
    }
    url_len = strlen(entry->url);
    if (url != NULL && url_capacity > 0) {
        copy_len = (url_len < (size_t) (url_capacity - 1)) ?
                (int) url_len : url_capacity - 1;
        memcpy(url, entry->url, (size_t) copy_len);
        url[copy_len] = '\0';
    }
    if (out_info != NULL) {
        out_info->available = (entry->data != NULL && entry->len >= 0);
        out_info->url_bytes = (int) url_len;
        out_info->data_bytes = entry->len;
    }
    if (out_data != NULL) {
        *out_data = entry->data;
    }
    return 0;
}

typedef struct pcore_inline_script_scan {
    unsigned int target;
    unsigned int count;
    int found;
    dom_string *script_name;
    dom_string *src_name;
    dom_string *type_name;
    dom_string *source;
    dom_string *mime_type;
} pcore_inline_script_scan;

static void pcore_inline_script_walk(pcore_inline_script_scan *scan,
        dom_node *node)
{
    dom_node_type node_type;
    dom_node *child;
    dom_node *next;
    dom_string *name;
    dom_string *src;
    dom_string *body;
    bool is_script;

    if (scan == NULL || node == NULL || scan->found) {
        return;
    }
    name = NULL;
    src = NULL;
    body = NULL;
    is_script = false;
    if (dom_node_get_node_type(node, &node_type) == DOM_NO_ERR &&
            node_type == DOM_ELEMENT_NODE &&
            dom_node_get_node_name(node, &name) == DOM_NO_ERR &&
            name != NULL) {
        is_script = dom_string_caseless_isequal(name, scan->script_name);
        dom_string_unref(name);
        name = NULL;
    }
    if (is_script) {
        if (dom_element_get_attribute(node, scan->src_name, &src) ==
                DOM_NO_ERR && src != NULL) {
            if (dom_string_byte_length(src) > 0) {
                dom_string_unref(src);
                return;
            }
            dom_string_unref(src);
            src = NULL;
        }
        if (dom_node_get_text_content(node, &body) == DOM_NO_ERR &&
                body != NULL && dom_string_byte_length(body) > 0) {
            if (scan->count == scan->target) {
                scan->source = body;
                body = NULL;
                if (dom_element_get_attribute(node, scan->type_name,
                        &scan->mime_type) != DOM_NO_ERR) {
                    scan->mime_type = NULL;
                }
                scan->found = 1;
            }
            scan->count++;
        }
        if (body != NULL) {
            dom_string_unref(body);
        }
        return;
    }

    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        pcore_inline_script_walk(scan, child);
        if (scan->found) {
            dom_node_unref(child);
            return;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

static int pcore_inline_script_scan_document(dom_document *doc,
        unsigned int target, pcore_inline_script_scan *scan)
{
    dom_node *root;
    int rc;

    if (doc == NULL || scan == NULL) {
        return 1;
    }
    memset(scan, 0, sizeof(*scan));
    scan->target = target;
    root = NULL;
    rc = 1;
    dom_string_create((const uint8_t *) "script", 6, &scan->script_name);
    dom_string_create((const uint8_t *) "src", 3, &scan->src_name);
    dom_string_create((const uint8_t *) "type", 4, &scan->type_name);
    if (scan->script_name == NULL || scan->src_name == NULL ||
            scan->type_name == NULL) {
        goto cleanup;
    }
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }
    pcore_inline_script_walk(scan, root);
    rc = 0;

cleanup:
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (scan->script_name != NULL) {
        dom_string_unref(scan->script_name);
        scan->script_name = NULL;
    }
    if (scan->src_name != NULL) {
        dom_string_unref(scan->src_name);
        scan->src_name = NULL;
    }
    if (scan->type_name != NULL) {
        dom_string_unref(scan->type_name);
        scan->type_name = NULL;
    }
    return rc;
}

static void pcore_copy_dom_string(dom_string *value, char *buffer,
        int capacity, int *out_bytes)
{
    const char *data;
    size_t length;
    size_t copy_length;

    data = NULL;
    length = 0;
    if (value != NULL) {
        data = dom_string_data(value);
        length = dom_string_byte_length(value);
    }
    if (out_bytes != NULL) {
        *out_bytes = (int) length;
    }
    if (buffer == NULL || capacity <= 0) {
        return;
    }
    copy_length = length;
    if (copy_length > (size_t) (capacity - 1)) {
        copy_length = (size_t) (capacity - 1);
    }
    if (copy_length > 0 && data != NULL) {
        memcpy(buffer, data, copy_length);
    }
    buffer[copy_length] = '\0';
}

static int pcore_interaction_element_id(HANDLE hDoc,
        unsigned int state_flags, char *out_id, int id_capacity,
        int *out_bytes)
{
    dom_node *state_node;
    dom_string *id;
    const char *data;
    size_t length;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (out_id != NULL && id_capacity > 0) {
        out_id[0] = '\0';
    }
    if (hDoc == NULL || out_bytes == NULL || id_capacity < 0 ||
            (state_flags != PCORE_INTERACTION_FOCUS &&
            state_flags != PCORE_INTERACTION_ACTIVE &&
            state_flags != PCORE_INTERACTION_HOVER)) {
        return 1;
    }
    state_node = NULL;
    if (state_flags == PCORE_INTERACTION_FOCUS) {
        pcore_interaction_snapshot((dom_document *) hDoc, &state_node,
                NULL, NULL);
    } else if (state_flags == PCORE_INTERACTION_ACTIVE) {
        pcore_interaction_snapshot((dom_document *) hDoc, NULL,
                &state_node, NULL);
    } else {
        pcore_interaction_snapshot((dom_document *) hDoc, NULL, NULL,
                &state_node);
    }
    if (state_node == NULL) {
        return 1;
    }
    id = NULL;
    if (dom_html_element_get_id(state_node, &id) != DOM_NO_ERR ||
            id == NULL) {
        return 1;
    }
    data = dom_string_data(id);
    length = dom_string_byte_length(id);
    if (data == NULL || length == 0 || length > (size_t) INT_MAX) {
        dom_string_unref(id);
        return 1;
    }
    *out_bytes = (int) length;
    if (out_id == NULL || id_capacity == 0) {
        dom_string_unref(id);
        return 0;
    }
    if (length >= (size_t) id_capacity) {
        dom_string_unref(id);
        return 2;
    }
    memcpy(out_id, data, length);
    out_id[length] = '\0';
    dom_string_unref(id);
    return 0;
}

PCORE_API int PCore_InteractionFocusElementId(HANDLE hDoc,
        char *out_id, int id_capacity, int *out_bytes)
{
    return pcore_interaction_element_id(hDoc, PCORE_INTERACTION_FOCUS,
            out_id, id_capacity, out_bytes);
}

PCORE_API int PCore_InteractionStateElementId(HANDLE hDoc,
        unsigned int state_flags, char *out_id, int id_capacity,
        int *out_bytes)
{
    return pcore_interaction_element_id(hDoc, state_flags, out_id,
            id_capacity, out_bytes);
}

PCORE_API int PCore_GetInlineScriptCount(HANDLE hDoc)
{
    pcore_inline_script_scan scan;

    if (pcore_inline_script_scan_document((dom_document *) hDoc,
            (unsigned int) -1, &scan) != 0) {
        return -1;
    }
    return (int) scan.count;
}

PCORE_API int PCore_GetInlineScript(HANDLE hDoc, unsigned int index,
        PCoreInlineScriptInfo *out_info, char *source, int source_capacity,
        char *type, int type_capacity)
{
    pcore_inline_script_scan scan;
    int source_bytes;
    int type_bytes;

    if (out_info != NULL) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (source != NULL && source_capacity > 0) {
        source[0] = '\0';
    }
    if (type != NULL && type_capacity > 0) {
        type[0] = '\0';
    }
    if (pcore_inline_script_scan_document((dom_document *) hDoc,
            index, &scan) != 0 || !scan.found || scan.source == NULL) {
        return 1;
    }
    source_bytes = 0;
    type_bytes = 0;
    pcore_copy_dom_string(scan.source, source, source_capacity,
            &source_bytes);
    pcore_copy_dom_string(scan.mime_type, type, type_capacity, &type_bytes);
    if (out_info != NULL) {
        out_info->source_bytes = source_bytes;
        out_info->type_bytes = type_bytes;
    }
    dom_string_unref(scan.source);
    if (scan.mime_type != NULL) {
        dom_string_unref(scan.mime_type);
    }
    return 0;
}

typedef struct pcore_script_sequence_scan {
    unsigned int target;
    unsigned int count;
    int found;
    int kind;
    dom_element *element;
    dom_string *script_name;
    dom_string *src_name;
    dom_string *type_name;
    dom_string *source;
    dom_string *reference;
    dom_string *mime_type;
} pcore_script_sequence_scan;

static void pcore_script_sequence_walk(
        pcore_script_sequence_scan *scan, dom_node *node)
{
    dom_node_type node_type;
    dom_node *child;
    dom_node *next;
    dom_string *name;
    dom_string *src;
    dom_string *body;
    dom_string *selected;
    int selected_kind;
    bool is_script;

    if (scan == NULL || node == NULL || scan->found) {
        return;
    }
    name = NULL;
    src = NULL;
    body = NULL;
    selected = NULL;
    selected_kind = 0;
    is_script = false;
    if (dom_node_get_node_type(node, &node_type) == DOM_NO_ERR &&
            node_type == DOM_ELEMENT_NODE &&
            dom_node_get_node_name(node, &name) == DOM_NO_ERR &&
            name != NULL) {
        is_script = dom_string_caseless_isequal(name,
                scan->script_name);
        dom_string_unref(name);
        name = NULL;
    }
    if (is_script) {
        if (dom_element_get_attribute(node, scan->src_name, &src) ==
                DOM_NO_ERR && src != NULL &&
                dom_string_byte_length(src) > 0) {
            selected = src;
            src = NULL;
            selected_kind = 2;
        } else if (dom_node_get_text_content(node, &body) == DOM_NO_ERR &&
                body != NULL && dom_string_byte_length(body) > 0) {
            selected = body;
            body = NULL;
            selected_kind = 1;
        }
        if (selected != NULL) {
            if (scan->count == scan->target) {
                scan->kind = selected_kind;
                scan->element = (dom_element *) dom_node_ref(node);
                if (selected_kind == 1) {
                    scan->source = selected;
                } else {
                    scan->reference = selected;
                }
                selected = NULL;
                if (dom_element_get_attribute(node, scan->type_name,
                        &scan->mime_type) != DOM_NO_ERR) {
                    scan->mime_type = NULL;
                }
                scan->found = 1;
            }
            scan->count++;
        }
        if (selected != NULL) {
            dom_string_unref(selected);
        }
        if (src != NULL) {
            dom_string_unref(src);
        }
        if (body != NULL) {
            dom_string_unref(body);
        }
        return;
    }

    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return;
    }
    while (child != NULL) {
        pcore_script_sequence_walk(scan, child);
        if (scan->found) {
            dom_node_unref(child);
            return;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return;
        }
        dom_node_unref(child);
        child = next;
    }
}

static int pcore_script_sequence_scan_document(dom_document *doc,
        unsigned int target, pcore_script_sequence_scan *scan)
{
    dom_node *root;
    int rc;

    if (doc == NULL || scan == NULL) {
        return 1;
    }
    memset(scan, 0, sizeof(*scan));
    scan->target = target;
    root = NULL;
    rc = 1;
    dom_string_create((const uint8_t *) "script", 6, &scan->script_name);
    dom_string_create((const uint8_t *) "src", 3, &scan->src_name);
    dom_string_create((const uint8_t *) "type", 4, &scan->type_name);
    if (scan->script_name == NULL || scan->src_name == NULL ||
            scan->type_name == NULL) {
        goto cleanup;
    }
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }
    pcore_script_sequence_walk(scan, root);
    rc = 0;

cleanup:
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (scan->script_name != NULL) {
        dom_string_unref(scan->script_name);
        scan->script_name = NULL;
    }
    if (scan->src_name != NULL) {
        dom_string_unref(scan->src_name);
        scan->src_name = NULL;
    }
    if (scan->type_name != NULL) {
        dom_string_unref(scan->type_name);
        scan->type_name = NULL;
    }
    return rc;
}

static void pcore_script_sequence_release(
        pcore_script_sequence_scan *scan)
{
    if (scan == NULL) {
        return;
    }
    if (scan->source != NULL) {
        dom_string_unref(scan->source);
        scan->source = NULL;
    }
    if (scan->reference != NULL) {
        dom_string_unref(scan->reference);
        scan->reference = NULL;
    }
    if (scan->mime_type != NULL) {
        dom_string_unref(scan->mime_type);
        scan->mime_type = NULL;
    }
    if (scan->element != NULL) {
        dom_node_unref((dom_node *) scan->element);
        scan->element = NULL;
    }
}

PCORE_API int PCore_GetScriptCount(HANDLE hDoc)
{
    pcore_script_sequence_scan scan;

    if (pcore_script_sequence_scan_document((dom_document *) hDoc,
            (unsigned int) -1, &scan) != 0) {
        return -1;
    }
    return (int) scan.count;
}

PCORE_API int PCore_GetScriptFlags(HANDLE hDoc, unsigned int index,
        unsigned int *out_flags)
{
    pcore_script_sequence_scan scan;
    dom_string *async_name;
    dom_string *defer_name;
    bool has_async;
    bool has_defer;
    unsigned int flags;

    if (out_flags == NULL) {
        return 1;
    }
    *out_flags = 0U;
    memset(&scan, 0, sizeof(scan));
    if (pcore_script_sequence_scan_document((dom_document *) hDoc,
            index, &scan) != 0 || !scan.found || scan.element == NULL) {
        pcore_script_sequence_release(&scan);
        return 1;
    }
    flags = 0U;
    async_name = NULL;
    defer_name = NULL;
    has_async = false;
    has_defer = false;
    if (dom_string_create((const uint8_t *) "async", 5, &async_name) ==
            DOM_NO_ERR && async_name != NULL) {
        if (dom_element_has_attribute(scan.element, async_name,
                &has_async) == DOM_NO_ERR && has_async) {
            flags |= PCORE_SCRIPT_FLAG_ASYNC;
        }
        dom_string_unref(async_name);
    }
    if (dom_string_create((const uint8_t *) "defer", 5, &defer_name) ==
            DOM_NO_ERR && defer_name != NULL) {
        if (dom_element_has_attribute(scan.element, defer_name,
                &has_defer) == DOM_NO_ERR && has_defer) {
            flags |= PCORE_SCRIPT_FLAG_DEFER;
        }
        dom_string_unref(defer_name);
    }
    pcore_script_sequence_release(&scan);
    *out_flags = flags;
    return 0;
}

PCORE_API int PCore_GetScript(HANDLE hDoc, unsigned int index,
        const char *document_url, PCoreResolveUrlFn resolve, void *pw,
        PCoreScriptInfo *out_info, char *source, int source_capacity,
        char *url, int url_capacity, char *type, int type_capacity,
        const char **out_data)
{
    pcore_script_sequence_scan scan;
    pcore_script_cache *cache;
    pcore_script_resource *entry;
    const char *reference_data;
    const char *resolved_url;
    char *reference;
    char resolved[2048];
    size_t reference_len;
    int source_bytes;
    int url_bytes;
    int type_bytes;

    if (out_info != NULL) {
        memset(out_info, 0, sizeof(*out_info));
    }
    if (source != NULL && source_capacity > 0) {
        source[0] = '\0';
    }
    if (url != NULL && url_capacity > 0) {
        url[0] = '\0';
    }
    if (type != NULL && type_capacity > 0) {
        type[0] = '\0';
    }
    if (out_data != NULL) {
        *out_data = NULL;
    }
    if (pcore_script_sequence_scan_document((dom_document *) hDoc,
            index, &scan) != 0 || !scan.found) {
        return 1;
    }
    source_bytes = 0;
    url_bytes = 0;
    type_bytes = 0;
    cache = NULL;
    entry = NULL;
    reference = NULL;
    if (scan.kind == 1) {
        pcore_copy_dom_string(scan.source, source, source_capacity,
                &source_bytes);
    } else if (scan.reference != NULL) {
        reference_data = dom_string_data(scan.reference);
        reference_len = dom_string_byte_length(scan.reference);
        reference = (char *) malloc(reference_len + 1);
        if (reference == NULL) {
            pcore_script_sequence_release(&scan);
            return 1;
        }
        memcpy(reference, reference_data, reference_len);
        reference[reference_len] = '\0';
        resolved[0] = '\0';
        resolved_url = reference;
        if (resolve != NULL && document_url != NULL) {
            if (resolve(pw, document_url, reference, resolved,
                    (int) sizeof(resolved)) == 0) {
                resolved_url = resolved;
            }
        }
        url_bytes = (int) strlen(resolved_url);
        if (url != NULL && url_capacity > 0) {
            if (url_capacity - 1 < url_bytes) {
                memcpy(url, resolved_url, (size_t) (url_capacity - 1));
                url[url_capacity - 1] = '\0';
            } else {
                memcpy(url, resolved_url, (size_t) url_bytes);
                url[url_bytes] = '\0';
            }
        }
        cache = pcore_script_cache_get((dom_document *) hDoc, 0);
        entry = pcore_script_cache_find(cache, resolved_url);
        if (entry != NULL) {
            if (out_data != NULL) {
                *out_data = entry->data;
            }
        }
        free(reference);
    }
    pcore_copy_dom_string(scan.mime_type, type, type_capacity,
            &type_bytes);
    if (out_info != NULL) {
        out_info->kind = scan.kind;
        out_info->available = (entry != NULL && entry->data != NULL &&
                entry->len >= 0);
        out_info->source_bytes = source_bytes;
        out_info->url_bytes = url_bytes;
        out_info->type_bytes = type_bytes;
        out_info->data_bytes = (entry != NULL) ? entry->len : 0;
    }
    pcore_script_sequence_release(&scan);
    return 0;
}

static dom_element *pcore_document_structural_element(dom_document *doc,
        const char *element_id);

static int pcore_contenteditable_utf8_valid(const char *text)
{
    const unsigned char *p;
    unsigned int cp;
    int need;
    int i;

    if (text == NULL) {
        return 0;
    }
    p = (const unsigned char *) text;
    while (*p != 0) {
        if (*p < 0x80) {
            p++;
            continue;
        }
        if (*p >= 0xc2 && *p <= 0xdf) {
            need = 1;
            cp = *p & 0x1f;
        } else if (*p >= 0xe0 && *p <= 0xef) {
            need = 2;
            cp = *p & 0x0f;
        } else if (*p >= 0xf0 && *p <= 0xf4) {
            need = 3;
            cp = *p & 0x07;
        } else {
            return 0;
        }
        for (i = 1; i <= need; i++) {
            if (p[i] == 0 || (p[i] & 0xc0) != 0x80) {
                return 0;
            }
            cp = (cp << 6) | (p[i] & 0x3f);
        }
        if ((need == 2 && cp < 0x800) ||
                (need == 3 && cp < 0x10000) ||
                (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) {
            return 0;
        }
        p += need + 1;
    }
    return 1;
}

static dom_element *pcore_element_by_id(dom_document *doc,
        const char *element_id)
{
    dom_string *id;
    dom_element *element;

    if (doc == NULL || element_id == NULL || element_id[0] == '\0') {
        return NULL;
    }
    if (element_id[0] == '_' && element_id[1] == '_') {
        element = pcore_document_structural_element(doc, element_id);
        if (element != NULL) {
            return element;
        }
    }
    id = NULL;
    element = NULL;
    if (dom_string_create((const uint8_t *) element_id, strlen(element_id),
            &id) != DOM_NO_ERR || id == NULL) {
        return NULL;
    }
    if (dom_document_get_element_by_id(doc, id, &element) != DOM_NO_ERR) {
        element = NULL;
    }
    dom_string_unref(id);
    if (element == NULL) {
        element = pcore_document_structural_element(doc, element_id);
    }
    return element;
}

static int pcore_element_name_is(dom_element *element, const char *name)
{
    dom_string *actual;
    dom_string *expected;
    int same;

    actual = NULL;
    expected = NULL;
    same = 0;
    if (element == NULL || name == NULL ||
            dom_node_get_node_name((dom_node *) element, &actual) !=
                    DOM_NO_ERR || actual == NULL ||
            dom_string_create((const uint8_t *) name, strlen(name),
                    &expected) != DOM_NO_ERR || expected == NULL) {
        if (actual != NULL) { dom_string_unref(actual); }
        if (expected != NULL) { dom_string_unref(expected); }
        return 0;
    }
    same = dom_string_caseless_isequal(actual, expected) ? 1 : 0;
    dom_string_unref(expected);
    dom_string_unref(actual);
    return same;
}

/* Return a retained element for one of the reserved document structure
 * tokens. Real id lookup runs first in pcore_element_by_id(), so an unusual
 * page that happens to use one of these strings as an id keeps its normal
 * getElementById identity. */
static dom_element *pcore_document_structural_element(dom_document *doc,
        const char *element_id)
{
    dom_element *root;
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    const char *wanted;

    if (doc == NULL || element_id == NULL) {
        return NULL;
    }
    if (strcmp(element_id, PCORE_DOCUMENT_ELEMENT_TOKEN) == 0) {
        root = NULL;
        if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR) {
            return NULL;
        }
        return root;
    }
    if (strcmp(element_id, PCORE_DOCUMENT_HEAD_TOKEN) == 0) {
        wanted = "head";
    } else if (strcmp(element_id, PCORE_DOCUMENT_BODY_TOKEN) == 0) {
        wanted = "body";
    } else {
        return NULL;
    }
    root = NULL;
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        return NULL;
    }
    child = NULL;
    if (dom_node_get_first_child((dom_node *) root, &child) != DOM_NO_ERR) {
        dom_node_unref((dom_node *) root);
        return NULL;
    }
    while (child != NULL) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref((dom_node *) root);
            return NULL;
        }
        if (type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) child, wanted)) {
            dom_node_unref((dom_node *) root);
            return (dom_element *) child;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref((dom_node *) root);
            return NULL;
        }
        dom_node_unref(child);
        child = next;
    }
    dom_node_unref((dom_node *) root);
    return NULL;
}

static const char *pcore_document_structural_token(dom_node *node)
{
    dom_node *parent;
    dom_node_type type;
    const char *token;

    if (node == NULL) {
        return NULL;
    }
    parent = NULL;
    if (dom_node_get_parent_node(node, &parent) != DOM_NO_ERR ||
            parent == NULL || dom_node_get_node_type(parent, &type) !=
            DOM_NO_ERR) {
        if (parent != NULL) {
            dom_node_unref(parent);
        }
        return NULL;
    }
    token = NULL;
    if (type == DOM_DOCUMENT_NODE) {
        token = PCORE_DOCUMENT_ELEMENT_TOKEN;
    } else if (type == DOM_ELEMENT_NODE &&
            pcore_element_name_is((dom_element *) parent, "html")) {
        if (pcore_element_name_is((dom_element *) node, "head")) {
            token = PCORE_DOCUMENT_HEAD_TOKEN;
        } else if (pcore_element_name_is((dom_element *) node, "body")) {
            token = PCORE_DOCUMENT_BODY_TOKEN;
        }
    }
    dom_node_unref(parent);
    return token;
}

static int pcore_copy_document_structural_token(dom_node *node, char *value,
        int value_capacity, int *out_bytes)
{
    const char *token;
    size_t length;
    size_t copy_length;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    token = pcore_document_structural_token(node);
    if (token == NULL) {
        return 2;
    }
    length = strlen(token);
    if (out_bytes != NULL) {
        *out_bytes = (int) length;
    }
    if (value == NULL || value_capacity <= 0) {
        return 0;
    }
    copy_length = length;
    if (copy_length > (size_t) (value_capacity - 1)) {
        copy_length = (size_t) (value_capacity - 1);
    }
    if (copy_length > 0) {
        memcpy(value, token, copy_length);
    }
    value[copy_length] = '\0';
    return 0;
}

/* ------------------------------------------------------------------ */
/* bounded script-facing DOM relationships                            */

static int pcore_relation_copy_element_id(dom_node *node, char *value,
        int value_capacity, int *out_bytes)
{
    dom_node_type type;
    dom_namednodemap *attributes;
    dom_string *id_name;
    dom_string *attribute_name;
    dom_string *attribute_text;
    dom_node *attribute;
    dom_ulong length;
    dom_ulong i;
    int found;
    dom_exception err;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (node == NULL || dom_node_get_node_type(node, &type) != DOM_NO_ERR ||
            type != DOM_ELEMENT_NODE) {
        return 1;
    }
    attributes = NULL;
    id_name = NULL;
    attribute_name = NULL;
    attribute = NULL;
    attribute_text = NULL;
    if (dom_string_create((const uint8_t *) "id", 2, &id_name) !=
            DOM_NO_ERR || id_name == NULL ||
            dom_node_get_attributes(node, &attributes) != DOM_NO_ERR ||
            attributes == NULL || dom_namednodemap_get_length(attributes,
            &length) != DOM_NO_ERR) {
        if (id_name != NULL) {
            dom_string_unref(id_name);
        }
        if (attributes != NULL) {
            dom_namednodemap_unref(attributes);
        }
        return 1;
    }
    err = DOM_NO_ERR;
    found = 0;
    for (i = 0; i < length; i++) {
        attribute = NULL;
        attribute_name = NULL;
        if (dom_namednodemap_item(attributes, i, &attribute) != DOM_NO_ERR ||
                attribute == NULL ||
                dom_node_get_node_name(attribute, &attribute_name) !=
                DOM_NO_ERR || attribute_name == NULL) {
            err = DOM_INVALID_STATE_ERR;
            if (attribute_name != NULL) {
                dom_string_unref(attribute_name);
            }
            if (attribute != NULL) {
                dom_node_unref(attribute);
            }
            break;
        }
        if (dom_string_isequal(attribute_name, id_name)) {
            err = dom_node_get_text_content(attribute, &attribute_text);
            found = 1;
            dom_string_unref(attribute_name);
            attribute_name = NULL;
            dom_node_unref(attribute);
            attribute = NULL;
            break;
        }
        dom_string_unref(attribute_name);
        attribute_name = NULL;
        dom_node_unref(attribute);
        attribute = NULL;
    }
    if (attribute_name != NULL) {
        dom_string_unref(attribute_name);
    }
    if (attribute != NULL) {
        dom_node_unref(attribute);
    }
    dom_string_unref(id_name);
    dom_namednodemap_unref(attributes);
    if (err != DOM_NO_ERR) {
        if (attribute_text != NULL) {
            dom_string_unref(attribute_text);
        }
        return 1;
    }
    if (!found || attribute_text == NULL ||
            dom_string_byte_length(attribute_text) == 0) {
        if (attribute_text != NULL) {
            dom_string_unref(attribute_text);
        }
        return pcore_copy_document_structural_token(node, value,
                value_capacity, out_bytes);
    }
    pcore_copy_dom_string(attribute_text, value, value_capacity, out_bytes);
    dom_string_unref(attribute_text);
    return 0;
}

typedef struct pcore_simple_query {
    char text[257];
    char *tag;
    char *id;
    char *classes[128];
    int count;
} pcore_simple_query;

static int pcore_simple_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '\f' || c == '\v';
}

static int pcore_simple_parse(const char *s, pcore_simple_query *q)
{
    int n;
    int start;
    int end;
    int i;
    char kind;
    char *p;

    memset(q, 0, sizeof(*q));
    for (n = 0; n <= 256 && s[n] != '\0'; n++) {}
    if (n == 0 || n > 256) return 2;
    start = 0; end = n;
    while (start < end && pcore_simple_space((unsigned char) s[start])) start++;
    while (end > start && pcore_simple_space((unsigned char) s[end - 1])) end--;
    if (start == end) return 2;
    for (i = start; i < end; i++) {
        if (pcore_simple_space((unsigned char) s[i]) ||
                strchr(",>+~[]:\\\"'()", s[i]) != NULL) return 2;
    }
    memcpy(q->text, s + start, (size_t) (end - start));
    p = q->text;
    if (*p != '#' && *p != '.') {
        q->tag = p;
        while (*p && *p != '#' && *p != '.') p++;
    }
    while (*p) {
        kind = *p; *p++ = '\0';
        if (*p == '\0' || *p == '#' || *p == '.') return 2;
        if (kind == '#') {
            if (q->id != NULL || q->count != 0) return 2;
            q->id = p;
        } else {
            if (q->count >= 128) return 2;
            q->classes[q->count++] = p;
        }
        while (*p && *p != '#' && *p != '.') p++;
    }
    if (q->tag != NULL && strchr(q->tag, '*') != NULL &&
            strcmp(q->tag, "*") != 0) return 2;
    if (q->tag != NULL) {
        for (p = q->tag; *p; p++) {
            /* JS lowercases non-ASCII tags beyond the native ASCII contract. */
            if ((unsigned char) *p >= 128) return 2;
        }
    }
    return 0;
}

/* The existing JS matcher uses /\s+/, which also splits non-HTML whitespace.
 * Cached HTML class tokens containing these bytes must stay on that walker. */
static int pcore_simple_js_class_space(const char *s, size_t n)
{
    size_t i;
    unsigned char a;
    unsigned char b;
    unsigned char c;

    for (i = 0; i < n; i++) {
        a = (unsigned char) s[i];
        if (a == 11) return 1;
        if (i + 1 < n && a == 0xc2 && (unsigned char) s[i + 1] == 0xa0) return 1;
        if (i + 2 >= n) continue;
        b = (unsigned char) s[i + 1]; c = (unsigned char) s[i + 2];
        if ((a == 0xe1 && ((b == 0x9a && c == 0x80) || (b == 0xa0 && c == 0x8e))) ||
                (a == 0xe2 && ((b == 0x80 && ((c >= 0x80 && c <= 0x8a) ||
                c == 0xa8 || c == 0xa9 || c == 0xaf)) || (b == 0x81 && c == 0x9f))) ||
                (a == 0xe3 && b == 0x80 && c == 0x80) ||
                (a == 0xef && b == 0xbb && c == 0xbf)) return 1;
    }
    return 0;
}

static int pcore_simple_match(dom_node *node, pcore_simple_query *q)
{
    dom_string *value;
    lwc_string **classes;
    uint32_t count;
    uint32_t j;
    size_t i;
    size_t length;
    unsigned char a;
    unsigned char b;
    int match;
    int found;
    int k;

    if (q->tag != NULL && strcmp(q->tag, "*") != 0) {
        value = NULL;
        if (dom_node_get_node_name(node, &value) != DOM_NO_ERR ||
                value == NULL) return -1;
        length = strlen(q->tag);
        match = dom_string_byte_length(value) == length;
        for (i = 0; match && i < length; i++) {
            a = (unsigned char) dom_string_data(value)[i];
            b = (unsigned char) q->tag[i];
            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b) match = 0;
        }
        dom_string_unref(value);
        if (!match) return 0;
    }
    if (q->id != NULL) {
        value = NULL;
        if (dom_html_element_get_id(node, &value) != DOM_NO_ERR) return -1;
        match = value != NULL && dom_string_byte_length(value) == strlen(q->id) &&
                memcmp(dom_string_data(value), q->id, strlen(q->id)) == 0;
        if (value != NULL) dom_string_unref(value);
        if (!match) return 0;
    }
    if (q->count == 0) return 1;
    classes = NULL; count = 0;
    if (dom_element_get_classes(node, &classes, &count) != DOM_NO_ERR) return -1;
    match = 1;
    for (j = 0; j < count; j++) {
        if (pcore_simple_js_class_space(lwc_string_data(classes[j]),
                lwc_string_length(classes[j]))) match = -2;
    }
    for (k = 0; match == 1 && k < q->count; k++) {
        found = 0; length = strlen(q->classes[k]);
        for (j = 0; j < count; j++) {
            if (lwc_string_length(classes[j]) == length &&
                    memcmp(lwc_string_data(classes[j]), q->classes[k], length) == 0) {
                found = 1; break;
            }
        }
        if (!found) match = 0;
    }
    for (j = 0; j < count; j++) lwc_string_unref(classes[j]);
    return match;
}

typedef struct pcore_query_frame {
    dom_node *node;
    dom_node *next;
    int entered;
} pcore_query_frame;

PCORE_API int PCore_QuerySimpleSelector(HANDLE hDoc, unsigned long version,
        const char *root_id, const char *selector, int first_only,
        char *out_ids, int out_capacity, int *out_bytes)
{
    pcore_simple_query query;
    pcore_query_frame *stack;
    pcore_query_frame *grown;
    unsigned long *seen;
    unsigned long hash;
    unsigned int slot;
    int identity_sensitive;
    dom_element *root;
    dom_node *child;
    dom_node *sibling;
    dom_string *author_id;
    dom_node_type type;
    char identity[256];
    const char *structural;
    int structural_root;
    int depth;
    int capacity;
    int scope;
    int scoped;
    int visited;
    int matches;
    int bytes;
    int length;
    int rc;
    int match;

    if (out_bytes != NULL) *out_bytes = 0;
    if (out_ids != NULL && out_capacity > 0) out_ids[0] = '\0';
    if (hDoc == NULL || version != PCORE_SIMPLE_QUERY_VERSION || selector == NULL ||
            out_ids == NULL || out_capacity <= 0 || out_bytes == NULL ||
            (first_only != 0 && first_only != 1)) return 1;
    rc = pcore_simple_parse(selector, &query);
    if (rc != 0) return rc;
    scoped = root_id != NULL && root_id[0] != '\0';
    structural_root = scoped && (strcmp(root_id, PCORE_DOCUMENT_ELEMENT_TOKEN) == 0 ||
            strcmp(root_id, PCORE_DOCUMENT_HEAD_TOKEN) == 0 ||
            strcmp(root_id, PCORE_DOCUMENT_BODY_TOKEN) == 0);
    root = NULL;
    if (dom_document_get_document_element((dom_document *) hDoc, &root) != DOM_NO_ERR)
        return 3;
    if (root == NULL) return 0;
    capacity = 16;
    stack = (pcore_query_frame *) calloc((size_t) capacity, sizeof(*stack));
    if (stack == NULL) { dom_node_unref(root); return 3; }
    identity_sensitive = query.count != 0 || (query.tag != NULL &&
            strcmp(query.tag, "*") != 0);
    seen = identity_sensitive ? (unsigned long *) calloc(8192, sizeof(*seen)) : NULL;
    if (identity_sensitive && seen == NULL) {
        dom_node_unref(root); free(stack); return 3;
    }
    depth = 1; stack[0].node = (dom_node *) root;
    scope = scoped ? 0 : 1;
    visited = 0; matches = 0; bytes = 0; rc = 0;
    while (depth > 0) {
        if (!stack[depth - 1].entered) {
            stack[depth - 1].entered = 1;
            if (++visited > PCORE_SIMPLE_QUERY_MAX_NODES || dom_node_get_node_type(stack[depth - 1].node,
                    &type) != DOM_NO_ERR) { rc = 3; break; }
            if (type == DOM_ELEMENT_NODE) {
                length = 0;
                match = pcore_relation_copy_element_id(stack[depth - 1].node,
                        identity, sizeof(identity), &length);
                /* JS identity wrappers read the first node with an author ID.
                 * A repeated identity can make raw tag/class matching disagree.
                 * Hash collisions deliberately fall back too; no false success.
                 * Include nodes before a scoped root, since wrappers are global. */
                if (seen != NULL && match == 0 && length > 0 &&
                        length < (int) sizeof(identity)) {
                    hash = 2166136261UL;
                    for (match = 0; match < length; match++) {
                        hash ^= (unsigned char) identity[match]; hash *= 16777619UL;
                    }
                    if (hash == 0) hash = 1;
                    slot = (unsigned int) (hash & 8191UL);
                    while (seen[slot] != 0 && seen[slot] != hash) slot = (slot + 1) & 8191u;
                    if (seen[slot] == hash) { rc = 2; break; }
                    if (visited >= 8192) { rc = 3; break; }
                    seen[slot] = hash;
                    match = 0;
                }
                structural = NULL;
                if (structural_root) structural = pcore_document_structural_token(stack[depth - 1].node);
                if (scope == 0 && ((structural_root && structural != NULL &&
                        strcmp(structural, root_id) == 0) || (!structural_root && match == 0 &&
                        length < (int) sizeof(identity) && strcmp(identity, root_id) == 0))) scope = depth;
                if (scope > 0 && (!scoped || depth > scope)) {
                    /* Unaddressable nodes cannot be projected by the JS walker.
                     * Reject rather than invent identities or skip descendants. */
                    if (match != 0 || length <= 0 || length >= (int) sizeof(identity) ||
                            memchr(identity, '\n', (size_t) length) != NULL ||
                            memchr(identity, '\0', (size_t) length) != NULL) { rc = 2; break; }
                    author_id = NULL;
                    if (dom_html_element_get_id(stack[depth - 1].node, &author_id) != DOM_NO_ERR) {
                        rc = 3; break;
                    }
                    if (author_id != NULL) {
                        match = memchr(dom_string_data(author_id), '\0',
                                dom_string_byte_length(author_id)) != NULL;
                        dom_string_unref(author_id);
                        if (match) { rc = 2; break; }
                    }
                    match = pcore_simple_match(stack[depth - 1].node, &query);
                    if (match < 0) { rc = match == -2 ? 2 : 3; break; }
                    if (match) {
                        /* docQuery9 returns its structural root wrapper, not
                         * wrap9(authorId), when the document element matches. */
                        if (!scoped && depth == 1 &&
                                strcmp(identity, PCORE_DOCUMENT_ELEMENT_TOKEN) != 0) { rc = 2; break; }
                        if (++matches > PCORE_SIMPLE_QUERY_MAX_MATCHES ||
                                bytes + length + (bytes ? 1 : 0) > PCORE_SIMPLE_QUERY_MAX_BYTES ||
                                bytes + length + (bytes ? 1 : 0) >= out_capacity) { rc = 3; break; }
                        if (bytes) out_ids[bytes++] = '\n';
                        memcpy(out_ids + bytes, identity, (size_t) length);
                        bytes += length; out_ids[bytes] = '\0';
                        if (first_only) break;
                    }
                }
            }
            if (dom_node_get_first_child(stack[depth - 1].node,
                    &stack[depth - 1].next) != DOM_NO_ERR) { rc = 3; break; }
        }
        child = stack[depth - 1].next;
        if (child == NULL) {
            dom_node_unref(stack[depth - 1].node);
            stack[depth - 1].node = NULL;
            if (scoped && depth == scope) { depth--; break; }
            depth--; continue;
        }
        if (depth >= PCORE_SIMPLE_QUERY_MAX_DEPTH) { rc = 3; break; }
        if (depth == capacity) {
            grown = (pcore_query_frame *) realloc(stack,
                    (size_t) (capacity * 2) * sizeof(*stack));
            if (grown == NULL) { rc = 3; break; }
            stack = grown; capacity *= 2;
        }
        sibling = NULL;
        if (dom_node_get_next_sibling(child, &sibling) != DOM_NO_ERR) { rc = 3; break; }
        stack[depth - 1].next = sibling;
        memset(&stack[depth], 0, sizeof(*stack));
        stack[depth++].node = child;
    }
    while (depth > 0) {
        depth--;
        if (stack[depth].next != NULL) dom_node_unref(stack[depth].next);
        if (stack[depth].node != NULL) dom_node_unref(stack[depth].node);
    }
    free(seen); free(stack);
    if (rc != 0) { out_ids[0] = '\0'; return rc; }
    *out_bytes = bytes;
    return 0;
}

static int pcore_relation_copy_node_name(dom_node *node, char *value,
        int value_capacity, int *out_bytes)
{
    dom_node_type type;
    dom_string *name;
    dom_exception err;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (node == NULL || dom_node_get_node_type(node, &type) != DOM_NO_ERR ||
            type != DOM_ELEMENT_NODE) {
        return 1;
    }
    name = NULL;
    err = dom_node_get_node_name(node, &name);
    if (err != DOM_NO_ERR || name == NULL || dom_string_byte_length(name) == 0) {
        if (name != NULL) {
            dom_string_unref(name);
        }
        return 1;
    }
    pcore_copy_dom_string(name, value, value_capacity, out_bytes);
    dom_string_unref(name);
    return 0;
}

static int pcore_relation_child_at(dom_node *node, unsigned int wanted,
        char *value, int value_capacity, int *out_bytes)
{
    dom_nodelist *children;
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    uint32_t length;
    unsigned int index;
    int bytes;
    int err;

    children = NULL;
    if (dom_node_get_child_nodes(node, &children) != DOM_NO_ERR ||
            children == NULL || dom_nodelist_get_length(children,
            &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        return 1;
    }
    child = NULL;
    if (length > 0 && (dom_nodelist_item(children, 0, &child) !=
            DOM_NO_ERR || child == NULL)) {
        dom_nodelist_unref(children);
        return 1;
    }
    dom_nodelist_unref(children);
    index = 0;
    while (child != NULL) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE) {
            bytes = 0;
            err = pcore_relation_copy_element_id(child, NULL, 0, &bytes);
            if (err == 0 && wanted == index) {
                err = pcore_relation_copy_element_id(child, value,
                        value_capacity, out_bytes);
                dom_node_unref(child);
                return err;
            } else if (err == 1) {
                dom_node_unref(child);
                return 1;
            }
            if (err == 0) {
                index++;
            }
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 2;
}

static int pcore_relation_child_count(dom_node *node, int *out_count)
{
    dom_nodelist *children;
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    uint32_t length;
    int count;
    int bytes;
    int err;

    if (out_count == NULL) {
        return 1;
    }
    *out_count = 0;
    children = NULL;
    if (dom_node_get_child_nodes(node, &children) != DOM_NO_ERR ||
            children == NULL || dom_nodelist_get_length(children,
            &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        return 1;
    }
    child = NULL;
    if (length > 0 && (dom_nodelist_item(children, 0, &child) != DOM_NO_ERR ||
            child == NULL)) {
        dom_nodelist_unref(children);
        return 1;
    }
    dom_nodelist_unref(children);
    count = 0;
    while (child != NULL) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE) {
            bytes = 0;
            err = pcore_relation_copy_element_id(child, NULL, 0, &bytes);
            if (err == 0) {
                count++;
            } else if (err == 1) {
                dom_node_unref(child);
                return 1;
            }
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    *out_count = count;
    return 0;
}

static int pcore_relation_sibling(dom_node *node, int previous,
        char *value, int value_capacity, int *out_bytes)
{
    dom_node *sibling;
    dom_node *next;
    dom_node_type type;
    int bytes;
    int err;

    sibling = NULL;
    if ((previous ? dom_node_get_previous_sibling(node, &sibling) :
            dom_node_get_next_sibling(node, &sibling)) != DOM_NO_ERR) {
        return 1;
    }
    while (sibling != NULL) {
        next = NULL;
        if (dom_node_get_node_type(sibling, &type) != DOM_NO_ERR) {
            dom_node_unref(sibling);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE) {
            bytes = 0;
            err = pcore_relation_copy_element_id(sibling, NULL, 0,
                    &bytes);
            if (err == 0) {
                err = pcore_relation_copy_element_id(sibling, value,
                        value_capacity, out_bytes);
                dom_node_unref(sibling);
                return err;
            } else if (err == 1) {
                dom_node_unref(sibling);
                return 1;
            }
        }
        if ((previous ? dom_node_get_previous_sibling(sibling, &next) :
                dom_node_get_next_sibling(sibling, &next)) != DOM_NO_ERR) {
            dom_node_unref(sibling);
            return 1;
        }
        dom_node_unref(sibling);
        sibling = next;
    }
    return 2;
}

static int pcore_relation_parent(dom_node *node, char *value,
        int value_capacity, int *out_bytes)
{
    dom_node *parent;
    dom_node *next;
    dom_node_type type;
    int bytes;
    int err;

    parent = NULL;
    if (dom_node_get_parent_node(node, &parent) != DOM_NO_ERR) {
        return 1;
    }
    while (parent != NULL) {
        next = NULL;
        if (dom_node_get_node_type(parent, &type) != DOM_NO_ERR) {
            dom_node_unref(parent);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE) {
            bytes = 0;
            err = pcore_relation_copy_element_id(parent, NULL, 0, &bytes);
            if (err == 0) {
                err = pcore_relation_copy_element_id(parent, value,
                        value_capacity, out_bytes);
                dom_node_unref(parent);
                return err;
            } else if (err == 1) {
                dom_node_unref(parent);
                return 1;
            }
        }
        if (dom_node_get_parent_node(parent, &next) != DOM_NO_ERR) {
            dom_node_unref(parent);
            return 1;
        }
        dom_node_unref(parent);
        parent = next;
    }
    return 2;
}

static int pcore_relation_is_control(dom_element *element);
static int pcore_relation_is_non_successful_form_element(
        dom_element *element);
static int pcore_relation_is_form_associated_element(dom_element *element);
static int pcore_relation_is_form_element(dom_element *element);
static int pcore_relation_attribute_value(dom_element *element,
        const char *name, dom_string **out_value);
static int pcore_relation_form_associated_owner(dom_document *doc,
        dom_node *node, char *value, int value_capacity, int *out_bytes);
static int pcore_relation_form_associated_owner_is(dom_document *doc,
        dom_node *node, dom_element *wanted_form);

static int pcore_relation_form_owner_is(dom_document *doc, dom_node *node,
        dom_element *wanted_form)
{
    dom_element *explicit_owner;
    dom_node *current;
    dom_node *parent;
    dom_node_type type;
    int has_form_attribute;
    int is_form;
    int result;

    explicit_owner = NULL;
    has_form_attribute = 0;
    if (pcore_relation_is_form_associated_element(
            (dom_element *) node)) {
        return pcore_relation_form_associated_owner_is(doc, node,
                wanted_form);
    }
    if (pcore_relation_is_control((dom_element *) node)) {
        result = pcore_form_control_owner(doc, node, &explicit_owner,
                &has_form_attribute);
        if (result != 0) {
            return 0;
        }
        if (explicit_owner != NULL) {
            result = explicit_owner == wanted_form ? 1 : 0;
            dom_node_unref((dom_node *) explicit_owner);
            return result;
        }
        if (has_form_attribute) {
            return 0;
        }
        return 0;
    }

    current = dom_node_ref(node);
    while (current != NULL) {
        parent = NULL;
        if (dom_node_get_parent_node(current, &parent) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 0;
        }
        dom_node_unref(current);
        current = parent;
        if (current == NULL) {
            break;
        }
        if (dom_node_get_node_type(current, &type) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 0;
        }
        is_form = type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) current, "form");
        if (is_form) {
            if (current == (dom_node *) wanted_form) {
                dom_node_unref(current);
                return 1;
            }
            dom_node_unref(current);
            return 0;
        }
    }
    return 0;
}

static int pcore_relation_is_control(dom_element *element)
{
    return pcore_element_name_is(element, "input") ||
            pcore_element_name_is(element, "select") ||
            pcore_element_name_is(element, "textarea") ||
            pcore_element_name_is(element, "button");
}

static int pcore_relation_is_non_successful_form_element(dom_element *element)
{
    return pcore_element_name_is(element, "fieldset") ||
            pcore_element_name_is(element, "object") ||
            pcore_element_name_is(element, "output");
}

static int pcore_relation_is_form_associated_element(dom_element *element)
{
    return pcore_relation_is_non_successful_form_element(element) ||
            pcore_element_name_is(element, "img");
}

static int pcore_relation_is_form_element(dom_element *element)
{
    return pcore_relation_is_control(element) ||
            pcore_relation_is_non_successful_form_element(element);
}

static int pcore_relation_form_associated_owner_is(dom_document *doc,
        dom_node *node, dom_element *wanted_form)
{
    dom_string *form_value;
    dom_element *candidate;
    dom_node *current;
    dom_node *parent;
    dom_node_type type;
    const char *data;
    int result;

    if (doc == NULL || node == NULL || wanted_form == NULL ||
            !pcore_relation_is_form_associated_element(
                    (dom_element *) node) ||
            !pcore_element_name_is(wanted_form, "form")) {
        return 0;
    }
    form_value = NULL;
    result = pcore_relation_attribute_value((dom_element *) node, "form",
            &form_value);
    if (result == 1) {
        return 0;
    }
    if (result == 0) {
        data = dom_string_data(form_value);
        candidate = NULL;
        if (data != NULL && data[0] != '\0' &&
                dom_document_get_element_by_id(doc, form_value,
                        &candidate) == DOM_NO_ERR && candidate != NULL &&
                pcore_element_name_is(candidate, "form")) {
            result = candidate == wanted_form ? 1 : 0;
        } else {
            result = 0;
        }
        if (candidate != NULL) {
            dom_node_unref((dom_node *) candidate);
        }
        dom_string_unref(form_value);
        return result;
    }

    current = dom_node_ref(node);
    while (current != NULL) {
        parent = NULL;
        if (dom_node_get_parent_node(current, &parent) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 0;
        }
        dom_node_unref(current);
        current = parent;
        if (current == NULL) {
            break;
        }
        if (dom_node_get_node_type(current, &type) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 0;
        }
        if (type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) current, "form")) {
            result = current == (dom_node *) wanted_form ? 1 : 0;
            dom_node_unref(current);
            return result;
        }
    }
    return 0;
}

static int pcore_relation_walk_form_elements(dom_node *node, dom_document *doc,
        dom_element *form, unsigned int wanted, unsigned int *count, char *value,
        int value_capacity, int *out_bytes, int *found)
{
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    int bytes;
    int err;

    if (count == NULL || found == NULL) {
        return 1;
    }
    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return 1;
    }
    while (child != NULL) {
        next = NULL;
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE) {
            if (pcore_relation_is_form_element((dom_element *) child) &&
                    pcore_relation_form_owner_is(doc, child, form)) {
                bytes = 0;
                err = pcore_relation_copy_element_id(child, NULL, 0,
                        &bytes);
                if (err == 0) {
                    if (wanted == (unsigned int) -1 ||
                            *count == wanted) {
                        if (wanted != (unsigned int) -1) {
                            err = pcore_relation_copy_element_id(child, value,
                                    value_capacity, out_bytes);
                            if (err != 0) {
                                dom_node_unref(child);
                                return err;
                            }
                            *found = 1;
                            dom_node_unref(child);
                            return 0;
                        }
                    }
                    (*count)++;
                } else if (err == 1) {
                    dom_node_unref(child);
                    return 1;
                }
            }
            err = pcore_relation_walk_form_elements(child, doc, form, wanted,
                    count, value, value_capacity, out_bytes, found);
            if (err != 0 || *found) {
                dom_node_unref(child);
                return err;
            }
        }
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

static int pcore_relation_form_owner(dom_document *doc, dom_node *node, char *value,
        int value_capacity, int *out_bytes)
{
    dom_element *explicit_owner;
    dom_node *current;
    dom_node *parent;
    dom_node_type type;
    int has_form_attribute;
    int err;

    explicit_owner = NULL;
    has_form_attribute = 0;
    if (pcore_relation_is_form_associated_element(
            (dom_element *) node)) {
        return pcore_relation_form_associated_owner(doc, node, value,
                value_capacity, out_bytes);
    }
    if (pcore_relation_is_control((dom_element *) node)) {
        err = pcore_form_control_owner(doc, node,
                &explicit_owner, &has_form_attribute);
        if (err != 0) {
            return 1;
        }
        if (explicit_owner != NULL) {
            err = pcore_relation_copy_element_id(
                    (dom_node *) explicit_owner, value,
                    value_capacity, out_bytes);
            dom_node_unref((dom_node *) explicit_owner);
            return err == 0 ? 0 : (err == 2 ? 2 : 1);
        }
        if (has_form_attribute) {
            return 2;
        }
        return 2;
    }

    current = dom_node_ref(node);
    while (current != NULL) {
        parent = NULL;
        if (dom_node_get_parent_node(current, &parent) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 1;
        }
        dom_node_unref(current);
        current = parent;
        if (current == NULL) {
            break;
        }
        if (dom_node_get_node_type(current, &type) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) current, "form")) {
            err = pcore_relation_copy_element_id(current, value,
                    value_capacity, out_bytes);
            dom_node_unref(current);
            return err == 0 ? 0 : (err == 2 ? 2 : 1);
        }
    }
    return 2;
}

/* The browser DOM exposes a deliberately bounded label/control association
 * slice.  It is computed from the parsed document on each relation query so
 * attribute changes are observed without introducing a second live DOM cache.
 * Only the labelable controls already represented by the core form bridge are
 * included (input except type=hidden, select, textarea, button and output). */
static int pcore_relation_attribute_value(dom_element *element,
        const char *name, dom_string **out_value)
{
    dom_string *dom_name;
    dom_exception err;

    if (out_value != NULL) {
        *out_value = NULL;
    }
    if (element == NULL || name == NULL || out_value == NULL) {
        return 1;
    }
    dom_name = NULL;
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &dom_name) != DOM_NO_ERR || dom_name == NULL) {
        return 1;
    }
    err = dom_element_get_attribute(element, dom_name, out_value);
    dom_string_unref(dom_name);
    if (err != DOM_NO_ERR) {
        if (*out_value != NULL) {
            dom_string_unref(*out_value);
            *out_value = NULL;
        }
        return 1;
    }
    return (*out_value == NULL) ? 2 : 0;
}

/* The image source-set bridge implements a bounded subset that is useful on
 * the fixed WM6 viewport: homogeneous positive density (x) or width (w)
 * candidates. Width sets use a small source-size evaluator for px/vw/vh and
 * one min/max-width condition per sizes component. Unsupported syntax falls
 * back to the viewport width, while mixed/invalid candidate descriptors never
 * replace a usable src fallback. Parsing is kept local and bounded; no
 * candidate array or URL allocation is proportional to attacker-controlled
 * markup. */
static int pcore_image_source_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static int pcore_image_source_token_equal(const char *data, size_t length,
        const char *literal)
{
    size_t i;
    size_t literal_length;
    char c;

    if (data == NULL || literal == NULL) {
        return 0;
    }
    literal_length = strlen(literal);
    if (length != literal_length) {
        return 0;
    }
    for (i = 0; i < length; i++) {
        c = data[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char) (c + ('a' - 'A'));
        }
        if (c != literal[i]) {
            return 0;
        }
    }
    return 1;
}

static void pcore_image_source_trim(const char *data, size_t *start,
        size_t *end)
{
    if (data == NULL || start == NULL || end == NULL) {
        return;
    }
    while (*start < *end && pcore_image_source_space(data[*start])) {
        (*start)++;
    }
    while (*end > *start && pcore_image_source_space(data[*end - 1])) {
        (*end)--;
    }
}

static int pcore_image_source_copy(const char *data, size_t length,
        char *out_url, int url_capacity, int *out_bytes)
{
    size_t copy_length;

    if (out_bytes != NULL) {
        *out_bytes = (length > (size_t) INT_MAX) ? INT_MAX :
                (int) length;
    }
    if (out_url == NULL || url_capacity <= 0) {
        return 0;
    }
    copy_length = length;
    if (copy_length > (size_t) (url_capacity - 1)) {
        copy_length = (size_t) (url_capacity - 1);
    }
    if (copy_length > 0 && data != NULL) {
        memcpy(out_url, data, copy_length);
    }
    out_url[copy_length] = '\0';
    return 0;
}

static int pcore_image_source_density(const char *data, size_t length,
        int *out_density)
{
    size_t i;
    int whole;
    int fraction;
    int fraction_digits;
    int seen_digit;
    int seen_dot;
    int extra_nonzero;
    char c;

    if (out_density != NULL) {
        *out_density = 0;
    }
    if (data == NULL || out_density == NULL || length < 2 ||
            (data[length - 1] != 'x' && data[length - 1] != 'X')) {
        return 0;
    }
    whole = 0;
    fraction = 0;
    fraction_digits = 0;
    seen_digit = 0;
    seen_dot = 0;
    extra_nonzero = 0;
    for (i = 0; i + 1 < length; i++) {
        c = data[i];
        if (c == '.') {
            if (seen_dot) {
                return 0;
            }
            seen_dot = 1;
            continue;
        }
        if (c < '0' || c > '9') {
            return 0;
        }
        seen_digit = 1;
        if (!seen_dot) {
            if (whole > 100) {
                return 0;
            }
            whole = whole * 10 + (c - '0');
            if (whole > 100) {
                return 0;
            }
        } else if (fraction_digits < 3) {
            fraction = fraction * 10 + (c - '0');
            fraction_digits++;
        } else if (c != '0') {
            extra_nonzero = 1;
        }
    }
    if (!seen_digit || (seen_dot && fraction_digits == 0) ||
            extra_nonzero) {
        return 0;
    }
    while (fraction_digits < 3) {
        fraction *= 10;
        fraction_digits++;
    }
    if (whole == 0 && fraction == 0) {
        return 0;
    }
    *out_density = whole * 1000 + fraction;
    return *out_density > 0 && *out_density <= 100000;
}

static int pcore_image_source_width(const char *data, size_t length,
        int *out_width)
{
    size_t i;
    int value;
    int digit;

    if (out_width != NULL) {
        *out_width = 0;
    }
    if (data == NULL || out_width == NULL || length < 2 ||
            (data[length - 1] != 'w' && data[length - 1] != 'W')) {
        return 0;
    }
    value = 0;
    for (i = 0; i + 1 < length; i++) {
        if (data[i] < '0' || data[i] > '9') {
            return 0;
        }
        digit = data[i] - '0';
        if (value > (PCORE_IMAGE_SOURCE_MAX_CSS_PX - digit) / 10) {
            return 0;
        }
        value = value * 10 + digit;
    }
    if (value <= 0 || value > PCORE_IMAGE_SOURCE_MAX_CSS_PX) {
        return 0;
    }
    *out_width = value;
    return 1;
}

/* Parse a non-negative CSS number into thousandths without using the WM6
 * CRT's locale-sensitive floating-point parser. At most three fractional
 * digits are retained; further digits must be zero. */
static int pcore_image_source_number_milli(const char *data, size_t start,
        size_t end, int *out_milli)
{
    size_t i;
    int whole;
    int fraction;
    int fraction_digits;
    int seen_digit;
    int seen_dot;
    int extra_nonzero;
    int digit;

    if (out_milli != NULL) {
        *out_milli = 0;
    }
    if (data == NULL || out_milli == NULL || start >= end) {
        return 0;
    }
    whole = 0;
    fraction = 0;
    fraction_digits = 0;
    seen_digit = 0;
    seen_dot = 0;
    extra_nonzero = 0;
    for (i = start; i < end; i++) {
        if (data[i] == '.') {
            if (seen_dot) {
                return 0;
            }
            seen_dot = 1;
            continue;
        }
        if (data[i] < '0' || data[i] > '9') {
            return 0;
        }
        seen_digit = 1;
        digit = data[i] - '0';
        if (!seen_dot) {
            if (whole > PCORE_IMAGE_SOURCE_MAX_CSS_PX / 10 ||
                    (whole == PCORE_IMAGE_SOURCE_MAX_CSS_PX / 10 &&
                     digit > PCORE_IMAGE_SOURCE_MAX_CSS_PX % 10)) {
                return 0;
            }
            whole = whole * 10 + digit;
        } else if (fraction_digits < 3) {
            fraction = fraction * 10 + digit;
            fraction_digits++;
        } else if (digit != 0) {
            extra_nonzero = 1;
        }
    }
    if (!seen_digit || extra_nonzero || (seen_dot && fraction_digits == 0)) {
        return 0;
    }
    while (fraction_digits < 3) {
        fraction *= 10;
        fraction_digits++;
    }
    if (whole > PCORE_IMAGE_SOURCE_MAX_CSS_PX ||
            whole * 1000 > INT_MAX - fraction) {
        return 0;
    }
    *out_milli = whole * 1000 + fraction;
    return 1;
}

static int pcore_image_source_viewport_width(void)
{
    int value;

    value = (int) (pcore_unit_ctx.viewport_width /
            (1 << CSS_RADIX_POINT));
    if (value < 1) {
        value = 1;
    }
    if (value > PCORE_IMAGE_SOURCE_MAX_CSS_PX) {
        value = PCORE_IMAGE_SOURCE_MAX_CSS_PX;
    }
    return value;
}

static int pcore_image_source_viewport_height(void)
{
    int value;

    value = (int) (pcore_unit_ctx.viewport_height /
            (1 << CSS_RADIX_POINT));
    if (value < 1) {
        value = 1;
    }
    if (value > PCORE_IMAGE_SOURCE_MAX_CSS_PX) {
        value = PCORE_IMAGE_SOURCE_MAX_CSS_PX;
    }
    return value;
}

/* Convert one bounded sizes length to CSS pixels. The caller supplies a
 * trimmed token, so a unit is mandatory; percentages, calc(), auto and other
 * modern syntax are intentionally rejected. */
static int pcore_image_source_length(const char *data, size_t start,
        size_t end, int *out_px)
{
    size_t unit_start;
    int number_milli;
    int value;
    int denominator;
    const char *unit;

    if (out_px != NULL) {
        *out_px = 0;
    }
    if (data == NULL || out_px == NULL) {
        return 0;
    }
    pcore_image_source_trim(data, &start, &end);
    if (end <= start || end - start < 3) {
        return 0;
    }
    unit_start = end - 2;
    if (pcore_image_source_token_equal(data + unit_start, 2, "px")) {
        unit = "px";
    } else if (pcore_image_source_token_equal(data + unit_start, 2,
            "vw")) {
        unit = "vw";
    } else if (pcore_image_source_token_equal(data + unit_start, 2,
            "vh")) {
        unit = "vh";
    } else {
        return 0;
    }
    if (!pcore_image_source_number_milli(data, start, unit_start,
            &number_milli)) {
        return 0;
    }
    if (strcmp(unit, "px") == 0) {
        value = MulDiv(number_milli, 1, 1000);
    } else {
        denominator = 100000;
        value = MulDiv(strcmp(unit, "vw") == 0 ?
                pcore_image_source_viewport_width() :
                pcore_image_source_viewport_height(), number_milli,
                denominator);
    }
    if (value <= 0 || value > PCORE_IMAGE_SOURCE_MAX_CSS_PX) {
        return 0;
    }
    *out_px = value;
    return 1;
}

/* Parse one optional `(min-width|max-width: <length>)` condition. Return 1
 * for a valid condition (with out_match set), 0 for malformed/unsupported
 * input. A caller can distinguish an unconditional component by an empty
 * prefix before invoking this helper. */
static int pcore_image_source_media_condition(const char *data,
        size_t start, size_t end, int *out_match)
{
    size_t inner_start;
    size_t inner_end;
    size_t colon;
    size_t name_start;
    size_t name_end;
    size_t value_start;
    size_t value_end;
    int found_colon;
    int value_px;
    int viewport_width;
    int min_width;

    if (out_match != NULL) {
        *out_match = 0;
    }
    if (data == NULL || out_match == NULL) {
        return 0;
    }
    pcore_image_source_trim(data, &start, &end);
    if (end <= start + 2 || data[start] != '(' || data[end - 1] != ')') {
        return 0;
    }
    inner_start = start + 1;
    inner_end = end - 1;
    pcore_image_source_trim(data, &inner_start, &inner_end);
    colon = inner_start;
    found_colon = 0;
    while (colon < inner_end) {
        if (data[colon] == ':') {
            if (found_colon) {
                return 0;
            }
            found_colon = 1;
            break;
        }
        colon++;
    }
    if (!found_colon) {
        return 0;
    }
    name_start = inner_start;
    name_end = colon;
    value_start = colon + 1;
    value_end = inner_end;
    pcore_image_source_trim(data, &name_start, &name_end);
    pcore_image_source_trim(data, &value_start, &value_end);
    if (name_start >= name_end || value_start >= value_end) {
        return 0;
    }
    if (pcore_image_source_token_equal(data + name_start,
            name_end - name_start, "min-width")) {
        min_width = 1;
    } else if (pcore_image_source_token_equal(data + name_start,
            name_end - name_start, "max-width")) {
        min_width = 0;
    } else {
        return 0;
    }
    if (!pcore_image_source_length(data, value_start, value_end,
            &value_px)) {
        return 0;
    }
    viewport_width = pcore_image_source_viewport_width();
    *out_match = min_width ? viewport_width >= value_px :
            viewport_width <= value_px;
    return 1;
}

/* Resolve a sizes list to a CSS-pixel source size. The first valid matching
 * component wins. If no component matches, the HTML default of 100vw is used
 * (the same safe fallback is used for unsupported syntax). */
static int pcore_image_source_sizes(dom_string *sizes, int *out_px)
{
    const char *data;
    size_t length;
    size_t pos;
    size_t start;
    size_t end;
    size_t comma;
    size_t length_start;
    size_t prefix_start;
    size_t prefix_end;
    int component_count;
    int has_prefix;
    int match;
    int value_px;

    if (out_px != NULL) {
        *out_px = pcore_image_source_viewport_width();
    }
    if (sizes == NULL || out_px == NULL) {
        return 0;
    }
    data = dom_string_data(sizes);
    length = dom_string_byte_length(sizes);
    if (data == NULL || length == 0) {
        return 0;
    }
    pos = 0;
    component_count = 0;
    while (pos < length && component_count <
            PCORE_IMAGE_SIZES_MAX_COMPONENTS) {
        start = pos;
        comma = pos;
        while (comma < length && data[comma] != ',') {
            comma++;
        }
        end = comma;
        pcore_image_source_trim(data, &start, &end);
        if (start < end) {
            length_start = end;
            while (length_start > start &&
                    !pcore_image_source_space(data[length_start - 1])) {
                length_start--;
            }
            prefix_start = start;
            prefix_end = length_start;
            pcore_image_source_trim(data, &prefix_start, &prefix_end);
            has_prefix = prefix_start < prefix_end;
            match = 1;
            if (has_prefix && !pcore_image_source_media_condition(data,
                    prefix_start, prefix_end, &match)) {
                match = 0;
            }
            if (match && pcore_image_source_length(data, length_start,
                    end, &value_px)) {
                *out_px = value_px;
                return 1;
            }
        }
        component_count++;
        if (comma >= length) {
            break;
        }
        pos = comma + 1;
    }
    return 0;
}

/* Read one comma-delimited candidate without allocating. The returned start
 * and end delimit only the URL token; kind is 1 for density (x), 2 for width
 * (w), and 0 for a malformed candidate. The cursor always advances, so a
 * long run of malformed input cannot loop forever. */
static int pcore_image_source_candidate_next(const char *data, size_t length,
        size_t *io_pos, size_t *out_start, size_t *out_end, int *out_kind,
        int *out_value)
{
    size_t pos;
    size_t start;
    size_t end;
    size_t token_start;
    size_t token_end;
    int descriptor_count;
    int descriptor_kind;
    int value;
    int valid;

    if (io_pos == NULL || out_start == NULL || out_end == NULL ||
            out_kind == NULL || out_value == NULL || data == NULL) {
        return 0;
    }
    pos = *io_pos;
    while (pos < length && (pcore_image_source_space(data[pos]) ||
            data[pos] == ',')) {
        pos++;
    }
    if (pos >= length) {
        *io_pos = pos;
        return 0;
    }
    start = pos;
    while (pos < length && !pcore_image_source_space(data[pos]) &&
            data[pos] != ',') {
        pos++;
    }
    end = pos;
    valid = end > start && end - start <
            (size_t) PCORE_IMAGE_SOURCE_MAX_BYTES;
    descriptor_count = 0;
    descriptor_kind = 1;
    value = 1000;
    while (pos < length && data[pos] != ',') {
        while (pos < length && pcore_image_source_space(data[pos])) {
            pos++;
        }
        if (pos >= length || data[pos] == ',') {
            break;
        }
        token_start = pos;
        while (pos < length && !pcore_image_source_space(data[pos]) &&
                data[pos] != ',') {
            pos++;
        }
        token_end = pos;
        descriptor_count++;
        if (descriptor_count != 1) {
            valid = 0;
        } else if (pcore_image_source_density(data + token_start,
                token_end - token_start, &value)) {
            descriptor_kind = 1;
        } else if (pcore_image_source_width(data + token_start,
                token_end - token_start, &value)) {
            descriptor_kind = 2;
        } else {
            valid = 0;
        }
    }
    if (pos < length && data[pos] == ',') {
        pos++;
    }
    *io_pos = pos;
    *out_start = start;
    *out_end = end;
    if (!valid || end <= start || descriptor_count > 1) {
        *out_kind = 0;
        *out_value = 0;
    } else {
        *out_kind = descriptor_kind;
        *out_value = value;
    }
    return 1;
}

static int pcore_image_source_set_select(dom_string *srcset,
        dom_string *sizes, char *out_url, int url_capacity, int *out_bytes)
{
    const char *data;
    size_t length;
    size_t pos;
    size_t start;
    size_t end;
    char best_above[PCORE_IMAGE_SOURCE_MAX_BYTES];
    char best_any[PCORE_IMAGE_SOURCE_MAX_BYTES];
    int kind;
    int value;
    int set_kind;
    int candidate_count;
    int have_any;
    int mixed;
    int have_above;
    int best_above_value;
    int best_any_value;
    int device_dpi;
    int target_density;
    int source_size_px;
    int target_width;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (out_url != NULL && url_capacity > 0) {
        out_url[0] = '\0';
    }
    if (srcset == NULL || out_url == NULL || url_capacity <= 0) {
        return 0;
    }
    data = dom_string_data(srcset);
    length = dom_string_byte_length(srcset);
    if (data == NULL || length == 0) {
        return 0;
    }
    set_kind = 0;
    candidate_count = 0;
    have_any = 0;
    mixed = 0;
    pos = 0;
    while (candidate_count < PCORE_IMAGE_SRCSET_MAX_CANDIDATES &&
            pcore_image_source_candidate_next(data, length, &pos, &start,
            &end, &kind, &value)) {
        if (kind == 0) {
            continue;
        }
        candidate_count++;
        have_any = 1;
        if (set_kind == 0) {
            set_kind = kind;
        } else if (set_kind != kind) {
            mixed = 1;
        }
    }
    if (mixed || !have_any) {
        return 0;
    }

    device_dpi = (int) (pcore_unit_ctx.device_dpi /
            (1 << CSS_RADIX_POINT));
    if (device_dpi <= 0) {
        device_dpi = 96;
    }
    if (device_dpi > 9600) {
        device_dpi = 9600;
    }
    target_density = (device_dpi * 1000 + 48) / 96;
    if (target_density <= 0) {
        target_density = 1;
    }
    source_size_px = pcore_image_source_viewport_width();
    target_width = 0;
    if (set_kind == 2) {
        (void) pcore_image_source_sizes(sizes, &source_size_px);
        target_width = MulDiv(source_size_px, device_dpi, 96);
        if (target_width < 1) {
            target_width = 1;
        }
        if (target_width > PCORE_IMAGE_SOURCE_MAX_CSS_PX) {
            target_width = PCORE_IMAGE_SOURCE_MAX_CSS_PX;
        }
    }

    best_above[0] = '\0';
    best_any[0] = '\0';
    best_above_value = 0;
    best_any_value = 0;
    have_above = 0;
    have_any = 0;
    candidate_count = 0;
    pos = 0;
    while (candidate_count < PCORE_IMAGE_SRCSET_MAX_CANDIDATES &&
            pcore_image_source_candidate_next(data, length, &pos, &start,
            &end, &kind, &value)) {
        if (kind == 0) {
            continue;
        }
        candidate_count++;
        if (kind != set_kind) {
            continue;
        }
        if (!have_any || value > best_any_value) {
            memcpy(best_any, data + start, end - start);
            best_any[end - start] = '\0';
            best_any_value = value;
            have_any = 1;
        }
        if ((kind == 1 && value >= target_density &&
                (!have_above || value < best_above_value)) ||
                (kind == 2 && value >= target_width &&
                 (!have_above || value < best_above_value))) {
            memcpy(best_above, data + start, end - start);
            best_above[end - start] = '\0';
            best_above_value = value;
            have_above = 1;
        }
    }
    if (have_above) {
        return pcore_image_source_copy(best_above,
                strlen(best_above), out_url, url_capacity, out_bytes) == 0;
    }
    if (have_any) {
        return pcore_image_source_copy(best_any,
                strlen(best_any), out_url, url_capacity, out_bytes) == 0;
    }
    return 0;
}

/* A picture source type is only a decoder hint.  Keep the allow-list aligned
 * with the image formats that this Core build can retain; an unknown hint is
 * skipped rather than allowing a source that the decoder cannot consume. */
static int pcore_image_source_type_supported(dom_string *type)
{
    const char *data;
    size_t length;
    size_t start;
    size_t end;

    if (type == NULL) {
        return 1;
    }
    data = dom_string_data(type);
    length = dom_string_byte_length(type);
    if (data == NULL) {
        return 0;
    }
    start = 0;
    end = length;
    pcore_image_source_trim(data, &start, &end);
    if (start >= end) {
        return 1;
    }
    if (pcore_image_source_token_equal(data + start, end - start,
            "image/svg+xml") ||
            pcore_image_source_token_equal(data + start, end - start,
            "image/png") ||
            pcore_image_source_token_equal(data + start, end - start,
            "image/jpeg") ||
            pcore_image_source_token_equal(data + start, end - start,
            "image/webp") ||
            pcore_image_source_token_equal(data + start, end - start,
            "image/gif") ||
            pcore_image_source_token_equal(data + start, end - start,
            "image/bmp")) {
        return 1;
    }
    return 0;
}

/* Source media is deliberately the same small viewport condition subset used
 * by sizes.  Missing/empty media matches; unsupported media makes this source
 * ineligible so a later source or the img fallback can be considered. */
static int pcore_image_source_media_matches(dom_string *media)
{
    const char *data;
    size_t length;
    size_t start;
    size_t end;
    int match;

    if (media == NULL) {
        return 1;
    }
    data = dom_string_data(media);
    length = dom_string_byte_length(media);
    if (data == NULL) {
        return 0;
    }
    start = 0;
    end = length;
    pcore_image_source_trim(data, &start, &end);
    if (start >= end) {
        return 1;
    }
    match = 0;
    if (!pcore_image_source_media_condition(data, start, end, &match)) {
        return 0;
    }
    return match;
}

/* Try one source element without mutating the DOM.  The return value is one
 * only when the source has a usable bounded candidate; absent attributes are
 * allowed, while attribute access errors make the source ineligible. */
static int pcore_image_picture_source_try(dom_node *source, char *out_url,
        int url_capacity, int *out_bytes)
{
    dom_string *media;
    dom_string *mime_type;
    dom_string *srcset;
    dom_string *sizes;
    int result;
    int eligible;
    int selected_bytes;

    if (source == NULL || out_url == NULL || url_capacity <= 0) {
        return 0;
    }
    media = NULL;
    mime_type = NULL;
    srcset = NULL;
    sizes = NULL;
    eligible = 1;
    result = pcore_relation_attribute_value((dom_element *) source, "media",
            &media);
    if (result == 1) {
        eligible = 0;
    }
    result = pcore_relation_attribute_value((dom_element *) source, "type",
            &mime_type);
    if (result == 1) {
        eligible = 0;
    }
    result = pcore_relation_attribute_value((dom_element *) source, "srcset",
            &srcset);
    if (result == 1) {
        eligible = 0;
    }
    result = pcore_relation_attribute_value((dom_element *) source, "sizes",
            &sizes);
    if (result == 1) {
        eligible = 0;
    }
    if (eligible && !pcore_image_source_media_matches(media)) {
        eligible = 0;
    }
    if (eligible && !pcore_image_source_type_supported(mime_type)) {
        eligible = 0;
    }
    selected_bytes = 0;
    result = eligible && srcset != NULL &&
            dom_string_byte_length(srcset) > 0 &&
            pcore_image_source_set_select(srcset, sizes, out_url,
            url_capacity, &selected_bytes) && selected_bytes > 0;
    if (result && out_bytes != NULL) {
        *out_bytes = selected_bytes;
    }
    if (media != NULL) {
        dom_string_unref(media);
    }
    if (mime_type != NULL) {
        dom_string_unref(mime_type);
    }
    if (srcset != NULL) {
        dom_string_unref(srcset);
    }
    if (sizes != NULL) {
        dom_string_unref(sizes);
    }
    return result ? 1 : 0;
}

/* Resolve source elements that precede an img in its nearest picture
 * ancestor.  Standard DOMs expose source siblings directly under picture;
 * the WM6 libdom parser may instead retain the source elements as ancestors
 * of the img because source is not represented as an HTML void element.  The
 * bounded ancestor collection handles that parser shape, while the direct
 * sibling pass handles the standard shape without recursively walking a
 * possibly malformed child graph. */
static int pcore_image_picture_source_select(dom_node *image, char *out_url,
        int url_capacity, int *out_bytes)
{
    dom_node *parent;
    dom_node *next;
    dom_node *picture;
    dom_node *child;
    dom_node *sources[PCORE_IMAGE_PICTURE_MAX_SOURCES];
    dom_node_type node_type;
    int depth;
    int node_count;
    int source_count;
    int direct_picture;
    int index;
    int selected_bytes;
    int result;

    if (image == NULL || out_url == NULL || url_capacity <= 0) {
        return 0;
    }
    parent = NULL;
    if (dom_node_get_parent_node(image, &parent) != DOM_NO_ERR) {
        return 0;
    }
    picture = NULL;
    depth = 0;
    source_count = 0;
    direct_picture = 0;
    while (parent != NULL && depth < PCORE_IMAGE_PICTURE_MAX_DEPTH) {
        if (dom_node_get_node_type(parent, &node_type) != DOM_NO_ERR) {
            dom_node_unref(parent);
            while (source_count > 0) {
                source_count--;
                dom_node_unref(sources[source_count]);
            }
            return 0;
        }
        if (depth == 0 && node_type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) parent, "picture")) {
            direct_picture = 1;
        }
        if (node_type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) parent, "source")) {
            if (source_count < PCORE_IMAGE_PICTURE_MAX_SOURCES) {
                sources[source_count] = dom_node_ref(parent);
                if (sources[source_count] != NULL) {
                    source_count++;
                }
            } else {
                dom_node_unref(sources[0]);
                for (index = 1; index < source_count; index++) {
                    sources[index - 1] = sources[index];
                }
                next = dom_node_ref(parent);
                if (next != NULL) {
                    sources[source_count - 1] = next;
                } else {
                    source_count--;
                }
            }
        }
        if (node_type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) parent, "picture")) {
            picture = parent;
            parent = NULL;
            break;
        }
        next = NULL;
        if (dom_node_get_parent_node(parent, &next) != DOM_NO_ERR) {
            dom_node_unref(parent);
            while (source_count > 0) {
                source_count--;
                dom_node_unref(sources[source_count]);
            }
            return 0;
        }
        dom_node_unref(parent);
        parent = next;
        depth++;
    }
    if (parent != NULL) {
        dom_node_unref(parent);
    }
    if (picture == NULL) {
        while (source_count > 0) {
            source_count--;
            dom_node_unref(sources[source_count]);
        }
        return 0;
    }
    result = 0;
    selected_bytes = 0;
    for (index = source_count - 1; index >= 0; index--) {
        if (pcore_image_picture_source_try(sources[index], out_url,
                url_capacity, &selected_bytes)) {
            if (out_bytes != NULL) {
                *out_bytes = selected_bytes;
            }
            result = 1;
            break;
        }
    }
    while (source_count > 0) {
        source_count--;
        dom_node_unref(sources[source_count]);
    }
    if (result) {
        dom_node_unref(picture);
        return 1;
    }

    if (!direct_picture) {
        dom_node_unref(picture);
        return 0;
    }
    child = NULL;
    if (dom_node_get_first_child(picture, &child) != DOM_NO_ERR) {
        dom_node_unref(picture);
        return 0;
    }
    source_count = 0;
    node_count = 0;
    while (child != NULL && node_count < PCORE_IMAGE_PICTURE_MAX_NODES) {
        node_count++;
        if (child == image) {
            break;
        }
        if (dom_node_get_node_type(child, &node_type) != DOM_NO_ERR) {
            dom_node_unref(child);
            break;
        }
        if (node_type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) child, "source")) {
            if (source_count < PCORE_IMAGE_PICTURE_MAX_SOURCES) {
                source_count++;
                selected_bytes = 0;
                if (pcore_image_picture_source_try(child, out_url,
                        url_capacity, &selected_bytes)) {
                    if (out_bytes != NULL) {
                        *out_bytes = selected_bytes;
                    }
                    dom_node_unref(child);
                    dom_node_unref(picture);
                    return 1;
                }
            }
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            break;
        }
        dom_node_unref(child);
        child = next;
    }
    if (child != NULL) {
        dom_node_unref(child);
    }
    dom_node_unref(picture);
    return 0;
}

int pcore_image_selected_source(dom_node *image, char *out_url,
        int url_capacity, int *out_bytes)
{
    dom_string *src;
    dom_string *srcset;
    dom_string *sizes;
    int result;
    int selected_bytes;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (out_url != NULL && url_capacity > 0) {
        out_url[0] = '\0';
    }
    if (image == NULL || out_url == NULL || url_capacity <= 0 ||
            !pcore_element_name_is((dom_element *) image, "img")) {
        return 1;
    }
    if (pcore_image_picture_source_select(image, out_url, url_capacity,
            out_bytes)) {
        return 0;
    }
    src = NULL;
    srcset = NULL;
    sizes = NULL;
    result = pcore_relation_attribute_value((dom_element *) image, "src",
            &src);
    if (result == 1) {
        return 1;
    }
    result = pcore_relation_attribute_value((dom_element *) image, "srcset",
            &srcset);
    if (result == 1) {
        if (src != NULL) {
            dom_string_unref(src);
        }
        return 1;
    }
    result = pcore_relation_attribute_value((dom_element *) image, "sizes",
            &sizes);
    if (result == 1) {
        if (srcset != NULL) {
            dom_string_unref(srcset);
        }
        if (src != NULL) {
            dom_string_unref(src);
        }
        return 1;
    }
    selected_bytes = 0;
    if (srcset != NULL && dom_string_byte_length(srcset) > 0 &&
            pcore_image_source_set_select(srcset, sizes, out_url,
            url_capacity, &selected_bytes) && selected_bytes > 0) {
        if (out_bytes != NULL) {
            *out_bytes = selected_bytes;
        }
        if (sizes != NULL) {
            dom_string_unref(sizes);
        }
        dom_string_unref(srcset);
        if (src != NULL) {
            dom_string_unref(src);
        }
        return 0;
    }
    if (src != NULL && dom_string_byte_length(src) > 0) {
        pcore_image_source_copy(dom_string_data(src),
                dom_string_byte_length(src), out_url, url_capacity,
                out_bytes);
    } else if (srcset == NULL || dom_string_byte_length(srcset) == 0) {
        static const char *const lazy_attrs[3] = {
            "data-src", "data-original", "data-lazy-src"
        };
        int li;
        for (li = 0; li < 3; li++) {
            dom_string *lazy_val = NULL;
            if (pcore_relation_attribute_value((dom_element *) image,
                    lazy_attrs[li], &lazy_val) == 0 &&
                    lazy_val != NULL) {
                size_t lbytes = dom_string_byte_length(lazy_val);
                if (lbytes > 0) {
                    pcore_image_source_copy(dom_string_data(lazy_val),
                            lbytes, out_url, url_capacity, out_bytes);
                    dom_string_unref(lazy_val);
                    break;
                }
                dom_string_unref(lazy_val);
            }
        }
    }
    if (srcset != NULL) {
        dom_string_unref(srcset);
    }
    if (sizes != NULL) {
        dom_string_unref(sizes);
    }
    if (src != NULL) {
        dom_string_unref(src);
    }
    return 0;
}

/* Fieldsets, img, object and output elements are form-associated, but none are
 * successful form controls. Fieldsets, object and output also belong in the
 * DOM relation collection; img uses this owner projection only. The separate
 * successful-control visitor continues to exclude all four from submission and
 * FormData. */
static int pcore_relation_form_associated_owner(dom_document *doc,
        dom_node *node, char *value, int value_capacity, int *out_bytes)
{
    dom_string *form_value;
    dom_element *candidate;
    dom_node *current;
    dom_node *parent;
    dom_node_type type;
    const char *data;
    int result;
    int err;

    if (doc == NULL || node == NULL || value_capacity < 0 ||
            (value == NULL && value_capacity > 0) || out_bytes == NULL ||
            !pcore_relation_is_form_associated_element(
                    (dom_element *) node)) {
        return 1;
    }
    *out_bytes = 0;
    form_value = NULL;
    result = pcore_relation_attribute_value((dom_element *) node, "form",
            &form_value);
    if (result == 1) {
        return 1;
    }
    if (result == 0) {
        data = dom_string_data(form_value);
        candidate = NULL;
        if (data != NULL && data[0] != '\0' &&
                dom_document_get_element_by_id(doc, form_value,
                &candidate) == DOM_NO_ERR && candidate != NULL &&
                pcore_element_name_is(candidate, "form")) {
            err = pcore_relation_copy_element_id((dom_node *) candidate,
                    value, value_capacity, out_bytes);
            dom_node_unref((dom_node *) candidate);
            dom_string_unref(form_value);
            return err == 0 ? 0 : (err == 2 ? 2 : 1);
        }
        if (candidate != NULL) {
            dom_node_unref((dom_node *) candidate);
        }
        dom_string_unref(form_value);
        return 2;
    }

    current = dom_node_ref(node);
    while (current != NULL) {
        parent = NULL;
        if (dom_node_get_parent_node(current, &parent) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 1;
        }
        dom_node_unref(current);
        current = parent;
        if (current == NULL) {
            break;
        }
        if (dom_node_get_node_type(current, &type) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) current, "form")) {
            err = pcore_relation_copy_element_id(current, value,
                    value_capacity, out_bytes);
            dom_node_unref(current);
            return err == 0 ? 0 : (err == 2 ? 2 : 1);
        }
    }
    return 2;
}

static int pcore_relation_same_element_id(dom_element *first,
        dom_element *second)
{
    dom_string *first_id;
    dom_string *second_id;
    int same;

    first_id = NULL;
    second_id = NULL;
    if (pcore_relation_attribute_value(first, "id", &first_id) != 0 ||
            pcore_relation_attribute_value(second, "id", &second_id) !=
            0) {
        if (first_id != NULL) {
            dom_string_unref(first_id);
        }
        if (second_id != NULL) {
            dom_string_unref(second_id);
        }
        return 0;
    }
    same = dom_string_isequal(first_id, second_id) ? 1 : 0;
    dom_string_unref(first_id);
    dom_string_unref(second_id);
    return same;
}

static int pcore_relation_is_labelable(dom_element *element)
{
    dom_string *type;
    const char *data;
    int result;

    if (element == NULL) {
        return 0;
    }
    if (pcore_element_name_is(element, "input")) {
        type = NULL;
        result = pcore_relation_attribute_value(element, "type", &type);
        if (result == 1) {
            return 0;
        }
        if (type != NULL) {
            data = (const char *) dom_string_data(type);
            if (data != NULL && strcasecmp(data, "hidden") == 0) {
                dom_string_unref(type);
                return 0;
            }
            dom_string_unref(type);
        }
        return 1;
    }
    return pcore_element_name_is(element, "select") ||
            pcore_element_name_is(element, "textarea") ||
            pcore_element_name_is(element, "button") ||
            pcore_element_name_is(element, "output");
}

/* Find the first labelable descendant in tree order. */
static dom_element *pcore_relation_find_labelable_descendant(dom_node *node)
{
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    dom_element *found;

    if (node == NULL) {
        return NULL;
    }
    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return NULL;
    }
    while (child != NULL) {
        next = NULL;
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            return NULL;
        }
        if (type == DOM_ELEMENT_NODE) {
            if (pcore_relation_is_labelable((dom_element *) child)) {
                return (dom_element *) child;
            }
            found = pcore_relation_find_labelable_descendant(child);
            if (found != NULL) {
                dom_node_unref(child);
                return found;
            }
        }
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return NULL;
        }
        dom_node_unref(child);
        child = next;
    }
    return NULL;
}

/* Return a retained labelable control associated with one label. */
static dom_element *pcore_relation_label_control_element(
        dom_document *doc, dom_element *label)
{
    dom_string *for_value;
    const char *for_data;
    dom_element *target;
    dom_element *nested;

    if (doc == NULL || label == NULL ||
            !pcore_element_name_is(label, "label")) {
        return NULL;
    }
    for_value = NULL;
    if (pcore_relation_attribute_value(label, "for", &for_value) == 0) {
        for_data = (const char *) dom_string_data(for_value);
        if (for_data != NULL && for_data[0] != '\0') {
            target = pcore_element_by_id(doc, for_data);
            dom_string_unref(for_value);
            if (target != NULL && pcore_relation_is_labelable(target)) {
                return target;
            }
            if (target != NULL) {
                dom_node_unref((dom_node *) target);
            }
            return NULL;
        }
        dom_string_unref(for_value);
    }

    nested = pcore_relation_find_labelable_descendant((dom_node *) label);
    return nested;
}

static int pcore_relation_label_control(dom_document *doc,
        dom_element *label, char *value, int value_capacity,
        int *out_bytes)
{
    dom_element *target;
    int result;

    target = pcore_relation_label_control_element(doc, label);
    if (target == NULL) {
        return 2;
    }
    result = pcore_relation_copy_element_id((dom_node *) target, value,
            value_capacity,
            out_bytes);
    dom_node_unref((dom_node *) target);
    return result;
}

/* Walk labels in document order.  Only labels with an addressable id are
 * returned to the browser wrapper; an id-less label still participates in
 * label.control resolution but cannot be represented by the ID-based ABI. */
static int pcore_relation_walk_labels(dom_node *node, dom_document *doc,
        dom_element *control, unsigned int wanted, unsigned int *count,
        char *value, int value_capacity, int *out_bytes, int *found)
{
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    dom_element *associated;
    int id_result;
    int err;
    int same;

    if (node == NULL || doc == NULL || control == NULL || count == NULL ||
            found == NULL) {
        return 1;
    }
    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return 1;
    }
    while (child != NULL) {
        next = NULL;
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE) {
            if (pcore_element_name_is((dom_element *) child, "label")) {
                associated = pcore_relation_label_control_element(doc,
                        (dom_element *) child);
                if (associated != NULL) {
                    same = pcore_relation_same_element_id(associated,
                            control);
                    if (same) {
                        id_result = pcore_relation_copy_element_id(child,
                                NULL, 0, NULL);
                        if (id_result == 0) {
                            if (wanted == (unsigned int) -1 ||
                                    *count == wanted) {
                                if (wanted != (unsigned int) -1) {
                                    id_result =
                                            pcore_relation_copy_element_id(
                                            child, value,
                                            value_capacity, out_bytes);
                                    if (id_result != 0) {
                                        dom_node_unref((dom_node *) associated);
                                        dom_node_unref(child);
                                        return id_result;
                                    }
                                    *found = 1;
                                    dom_node_unref((dom_node *) associated);
                                    dom_node_unref(child);
                                    return 0;
                                }
                            }
                            (*count)++;
                        } else if (id_result == 1) {
                            dom_node_unref((dom_node *) associated);
                            dom_node_unref(child);
                            return 1;
                        }
                    }
                    dom_node_unref((dom_node *) associated);
                }
            }
            err = pcore_relation_walk_labels(child, doc, control, wanted,
                    count, value, value_capacity, out_bytes, found);
            if (err != 0 || *found) {
                dom_node_unref(child);
                return err;
            }
        }
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

static int pcore_relation_control_labels(dom_document *doc,
        dom_element *control, unsigned int wanted, char *value,
        int value_capacity, int *out_bytes, int *out_count)
{
    dom_element *root;
    unsigned int count;
    int found;
    int err;

    if (out_count != NULL) {
        *out_count = 0;
    }
    if (doc == NULL || control == NULL ||
            !pcore_relation_is_labelable(control)) {
        return 2;
    }
    root = NULL;
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        return 1;
    }
    count = 0;
    found = 0;
    err = pcore_relation_walk_labels((dom_node *) root, doc, control,
            wanted, &count, value, value_capacity, out_bytes, &found);
    dom_node_unref((dom_node *) root);
    if (err != 0) {
        return err;
    }
    if (wanted != (unsigned int) -1 && !found) {
        return 2;
    }
    if (out_count != NULL) {
        *out_count = (int) count;
    }
    return 0;
}

static int pcore_relation_attribute_count(dom_element *element,
        int *out_count)
{
    dom_namednodemap *attributes;
    dom_ulong length;

    if (out_count != NULL) {
        *out_count = 0;
    }
    if (element == NULL || out_count == NULL) {
        return 1;
    }
    attributes = NULL;
    length = 0;
    if (dom_node_get_attributes((dom_node *) element, &attributes) !=
            DOM_NO_ERR) {
        return 1;
    }
    if (attributes == NULL) {
        return 0;
    }
    if (dom_namednodemap_get_length(attributes, &length) != DOM_NO_ERR) {
        dom_namednodemap_unref(attributes);
        return 1;
    }
    dom_namednodemap_unref(attributes);
    if (length > (dom_ulong) 2147483647UL) {
        return 1;
    }
    *out_count = (int) length;
    return 0;
}

static int pcore_relation_attribute_field(dom_element *element,
        unsigned int index, int want_value, char *value,
        int value_capacity, int *out_bytes)
{
    dom_namednodemap *attributes;
    dom_node *attribute;
    dom_string *text;
    dom_ulong length;
    dom_exception err;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (element == NULL) {
        return 1;
    }
    attributes = NULL;
    attribute = NULL;
    text = NULL;
    length = 0;
    if (dom_node_get_attributes((dom_node *) element, &attributes) !=
            DOM_NO_ERR || attributes == NULL ||
            dom_namednodemap_get_length(attributes, &length) != DOM_NO_ERR) {
        if (attributes != NULL) {
            dom_namednodemap_unref(attributes);
        }
        return 1;
    }
    if ((dom_ulong) index >= length ||
            dom_namednodemap_item(attributes, (dom_ulong) index,
            &attribute) != DOM_NO_ERR || attribute == NULL) {
        dom_namednodemap_unref(attributes);
        return 2;
    }
    if (want_value) {
        err = dom_node_get_text_content(attribute, &text);
    } else {
        err = dom_node_get_node_name(attribute, &text);
    }
    if (err != DOM_NO_ERR || text == NULL) {
        if (text != NULL) {
            dom_string_unref(text);
        }
        dom_node_unref(attribute);
        dom_namednodemap_unref(attributes);
        return 1;
    }
    pcore_copy_dom_string(text, value, value_capacity, out_bytes);
    dom_string_unref(text);
    dom_node_unref(attribute);
    dom_namednodemap_unref(attributes);
    return 0;
}

/* HTML serialization is a read-only Core projection.  Keep the complete
 * traversal here so id-less descendants do not depend on the Browser's
 * id-addressed wrapper cache. */
#define PCORE_HTML_SERIALIZE_MAX_BYTES PCORE_NODE_HTML_MUTATION_MAX_BYTES
#define PCORE_HTML_SERIALIZE_MAX_NODES PCORE_NODE_HTML_MUTATION_MAX_NODES
#define PCORE_HTML_SERIALIZE_MAX_DEPTH 64U
#define PCORE_HTML_SERIALIZE_MAX_ATTRIBUTES 64U
#define PCORE_HTML_SERIALIZE_MAX_CHILDREN PCORE_NODE_HTML_MUTATION_MAX_CHILDREN

typedef struct pcore_html_serialize_state {
    char *value;
    int capacity;
    int length;
    unsigned int nodes;
} pcore_html_serialize_state;

static int pcore_html_serialize_append(pcore_html_serialize_state *state,
        const char *value, size_t length)
{
    size_t copy_length;
    size_t available;

    if (state == NULL || (value == NULL && length != 0) ||
            state->length < 0 || state->length >
            PCORE_HTML_SERIALIZE_MAX_BYTES || length >
            (size_t) (PCORE_HTML_SERIALIZE_MAX_BYTES - state->length)) {
        return 1;
    }
    if (state->value != NULL && state->capacity > 0) {
        available = (size_t) (state->capacity - 1) >
                (size_t) state->length ?
                (size_t) (state->capacity - 1 - state->length) : 0;
        copy_length = length < available ? length : available;
        if (copy_length > 0) {
            memcpy(state->value + state->length, value, copy_length);
        }
        state->value[state->length + copy_length] = '\0';
    }
    state->length += (int) length;
    return 0;
}

static int pcore_html_serialize_append_cstr(
        pcore_html_serialize_state *state, const char *value)
{
    if (value == NULL) {
        return 1;
    }
    return pcore_html_serialize_append(state, value, strlen(value));
}

static int pcore_html_serialize_append_dom_value(
        pcore_html_serialize_state *state, dom_string *value, int attribute)
{
    const uint8_t *data;
    size_t length;
    size_t i;
    size_t start;
    const char *escaped;

    if (state == NULL || value == NULL) {
        return 1;
    }
    data = (const uint8_t *) dom_string_data(value);
    length = dom_string_byte_length(value);
    if (data == NULL && length != 0) {
        return 1;
    }
    start = 0;
    for (i = 0; i < length; i++) {
        escaped = NULL;
        if (data[i] == '&') {
            escaped = "&amp;";
        } else if (data[i] == '<') {
            escaped = "&lt;";
        } else if (data[i] == '>') {
            escaped = "&gt;";
        } else if (attribute && data[i] == '"') {
            escaped = "&quot;";
        }
        if (escaped != NULL) {
            if (i > start && pcore_html_serialize_append(state,
                    (const char *) data + start, i - start) != 0) {
                return 1;
            }
            if (pcore_html_serialize_append_cstr(state, escaped) != 0) {
                return 1;
            }
            start = i + 1;
        }
    }
    if (start < length && pcore_html_serialize_append(state,
            (const char *) data + start, length - start) != 0) {
        return 1;
    }
    return 0;
}

static int pcore_html_serialize_name(dom_string *source, char *name,
        int capacity, int tag_name)
{
    const uint8_t *data;
    size_t length;
    size_t i;
    unsigned char c;
    int valid;

    if (source == NULL || name == NULL || capacity < 2) {
        return 1;
    }
    data = (const uint8_t *) dom_string_data(source);
    length = dom_string_byte_length(source);
    if ((data == NULL && length != 0) || length == 0 ||
            length >= (size_t) capacity) {
        return 1;
    }
    for (i = 0; i < length; i++) {
        c = data[i];
        if (i == 0) {
            valid = (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') || (!tag_name &&
                    (c == ':' || c == '_'));
        } else {
            valid = (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == ':' || c == '-' || (!tag_name &&
                    (c == '_' || c == '.'));
        }
        if (!valid) {
            return 1;
        }
        if (tag_name && c >= 'A' && c <= 'Z') {
            c = (unsigned char) (c + ('a' - 'A'));
        }
        name[i] = (char) c;
    }
    name[length] = '\0';
    return 0;
}

static int pcore_html_serialize_void_name(const char *name)
{
    return strcmp(name, "area") == 0 || strcmp(name, "base") == 0 ||
            strcmp(name, "br") == 0 || strcmp(name, "col") == 0 ||
            strcmp(name, "embed") == 0 || strcmp(name, "hr") == 0 ||
            strcmp(name, "img") == 0 || strcmp(name, "input") == 0 ||
            strcmp(name, "link") == 0 || strcmp(name, "meta") == 0 ||
            strcmp(name, "param") == 0 || strcmp(name, "source") == 0 ||
            strcmp(name, "track") == 0 || strcmp(name, "wbr") == 0;
}

static int pcore_html_serialize_contains(dom_string *value,
        const char *needle)
{
    const char *data;
    size_t length;
    size_t needle_length;
    size_t i;

    if (value == NULL || needle == NULL) {
        return 0;
    }
    data = dom_string_data(value);
    length = dom_string_byte_length(value);
    needle_length = strlen(needle);
    if (data == NULL || needle_length == 0 || needle_length > length) {
        return 0;
    }
    for (i = 0; i + needle_length <= length; i++) {
        if (memcmp(data + i, needle, needle_length) == 0) {
            return 1;
        }
    }
    return 0;
}

static int pcore_html_serialize_node(dom_node *node,
        pcore_html_serialize_state *state, unsigned int depth)
{
    dom_node_type type;
    dom_string *data;
    dom_string *node_name;
    dom_namednodemap *attributes;
    dom_node *attribute;
    dom_node *child;
    dom_node *next_child;
    dom_string *attribute_name;
    dom_string *attribute_value;
    dom_ulong length;
    dom_ulong i;
    unsigned int child_count;
    char tag_name[128];
    char attr_name[256];
    int result;

    if (node == NULL || state == NULL || depth >=
            PCORE_HTML_SERIALIZE_MAX_DEPTH || state->nodes >=
            PCORE_HTML_SERIALIZE_MAX_NODES ||
            dom_node_get_node_type(node, &type) != DOM_NO_ERR) {
        return 1;
    }
    state->nodes++;
    if (type == DOM_TEXT_NODE || type == DOM_CDATA_SECTION_NODE ||
            type == DOM_COMMENT_NODE) {
        data = NULL;
        if (dom_node_get_node_value(node, &data) != DOM_NO_ERR ||
                data == NULL) {
            if (data != NULL) {
                dom_string_unref(data);
            }
            return 1;
        }
        result = 0;
        if (type == DOM_TEXT_NODE) {
            result = pcore_html_serialize_append_dom_value(state, data, 0);
        } else if (type == DOM_CDATA_SECTION_NODE) {
            if (pcore_html_serialize_contains(data, "]]>") ||
                    pcore_html_serialize_append_cstr(state, "<![CDATA[") !=
                    0 || pcore_html_serialize_append(state,
                    dom_string_data(data), dom_string_byte_length(data)) !=
                    0 || pcore_html_serialize_append_cstr(state, "]]>") != 0) {
                result = 1;
            }
        } else {
            length = (dom_ulong) dom_string_byte_length(data);
            if (pcore_html_serialize_contains(data, "--") ||
                    (length > 0 && dom_string_data(data)[length - 1] == '-') ||
                    pcore_html_serialize_append_cstr(state, "<!--") != 0 ||
                    pcore_html_serialize_append_dom_value(state, data, 0) != 0 ||
                    pcore_html_serialize_append_cstr(state, "-->") != 0) {
                result = 1;
            }
        }
        dom_string_unref(data);
        return result;
    }
    if (type != DOM_ELEMENT_NODE) {
        return 1;
    }
    node_name = NULL;
    if (dom_node_get_node_name(node, &node_name) != DOM_NO_ERR ||
            node_name == NULL || pcore_html_serialize_name(node_name,
            tag_name, sizeof(tag_name), 1) != 0) {
        if (node_name != NULL) {
            dom_string_unref(node_name);
        }
        return 1;
    }
    result = pcore_html_serialize_append_cstr(state, "<");
    if (result == 0) {
        result = pcore_html_serialize_append_cstr(state, tag_name);
    }
    attributes = NULL;
    if (result == 0 && dom_node_get_attributes(node, &attributes) !=
            DOM_NO_ERR) {
        result = 1;
    }
    length = 0;
    if (result == 0 && attributes != NULL &&
            dom_namednodemap_get_length(attributes, &length) != DOM_NO_ERR) {
        result = 1;
    }
    if (result == 0 && length > PCORE_HTML_SERIALIZE_MAX_ATTRIBUTES) {
        result = 1;
    }
    for (i = 0; result == 0 && i < length; i++) {
        attribute = NULL;
        attribute_name = NULL;
        attribute_value = NULL;
        if (dom_namednodemap_item(attributes, i, &attribute) != DOM_NO_ERR ||
                attribute == NULL || dom_node_get_node_name(attribute,
                &attribute_name) != DOM_NO_ERR || attribute_name == NULL ||
                pcore_html_serialize_name(attribute_name, attr_name,
                sizeof(attr_name), 0) != 0 ||
                dom_node_get_text_content(attribute, &attribute_value) !=
                DOM_NO_ERR || attribute_value == NULL ||
                pcore_html_serialize_append_cstr(state, " ") != 0 ||
                pcore_html_serialize_append_cstr(state, attr_name) != 0 ||
                pcore_html_serialize_append_cstr(state, "=\"") != 0 ||
                pcore_html_serialize_append_dom_value(state, attribute_value,
                1) != 0 || pcore_html_serialize_append_cstr(state, "\"") !=
                0) {
            result = 1;
        }
        if (attribute_value != NULL) {
            dom_string_unref(attribute_value);
        }
        if (attribute_name != NULL) {
            dom_string_unref(attribute_name);
        }
        if (attribute != NULL) {
            dom_node_unref(attribute);
        }
    }
    if (attributes != NULL) {
        dom_namednodemap_unref(attributes);
    }
    if (result == 0) {
        result = pcore_html_serialize_append_cstr(state, ">");
    }
    if (result == 0 && !pcore_html_serialize_void_name(tag_name)) {
        child = NULL;
        if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
            result = 1;
        }
        child_count = 0;
        while (result == 0 && child != NULL) {
            child_count++;
            if (child_count > PCORE_HTML_SERIALIZE_MAX_CHILDREN) {
                result = 1;
                dom_node_unref(child);
                child = NULL;
                break;
            }
            next_child = NULL;
            if (pcore_html_serialize_node(child, state, depth + 1) != 0 ||
                    dom_node_get_next_sibling(child, &next_child) !=
                    DOM_NO_ERR) {
                result = 1;
            }
            dom_node_unref(child);
            child = next_child;
        }
        if (result == 0) {
            result = pcore_html_serialize_append_cstr(state, "</");
            if (result == 0) {
                result = pcore_html_serialize_append_cstr(state, tag_name);
            }
            if (result == 0) {
                result = pcore_html_serialize_append_cstr(state, ">");
            }
        }
    }
    dom_string_unref(node_name);
    return result;
}

static int pcore_relation_element_html(dom_element *element, int outer,
        char *value, int value_capacity, int *out_bytes)
{
    pcore_html_serialize_state state;
    dom_node *child;
    dom_node *next_child;
    unsigned int child_count;
    int result;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (element == NULL || value_capacity < 0 ||
            (value == NULL && value_capacity > 0)) {
        return 1;
    }
    state.value = value;
    state.capacity = value_capacity;
    state.length = 0;
    state.nodes = 0;
    result = 0;
    if (outer) {
        result = pcore_html_serialize_node((dom_node *) element, &state, 0);
    } else {
        child = NULL;
        if (dom_node_get_first_child((dom_node *) element, &child) !=
                DOM_NO_ERR) {
            result = 1;
        }
        child_count = 0;
        while (result == 0 && child != NULL) {
            child_count++;
            if (child_count > PCORE_HTML_SERIALIZE_MAX_CHILDREN) {
                result = 1;
                dom_node_unref(child);
                child = NULL;
                break;
            }
            next_child = NULL;
            if (pcore_html_serialize_node(child, &state, 1) != 0 ||
                    dom_node_get_next_sibling(child, &next_child) !=
                    DOM_NO_ERR) {
                result = 1;
            }
            dom_node_unref(child);
            child = next_child;
        }
    }
    if (result == 0 && out_bytes != NULL) {
        *out_bytes = state.length;
    }
    if (result != 0 && value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    return result;
}

/* Return one direct child without filtering out text, comment, or
 * id-less-element nodes. The caller owns the returned reference. */
static int pcore_relation_child_node_at(dom_node *node, unsigned int index,
        dom_node **out_node)
{
    dom_nodelist *children;
    dom_ulong length;
    dom_node *child;

    if (out_node != NULL) {
        *out_node = NULL;
    }
    if (node == NULL || out_node == NULL) {
        return 1;
    }
    children = NULL;
    length = 0;
    child = NULL;
    if (dom_node_get_child_nodes(node, &children) != DOM_NO_ERR ||
            children == NULL || dom_nodelist_get_length(children,
            &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        return 1;
    }
    if ((dom_ulong) index >= length || dom_nodelist_item(children,
            (dom_ulong) index, &child) != DOM_NO_ERR || child == NULL) {
        dom_nodelist_unref(children);
        return 2;
    }
    dom_nodelist_unref(children);
    *out_node = child;
    return 0;
}

static int pcore_relation_child_node_count(dom_node *node, int *out_count)
{
    dom_nodelist *children;
    dom_ulong length;

    if (out_count != NULL) {
        *out_count = 0;
    }
    if (node == NULL || out_count == NULL) {
        return 1;
    }
    children = NULL;
    length = 0;
    if (dom_node_get_child_nodes(node, &children) != DOM_NO_ERR ||
            children == NULL || dom_nodelist_get_length(children,
            &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        return 1;
    }
    dom_nodelist_unref(children);
    if (length > (dom_ulong) 2147483647UL) {
        return 1;
    }
    *out_count = (int) length;
    return 0;
}

static int pcore_relation_child_node_type(dom_node *node,
        unsigned int index, int *out_type)
{
    dom_node *child;
    dom_node_type type;
    int err;

    if (out_type != NULL) {
        *out_type = 0;
    }
    child = NULL;
    err = pcore_relation_child_node_at(node, index, &child);
    if (err != 0) {
        return err;
    }
    if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
        dom_node_unref(child);
        return 1;
    }
    dom_node_unref(child);
    if (out_type != NULL) {
        *out_type = (int) type;
    }
    return 0;
}

/* field: 0 = nodeName, 1 = nodeValue, 2 = element id, 3 = textContent. */
static int pcore_relation_child_node_field(dom_node *node,
        unsigned int index, int field, char *value, int value_capacity,
        int *out_bytes)
{
    dom_node *child;
    dom_node_type type;
    dom_string *text;
    dom_exception err;
    int result;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (field < 0 || field > 3) {
        return 1;
    }
    child = NULL;
    result = pcore_relation_child_node_at(node, index, &child);
    if (result != 0) {
        return result;
    }
    if (field == 2) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        if (type != DOM_ELEMENT_NODE) {
            dom_node_unref(child);
            return 2;
        }
        result = pcore_relation_copy_element_id(child, value,
                value_capacity, out_bytes);
        dom_node_unref(child);
        return result;
    }
    text = NULL;
    if (field == 0) {
        err = dom_node_get_node_name(child, &text);
    } else if (field == 1) {
        err = dom_node_get_node_value(child, &text);
    } else {
        err = dom_node_get_text_content(child, &text);
    }
    if (err != DOM_NO_ERR || text == NULL) {
        if (text != NULL) {
            dom_string_unref(text);
        }
        dom_node_unref(child);
        return (err == DOM_NO_ERR) ? 2 : 1;
    }
    pcore_copy_dom_string(text, value, value_capacity, out_bytes);
    dom_string_unref(text);
    dom_node_unref(child);
    return 0;
}

static int pcore_is_text_like_type(dom_node_type type);

/* Append one CharacterData value to a bounded wholeText accumulator. */
static int pcore_whole_text_append(dom_string **aggregate, dom_node *node,
        int prepend)
{
    dom_string *data;
    dom_string *joined;
    dom_exception err;

    if (aggregate == NULL || node == NULL) {
        return 1;
    }
    data = NULL;
    if (dom_node_get_node_value(node, &data) != DOM_NO_ERR ||
            data == NULL) {
        if (data != NULL) {
            dom_string_unref(data);
        }
        return 1;
    }
    if (*aggregate == NULL) {
        *aggregate = data;
        return 0;
    }
    joined = NULL;
    if (prepend) {
        err = dom_string_concat(data, *aggregate, &joined);
    } else {
        err = dom_string_concat(*aggregate, data, &joined);
    }
    dom_string_unref(data);
    dom_string_unref(*aggregate);
    *aggregate = NULL;
    if (err != DOM_NO_ERR || joined == NULL) {
        if (joined != NULL) {
            dom_string_unref(joined);
        }
        return 1;
    }
    *aggregate = joined;
    return 0;
}

/* Return the logical-adjacent Text/CDATA projection for one direct child.
 * libdom's stock helper only recognises DOM_TEXT_NODE on this WM6 port, so
 * the public relation performs the small sibling walk itself.  Element,
 * Comment and processing-instruction nodes remain boundaries. */
static int pcore_relation_child_node_whole_text(dom_node *node,
        unsigned int index, char *value, int value_capacity, int *out_bytes)
{
    dom_node *child;
    dom_node *item;
    dom_nodelist *children;
    dom_node_type type;
    dom_string *whole;
    dom_exception err;
    dom_ulong length;
    unsigned int start;
    unsigned int end;
    unsigned int i;
    int result;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    child = NULL;
    result = pcore_relation_child_node_at(node, index, &child);
    if (result != 0) {
        return result;
    }
    if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
        dom_node_unref(child);
        return 1;
    }
    if (!pcore_is_text_like_type(type)) {
        dom_node_unref(child);
        return 2;
    }

    children = NULL;
    if (dom_node_get_child_nodes(node, &children) != DOM_NO_ERR ||
            children == NULL || dom_nodelist_get_length(children, &length) !=
            DOM_NO_ERR || (dom_ulong) index >= length) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref(child);
        return 1;
    }
    start = index;
    while (start > 0U) {
        item = NULL;
        err = dom_nodelist_item(children, (dom_ulong) (start - 1U), &item);
        if (err != DOM_NO_ERR || item == NULL) {
            if (item != NULL) {
                dom_node_unref(item);
            }
            dom_nodelist_unref(children);
            dom_node_unref(child);
            return 1;
        }
        if (dom_node_get_node_type(item, &type) != DOM_NO_ERR ||
                !pcore_is_text_like_type(type)) {
            dom_node_unref(item);
            break;
        }
        dom_node_unref(item);
        start--;
    }
    end = index;
    while ((dom_ulong) (end + 1U) < length) {
        item = NULL;
        err = dom_nodelist_item(children, (dom_ulong) (end + 1U), &item);
        if (err != DOM_NO_ERR || item == NULL) {
            if (item != NULL) {
                dom_node_unref(item);
            }
            dom_nodelist_unref(children);
            dom_node_unref(child);
            return 1;
        }
        if (dom_node_get_node_type(item, &type) != DOM_NO_ERR ||
                !pcore_is_text_like_type(type)) {
            dom_node_unref(item);
            break;
        }
        dom_node_unref(item);
        end++;
    }
    whole = NULL;
    for (i = start; i <= end; i++) {
        item = NULL;
        err = dom_nodelist_item(children, (dom_ulong) i, &item);
        if (err != DOM_NO_ERR || item == NULL ||
                pcore_whole_text_append(&whole, item, 0) != 0) {
            if (item != NULL) {
                dom_node_unref(item);
            }
            if (whole != NULL) {
                dom_string_unref(whole);
            }
            dom_nodelist_unref(children);
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(item);
    }
    dom_nodelist_unref(children);
    if (whole == NULL) {
        dom_node_unref(child);
        return 1;
    }
    pcore_copy_dom_string(whole, value, value_capacity, out_bytes);
    dom_string_unref(whole);
    dom_node_unref(child);
    return 0;
}

/* Project the image resource state that Core already owns into the typed DOM
 * relation bridge. This is a read-only snapshot: it never fetches, decodes or
 * lays out an image. Source selection is shared with the fetch/layout path;
 * a src/srcset-less image is complete with zero natural dimensions, an image
 * with a selected source is incomplete until a cached body has reached a
 * retained decode attempt, and a remembered fetch failure is complete with
 * zero dimensions. */
static int pcore_relation_image_resource(dom_document *doc,
        dom_element *element, unsigned int relation, int *out_number)
{
    dom_string *srcset;
    pcore_image_cache *cache;
    pcore_image_resource *entry;
    int has_srcset;
    char selected[PCORE_IMAGE_SOURCE_MAX_BYTES];
    int selected_bytes;
    int result;

    if (out_number == NULL) {
        return 1;
    }
    *out_number = 0;
    if (doc == NULL || element == NULL ||
            !pcore_element_name_is(element, "img")) {
        return 2;
    }
    srcset = NULL;
    result = pcore_relation_attribute_value(element, "srcset", &srcset);
    if (result == 1) {
        return 1;
    }
    has_srcset = srcset != NULL && dom_string_byte_length(srcset) > 0;
    selected_bytes = 0;
    selected[0] = '\0';
    result = pcore_image_selected_source((dom_node *) element, selected,
            sizeof(selected), &selected_bytes);
    if (result != 0) {
        if (srcset != NULL) {
            dom_string_unref(srcset);
        }
        return 1;
    }
    if (selected_bytes <= 0 || selected_bytes >= (int) sizeof(selected) ||
            selected[0] == '\0') {
        if (relation == PCORE_NODE_RELATION_IMAGE_COMPLETE) {
            *out_number = has_srcset ? 0 : 1;
        }
        if (srcset != NULL) {
            dom_string_unref(srcset);
        }
        return 0;
    }
    cache = pcore_image_cache_get(doc, 0);
    entry = pcore_image_cache_find(cache, selected);
    if (relation == PCORE_NODE_RELATION_IMAGE_COMPLETE) {
        if (entry != NULL &&
                (entry->state == PCORE_IMAGE_RESOURCE_STATE_FAILED ||
                 (entry->state == PCORE_IMAGE_RESOURCE_STATE_SUCCESS &&
                  entry->retained_attempted))) {
            *out_number = 1;
        }
    } else if (entry != NULL &&
            entry->state == PCORE_IMAGE_RESOURCE_STATE_SUCCESS &&
            entry->retained_attempted) {
        if (relation == PCORE_NODE_RELATION_IMAGE_NATURAL_WIDTH) {
            *out_number = entry->width > 0 ? entry->width : 0;
        } else if (relation == PCORE_NODE_RELATION_IMAGE_NATURAL_HEIGHT) {
            *out_number = entry->height > 0 ? entry->height : 0;
        } else {
            if (srcset != NULL) {
                dom_string_unref(srcset);
            }
            return 1;
        }
    } else if (relation != PCORE_NODE_RELATION_IMAGE_NATURAL_WIDTH &&
            relation != PCORE_NODE_RELATION_IMAGE_NATURAL_HEIGHT) {
        if (srcset != NULL) {
            dom_string_unref(srcset);
        }
        return 1;
    }
    if (srcset != NULL) {
        dom_string_unref(srcset);
    }
    return 0;
}

static int pcore_relation_image_current_source(dom_element *element,
        char *value, int value_capacity, int *out_bytes)
{
    char selected[PCORE_IMAGE_SOURCE_MAX_BYTES];
    int selected_bytes;
    int copy_bytes;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (element == NULL || value_capacity < 0 ||
            (value == NULL && value_capacity > 0) ||
            !pcore_element_name_is(element, "img")) {
        return 1;
    }
    selected[0] = '\0';
    selected_bytes = 0;
    if (pcore_image_selected_source((dom_node *) element, selected,
            sizeof(selected), &selected_bytes) != 0 || selected_bytes < 0 ||
            selected_bytes >= (int) sizeof(selected)) {
        return 2;
    }
    if (out_bytes != NULL) {
        *out_bytes = selected_bytes;
    }
    if (value == NULL || value_capacity <= 0 || selected_bytes == 0) {
        return 0;
    }
    copy_bytes = selected_bytes;
    if (copy_bytes > value_capacity - 1) {
        copy_bytes = value_capacity - 1;
    }
    memcpy(value, selected, (size_t) copy_bytes);
    value[copy_bytes] = '\0';
    return 0;
}

/* Return one component of the current border-box geometry. The relation
 * bridge intentionally exposes only integer CSS-pixel snapshots; it never
 * lends the internal box tree to a script host. Fragment components use the
 * same callback and add an index-bounded visual line snapshot. */
static int pcore_relation_layout_rect(dom_document *doc,
        dom_element *element, unsigned int relation, unsigned int index,
        int *out_number)
{
    int x;
    int y;
    int width;
    int height;
    int count;
    int ignored;
    int offset_width;
    int offset_height;
    int client_width;
    int client_height;
    int scroll_width;
    int scroll_height;
    int scroll_left;
    int scroll_top;

    if (out_number == NULL) {
        out_number = &ignored;
    }
    *out_number = 0;
    if (doc == NULL || element == NULL) {
        return 1;
    }
    if (relation == PCORE_NODE_RELATION_LAYOUT_OFFSET_WIDTH ||
            relation == PCORE_NODE_RELATION_LAYOUT_OFFSET_HEIGHT ||
            relation == PCORE_NODE_RELATION_LAYOUT_CLIENT_WIDTH ||
            relation == PCORE_NODE_RELATION_LAYOUT_CLIENT_HEIGHT ||
            relation == PCORE_NODE_RELATION_LAYOUT_SCROLL_WIDTH ||
            relation == PCORE_NODE_RELATION_LAYOUT_SCROLL_HEIGHT) {
        if (pcore_box_layout_metrics_for_node(doc, (dom_node *) element,
                &offset_width, &offset_height, &client_width, &client_height,
                &scroll_width, &scroll_height) != 0) {
            return 2;
        }
        switch (relation) {
        case PCORE_NODE_RELATION_LAYOUT_OFFSET_WIDTH:
            *out_number = offset_width;
            break;
        case PCORE_NODE_RELATION_LAYOUT_OFFSET_HEIGHT:
            *out_number = offset_height;
            break;
        case PCORE_NODE_RELATION_LAYOUT_CLIENT_WIDTH:
            *out_number = client_width;
            break;
        case PCORE_NODE_RELATION_LAYOUT_CLIENT_HEIGHT:
            *out_number = client_height;
            break;
        case PCORE_NODE_RELATION_LAYOUT_SCROLL_WIDTH:
            *out_number = scroll_width;
            break;
        case PCORE_NODE_RELATION_LAYOUT_SCROLL_HEIGHT:
            *out_number = scroll_height;
            break;
        default:
            return 1;
        }
        return 0;
    }
    if (relation == PCORE_NODE_RELATION_LAYOUT_SCROLL_LEFT ||
            relation == PCORE_NODE_RELATION_LAYOUT_SCROLL_TOP) {
        scroll_left = 0;
        scroll_top = 0;
        if (pcore_box_overflow_scroll_for_node(doc,
                (dom_node *) element, -1, -1, &scroll_left,
                &scroll_top) != 0) {
            return 2;
        }
        *out_number = (relation == PCORE_NODE_RELATION_LAYOUT_SCROLL_LEFT) ?
                scroll_left : scroll_top;
        return 0;
    }
    if (relation == PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_X ||
            relation == PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_Y) {
        if (pcore_box_overflow_axis_available(doc, (dom_node *) element,
                relation == PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_X ? 0 : 1,
                out_number) != 0) {
            return 2;
        }
        return 0;
    }
    if (relation == PCORE_NODE_RELATION_LAYOUT_CLIENT_X ||
            relation == PCORE_NODE_RELATION_LAYOUT_CLIENT_Y) {
        if (pcore_box_layout_client_origin_for_node(doc,
                (dom_node *) element, &x, &y) != 0) {
            return 2;
        }
        *out_number = relation == PCORE_NODE_RELATION_LAYOUT_CLIENT_X ?
                x : y;
        return 0;
    }
    if (relation == PCORE_NODE_RELATION_LAYOUT_FRAGMENT_COUNT) {
        count = pcore_box_layout_fragment_count(doc,
                (dom_node *) element);
        if (count < 0) {
            return 2;
        }
        *out_number = count;
        return 0;
    }
    if (relation == PCORE_NODE_RELATION_LAYOUT_FRAGMENT_X_AT ||
            relation == PCORE_NODE_RELATION_LAYOUT_FRAGMENT_Y_AT ||
            relation == PCORE_NODE_RELATION_LAYOUT_FRAGMENT_WIDTH_AT ||
            relation == PCORE_NODE_RELATION_LAYOUT_FRAGMENT_HEIGHT_AT) {
        if (pcore_box_layout_fragment_at(doc, (dom_node *) element, index,
                &x, &y, &width, &height) != 0) {
            return 2;
        }
        switch (relation) {
        case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_X_AT:
            *out_number = x;
            break;
        case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_Y_AT:
            *out_number = y;
            break;
        case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_WIDTH_AT:
            *out_number = width;
            break;
        case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_HEIGHT_AT:
            *out_number = height;
            break;
        default:
            return 1;
        }
        return 0;
    }
    if (pcore_box_geometry_for_node(doc, (dom_node *) element, &x, &y,
            &width, &height) != 0 || width < 0 || height < 0) {
        return 2;
    }
    switch (relation) {
    case PCORE_NODE_RELATION_LAYOUT_RECT_X:
        *out_number = x;
        break;
    case PCORE_NODE_RELATION_LAYOUT_RECT_Y:
        *out_number = y;
        break;
    case PCORE_NODE_RELATION_LAYOUT_RECT_WIDTH:
        *out_number = width;
        break;
    case PCORE_NODE_RELATION_LAYOUT_RECT_HEIGHT:
        *out_number = height;
        break;
    default:
        return 1;
    }
    return 0;
}

PCORE_API int PCore_NodeChildElementIdsById(HANDLE hDoc, const char *element_id,
        int max_children, char *out_buf, int out_cap, int *out_bytes,
        int *out_count, int *out_truncated)
{
    dom_element *parent;
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    char stack_id[256];
    char *identity;
    char *heap;
    char *grown;
    int capacity;
    int length;
    int copied;
    int bytes;
    int count;
    int truncated;
    int rc;
    int projection;

    if (out_bytes != NULL) *out_bytes = 0;
    if (out_count != NULL) *out_count = 0;
    if (out_truncated != NULL) *out_truncated = 0;
    if (hDoc == NULL || out_bytes == NULL || out_count == NULL ||
            out_truncated == NULL || out_cap < 0 || out_cap > 65536 ||
            (out_buf == NULL && out_cap > 0)) return -1;
    if (element_id == NULL || element_id[0] == '\0') return 2;
    if (max_children <= 0 || max_children > 256) max_children = 256;
    parent = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (parent == NULL) return 2;
    child = NULL;
    heap = NULL;
    capacity = sizeof(stack_id);
    bytes = 0; count = 0; truncated = 0; rc = 0;
    if (dom_node_get_first_child((dom_node *) parent, &child) != DOM_NO_ERR)
        rc = -1;
    while (rc == 0 && child != NULL) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            rc = -1; break;
        }
        if (type == DOM_ELEMENT_NODE) {
            length = 0;
            identity = heap != NULL ? heap : stack_id;
            projection = pcore_relation_copy_element_id(child,
                    truncated ? NULL : identity,
                    truncated ? 0 : capacity, &length);
            if (projection == 1) { rc = -1; break; }
            if (projection == 0) {
                count++;
                if (count > max_children) { truncated = 1; break; }
                if (length < 0) { rc = -1; break; }
                if (length > out_cap - bytes - 4) truncated = 1;
                if (!truncated) {
                    if (length >= capacity) {
                        grown = (char *) realloc(heap, (size_t) length + 1);
                        if (grown == NULL) { rc = -1; break; }
                        heap = grown; capacity = length + 1;
                        identity = heap;
                        copied = 0;
                        if (pcore_relation_copy_element_id(child, identity,
                                capacity, &copied) != 0 || copied != length) {
                            rc = -1; break;
                        }
                    }
                    out_buf[bytes++] = (char) (length & 255);
                    out_buf[bytes++] = (char) ((length >> 8) & 255);
                    out_buf[bytes++] = (char) ((length >> 16) & 255);
                    out_buf[bytes++] = (char) ((length >> 24) & 255);
                    if (length > 0) memcpy(out_buf + bytes, identity, (size_t) length);
                    bytes += length;
                }
            }
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            if (next != NULL) dom_node_unref(next);
            rc = -1; break;
        }
        dom_node_unref(child);
        child = next;
    }
    if (child != NULL) dom_node_unref(child);
    dom_node_unref(parent);
    free(heap);
    if (rc != 0) return rc;
    *out_bytes = bytes; *out_count = count; *out_truncated = truncated;
    return truncated ? 1 : 0;
}

PCORE_API int PCore_NodeRelationById(HANDLE hDoc, const char *element_id,
        unsigned int relation, unsigned int index, char *out_value,
        int value_capacity, int *out_bytes, int *out_number)
{
    dom_element *element;
    int count;
    int found;
    int err;
    dom_element *root;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (out_number != NULL) {
        *out_number = 0;
    }
    if (out_value != NULL && value_capacity > 0) {
        out_value[0] = '\0';
    }
    root = NULL;
    if (hDoc == NULL || element_id == NULL || element_id[0] == '\0' ||
            (out_value == NULL && value_capacity > 0) || value_capacity < 0) {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 2;
    }
    err = 1;
    count = 0;
    found = 0;
    switch (relation) {
    case PCORE_NODE_RELATION_PARENT_ELEMENT:
        err = pcore_relation_parent((dom_node *) element, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_FIRST_CHILD:
        err = pcore_relation_child_at((dom_node *) element, index, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_LAST_CHILD:
        if (pcore_relation_child_count((dom_node *) element, &count) == 0 &&
                count > 0) {
            err = pcore_relation_child_at((dom_node *) element,
                    (unsigned int) (count - 1), out_value, value_capacity,
                    out_bytes);
        } else {
            err = count == 0 ? 2 : 1;
        }
        break;
    case PCORE_NODE_RELATION_PREVIOUS_SIBLING:
        err = pcore_relation_sibling((dom_node *) element, 1, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_NEXT_SIBLING:
        err = pcore_relation_sibling((dom_node *) element, 0, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CHILD_COUNT:
        err = pcore_relation_child_count((dom_node *) element, &count);
        if (err == 0 && out_number != NULL) {
            *out_number = count;
        }
        break;
    case PCORE_NODE_RELATION_TAG_NAME:
        err = pcore_relation_copy_node_name((dom_node *) element, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_FORM_OWNER:
        err = pcore_relation_form_owner((dom_document *) hDoc,
                (dom_node *) element, out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_FORM_CONTROL_DISABLED:
        {
            bool applies;
            bool disabled;

            applies = false;
            disabled = false;
            err = pcore_node_effectively_disabled((dom_node *) element,
                    &applies, &disabled);
            if (err == 0 && !applies) {
                err = 2;
            }
            if (err == 0) {
                if (out_bytes != NULL) {
                    *out_bytes = 1;
                }
                if (out_value != NULL && value_capacity > 0) {
                    if (value_capacity > 1) {
                        out_value[0] = disabled ? '1' : '0';
                        out_value[1] = '\0';
                    } else {
                        out_value[0] = '\0';
                    }
                }
            }
        }
        break;
    case PCORE_NODE_RELATION_FORM_OPTION_DEFAULT_SELECTED:
        if (!pcore_element_name_is(element, "option")) {
            err = 2;
        } else {
            bool default_selected;

            default_selected = false;
            err = dom_html_option_element_get_default_selected(
                    (dom_html_option_element *) element, &default_selected);
            if (err == DOM_NO_ERR && out_number != NULL) {
                *out_number = default_selected ? 1 : 0;
            }
        }
        break;
    case PCORE_NODE_RELATION_IMAGE_NATURAL_WIDTH:
    case PCORE_NODE_RELATION_IMAGE_NATURAL_HEIGHT:
    case PCORE_NODE_RELATION_IMAGE_COMPLETE:
        err = pcore_relation_image_resource((dom_document *) hDoc, element,
                relation, out_number);
        break;
    case PCORE_NODE_RELATION_IMAGE_CURRENT_SRC:
        err = pcore_relation_image_current_source(element, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_LABEL_CONTROL:
        err = pcore_relation_label_control((dom_document *) hDoc, element,
                out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CONTROL_LABEL_COUNT:
        err = pcore_relation_control_labels((dom_document *) hDoc, element,
                (unsigned int) -1, NULL, 0, NULL, &count);
        if (err == 0 && out_number != NULL) {
            *out_number = count;
        }
        break;
    case PCORE_NODE_RELATION_CONTROL_LABEL_AT:
        err = pcore_relation_control_labels((dom_document *) hDoc, element,
                index, out_value, value_capacity, out_bytes, NULL);
        break;
    case PCORE_NODE_RELATION_FORM_CONTROL_COUNT:
        if (!pcore_element_name_is(element, "form")) {
            err = 0;
            count = 0;
        } else {
            if (dom_document_get_document_element((dom_document *) hDoc,
                    &root) != DOM_NO_ERR || root == NULL) {
                err = 1;
            } else {
                err = pcore_relation_walk_form_elements((dom_node *) root,
                        (dom_document *) hDoc, element,
                        (unsigned int) -1, &count, NULL, 0, NULL, &found);
                dom_node_unref((dom_node *) root);
                root = NULL;
            }
        }
        if (err == 0 && out_number != NULL) {
            *out_number = count;
        }
        break;
    case PCORE_NODE_RELATION_FORM_CONTROL_AT:
        if (!pcore_element_name_is(element, "form")) {
            err = 2;
        } else {
            if (dom_document_get_document_element((dom_document *) hDoc,
                    &root) != DOM_NO_ERR || root == NULL) {
                err = 1;
            } else {
                err = pcore_relation_walk_form_elements((dom_node *) root,
                        (dom_document *) hDoc, element, index, &count,
                        out_value, value_capacity, out_bytes, &found);
                dom_node_unref((dom_node *) root);
                root = NULL;
            }
            if (err == 0 && !found) {
                err = 2;
            }
        }
        break;
    case PCORE_NODE_RELATION_ATTRIBUTE_COUNT:
        err = pcore_relation_attribute_count(element, &count);
        if (err == 0 && out_number != NULL) {
            *out_number = count;
        }
        break;
    case PCORE_NODE_RELATION_ATTRIBUTE_NAME_AT:
        err = pcore_relation_attribute_field(element, index, 0, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_ATTRIBUTE_VALUE_AT:
        err = pcore_relation_attribute_field(element, index, 1, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_COUNT:
        err = pcore_relation_child_node_count((dom_node *) element, &count);
        if (err == 0 && out_number != NULL) {
            *out_number = count;
        }
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_TYPE_AT:
        err = pcore_relation_child_node_type((dom_node *) element, index,
                &count);
        if (err == 0 && out_number != NULL) {
            *out_number = count;
        }
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_NAME_AT:
        err = pcore_relation_child_node_field((dom_node *) element, index,
                0, out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_VALUE_AT:
        err = pcore_relation_child_node_field((dom_node *) element, index,
                1, out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_ID_AT:
        err = pcore_relation_child_node_field((dom_node *) element, index,
                2, out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_TEXT_AT:
        err = pcore_relation_child_node_field((dom_node *) element, index,
                3, out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_CHILD_NODE_WHOLE_TEXT:
        err = pcore_relation_child_node_whole_text((dom_node *) element,
                index, out_value, value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_ELEMENT_INNER_HTML:
        err = pcore_relation_element_html(element, 0, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_ELEMENT_OUTER_HTML:
        err = pcore_relation_element_html(element, 1, out_value,
                value_capacity, out_bytes);
        break;
    case PCORE_NODE_RELATION_LAYOUT_RECT_X:
    case PCORE_NODE_RELATION_LAYOUT_RECT_Y:
    case PCORE_NODE_RELATION_LAYOUT_RECT_WIDTH:
    case PCORE_NODE_RELATION_LAYOUT_RECT_HEIGHT:
        err = pcore_relation_layout_rect((dom_document *) hDoc, element,
                relation, index, out_number);
        break;
    case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_COUNT:
    case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_X_AT:
    case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_Y_AT:
    case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_WIDTH_AT:
    case PCORE_NODE_RELATION_LAYOUT_FRAGMENT_HEIGHT_AT:
        err = pcore_relation_layout_rect((dom_document *) hDoc, element,
                relation, index, out_number);
        break;
    case PCORE_NODE_RELATION_LAYOUT_OFFSET_WIDTH:
    case PCORE_NODE_RELATION_LAYOUT_OFFSET_HEIGHT:
    case PCORE_NODE_RELATION_LAYOUT_CLIENT_WIDTH:
    case PCORE_NODE_RELATION_LAYOUT_CLIENT_HEIGHT:
    case PCORE_NODE_RELATION_LAYOUT_SCROLL_WIDTH:
    case PCORE_NODE_RELATION_LAYOUT_SCROLL_HEIGHT:
        err = pcore_relation_layout_rect((dom_document *) hDoc, element,
                relation, index, out_number);
        break;
    case PCORE_NODE_RELATION_LAYOUT_SCROLL_LEFT:
    case PCORE_NODE_RELATION_LAYOUT_SCROLL_TOP:
    case PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_X:
    case PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_Y:
    case PCORE_NODE_RELATION_LAYOUT_CLIENT_X:
    case PCORE_NODE_RELATION_LAYOUT_CLIENT_Y:
        err = pcore_relation_layout_rect((dom_document *) hDoc, element,
                relation, index, out_number);
        break;
    default:
        err = 1;
        break;
    }
    dom_node_unref((dom_node *) element);
    return err;
}

/* libdom 0.4.2 stores input.value in the value attribute. Freeze the parsed
 * default before the first live-value write so reset keeps browser semantics. */
static int pcore_dom_input_preserve_default(
        dom_html_input_element *input)
{
    dom_string *default_value;
    dom_string *current_value;
    dom_string *empty;
    dom_exception error;

    default_value = NULL;
    current_value = NULL;
    empty = NULL;
    if (dom_html_input_element_get_default_value(input,
            &default_value) != DOM_NO_ERR) {
        return 0;
    }
    if (default_value != NULL) {
        dom_string_unref(default_value);
        return 1;
    }
    if (dom_html_input_element_get_value(input, &current_value) !=
            DOM_NO_ERR) {
        return 0;
    }
    if (current_value == NULL &&
            dom_string_create((const uint8_t *) "", 0, &empty) !=
                    DOM_NO_ERR) {
        return 0;
    }
    error = dom_html_input_element_set_default_value(input,
            (current_value != NULL) ? current_value : empty);
    if (current_value != NULL) { dom_string_unref(current_value); }
    if (empty != NULL) { dom_string_unref(empty); }
    return (error == DOM_NO_ERR) ? 1 : 0;
}

PCORE_API int PCore_NodeExistsById(HANDLE hDoc, const char *element_id)
{
    dom_element *element;

    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 0;
    }
    dom_node_unref((dom_node *) element);
    return 1;
}

PCORE_API int PCore_NodeTextContentById(HANDLE hDoc, const char *element_id,
        char *text, int text_capacity, int *out_bytes)
{
    dom_element *element;
    dom_string *content;
    dom_exception err;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (text != NULL && text_capacity > 0) {
        text[0] = '\0';
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    content = NULL;
    err = dom_node_get_text_content((dom_node *) element, &content);
    if (err != DOM_NO_ERR) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    if (content == NULL) {
        dom_node_unref((dom_node *) element);
        return 0;
    }
    pcore_copy_dom_string(content, text, text_capacity, out_bytes);
    dom_string_unref(content);
    dom_node_unref((dom_node *) element);
    return 0;
}

/* Resolve the first direct <title> child of the document head.  The head is
 * returned retained even when no title exists so the setter can create one in
 * the same bounded transaction.  Return 0 for a traversable head, 2 when the
 * parsed document has no head, and 1 for another DOM failure. */
static int pcore_document_find_title(dom_document *doc,
        dom_element **out_head, dom_element **out_title)
{
    dom_element *head;
    dom_node *child;
    dom_node *next;
    dom_node_type type;

    if (out_head != NULL) {
        *out_head = NULL;
    }
    if (out_title != NULL) {
        *out_title = NULL;
    }
    if (doc == NULL || out_head == NULL || out_title == NULL) {
        return 1;
    }
    head = pcore_document_structural_element(doc,
            PCORE_DOCUMENT_HEAD_TOKEN);
    if (head == NULL) {
        return 2;
    }
    child = NULL;
    if (dom_node_get_first_child((dom_node *) head, &child) != DOM_NO_ERR) {
        dom_node_unref((dom_node *) head);
        return 1;
    }
    while (child != NULL) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref((dom_node *) head);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) child, "title")) {
            *out_head = head;
            *out_title = (dom_element *) child;
            return 0;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref((dom_node *) head);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    *out_head = head;
    return 0;
}

PCORE_API int PCore_DocumentTitle(HANDLE hDoc, char *text,
        int text_capacity, int *out_bytes)
{
    dom_element *head;
    dom_element *title;
    dom_string *content;
    int result;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (text != NULL && text_capacity > 0) {
        text[0] = '\0';
    }
    if (hDoc == NULL || text_capacity < 0 ||
            (text == NULL && text_capacity != 0)) {
        return 1;
    }
    head = NULL;
    title = NULL;
    result = pcore_document_find_title((dom_document *) hDoc, &head, &title);
    if (result == 2) {
        return 0;
    }
    if (result != 0) {
        return 1;
    }
    if (title == NULL) {
        dom_node_unref((dom_node *) head);
        return 0;
    }
    content = NULL;
    if (dom_node_get_text_content((dom_node *) title, &content) !=
            DOM_NO_ERR) {
        dom_node_unref((dom_node *) title);
        dom_node_unref((dom_node *) head);
        return 1;
    }
    if (content != NULL) {
        pcore_copy_dom_string(content, text, text_capacity, out_bytes);
        dom_string_unref(content);
    }
    dom_node_unref((dom_node *) title);
    dom_node_unref((dom_node *) head);
    return 0;
}

PCORE_API int PCore_DocumentSetTitle(HANDLE hDoc, const char *text)
{
    dom_document *doc;
    dom_element *head;
    dom_element *title;
    dom_string *tag;
    dom_string *content;
    dom_node *inserted;
    dom_exception err;
    size_t length;
    int result;

    if (hDoc == NULL || text == NULL) {
        return 1;
    }
    length = strlen(text);
    if (length > PCORE_DOCUMENT_TITLE_MAX_BYTES ||
            !pcore_contenteditable_utf8_valid(text)) {
        return 3;
    }
    doc = (dom_document *) hDoc;
    head = NULL;
    title = NULL;
    result = pcore_document_find_title(doc, &head, &title);
    if (result == 2) {
        return 2;
    }
    if (result != 0) {
        return 1;
    }
    content = NULL;
    if (dom_string_create((const uint8_t *) text, length, &content) !=
            DOM_NO_ERR || content == NULL) {
        if (title != NULL) {
            dom_node_unref((dom_node *) title);
        }
        dom_node_unref((dom_node *) head);
        return 1;
    }
    if (title != NULL) {
        err = dom_node_set_text_content((dom_node *) title, content);
        dom_string_unref(content);
        dom_node_unref((dom_node *) title);
        dom_node_unref((dom_node *) head);
        if (err != DOM_NO_ERR) {
            return 1;
        }
        pcore_render_invalidate(doc);
        return 0;
    }
    tag = NULL;
    if (dom_string_create((const uint8_t *) "title", 5, &tag) !=
            DOM_NO_ERR || tag == NULL) {
        dom_string_unref(content);
        dom_node_unref((dom_node *) head);
        return 1;
    }
    title = NULL;
    err = dom_document_create_element(doc, tag, &title);
    dom_string_unref(tag);
    if (err != DOM_NO_ERR || title == NULL) {
        dom_string_unref(content);
        if (title != NULL) {
            dom_node_unref((dom_node *) title);
        }
        dom_node_unref((dom_node *) head);
        return 1;
    }
    err = dom_node_set_text_content((dom_node *) title, content);
    dom_string_unref(content);
    if (err == DOM_NO_ERR) {
        inserted = NULL;
        err = dom_node_insert_before((dom_node *) head,
                (dom_node *) title, NULL, &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
    }
    dom_node_unref((dom_node *) title);
    dom_node_unref((dom_node *) head);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    pcore_render_invalidate(doc);
    return 0;
}

/* Resolve the enumerated contenteditable attribute while retaining the
 * browser's inheritance rule. The input node is owned by the caller and is
 * consumed by this helper; every parent returned by libdom is released before
 * the result is returned. Unknown values inherit from the parent. */
static int pcore_contenteditable_mode_take(dom_node *node, int *out_mode)
{
    dom_string *name;
    dom_string *value;
    dom_node *parent;
    dom_node_type node_type;
    const char *data;
    const char *token;
    size_t length;
    size_t start;
    size_t end;
    size_t token_length;
    size_t i;
    int mode;
    int recognized;

    if (out_mode != NULL) {
        *out_mode = PCORE_CONTENTEDITABLE_MODE_NONE;
    }
    if (node == NULL || out_mode == NULL) {
        if (node != NULL) {
            dom_node_unref(node);
        }
        return 1;
    }
    name = NULL;
    if (dom_string_create((const uint8_t *) "contenteditable", 15,
            &name) != DOM_NO_ERR || name == NULL) {
        dom_node_unref(node);
        return 1;
    }
    mode = PCORE_CONTENTEDITABLE_MODE_NONE;
    while (node != NULL) {
        if (dom_node_get_node_type(node, &node_type) != DOM_NO_ERR) {
            dom_string_unref(name);
            dom_node_unref(node);
            return 1;
        }
        if (node_type != DOM_ELEMENT_NODE) {
            dom_node_unref(node);
            break;
        }
        value = NULL;
        if (dom_element_get_attribute((dom_element *) node, name, &value) !=
                DOM_NO_ERR) {
            dom_string_unref(name);
            dom_node_unref(node);
            return 1;
        }
        recognized = 0;
        if (value != NULL) {
            data = dom_string_data(value);
            length = dom_string_byte_length(value);
            if (data == NULL && length != 0) {
                dom_string_unref(value);
                dom_string_unref(name);
                dom_node_unref(node);
                return 1;
            }
            start = 0;
            end = length;
            while (start < end && (data[start] == ' ' ||
                    data[start] == '\t' || data[start] == '\r' ||
                    data[start] == '\n' || data[start] == '\f')) {
                start++;
            }
            while (end > start && (data[end - 1] == ' ' ||
                    data[end - 1] == '\t' || data[end - 1] == '\r' ||
                    data[end - 1] == '\n' || data[end - 1] == '\f')) {
                end--;
            }
            token = NULL;
            if (start == end) {
                recognized = 1;
                mode = PCORE_CONTENTEDITABLE_MODE_TEXT;
            } else if (end - start == 4) {
                token = "true";
            } else if (end - start == 5) {
                token = "false";
            } else if (end - start == 14) {
                token = "plaintext-only";
            }
            if (!recognized && token != NULL) {
                token_length = strlen(token);
                if (token_length == end - start) {
                    recognized = 1;
                    for (i = 0; i < token_length; i++) {
                        char a;
                        char b;

                        a = data[start + i];
                        b = token[i];
                        if (a >= 'A' && a <= 'Z') {
                            a = (char) (a + ('a' - 'A'));
                        }
                        if (a != b) {
                            recognized = 0;
                            break;
                        }
                    }
                    if (recognized) {
                        mode = (token[0] == 'f') ?
                                PCORE_CONTENTEDITABLE_MODE_NONE :
                                (token[0] == 'p' ?
                                PCORE_CONTENTEDITABLE_MODE_PLAINTEXT_ONLY :
                                PCORE_CONTENTEDITABLE_MODE_TEXT);
                    }
                }
            }
            dom_string_unref(value);
        }
        if (recognized) {
            dom_string_unref(name);
            dom_node_unref(node);
            *out_mode = mode;
            return 0;
        }
        parent = NULL;
        if (dom_node_get_parent_node(node, &parent) != DOM_NO_ERR) {
            dom_string_unref(name);
            dom_node_unref(node);
            return 1;
        }
        dom_node_unref(node);
        node = parent;
    }
    dom_string_unref(name);
    *out_mode = PCORE_CONTENTEDITABLE_MODE_NONE;
    return 0;
}

int pcore_contenteditable_mode(dom_node *node, int *out_mode)
{
    if (node == NULL || out_mode == NULL) {
        if (out_mode != NULL) {
            *out_mode = PCORE_CONTENTEDITABLE_MODE_NONE;
        }
        return 1;
    }
    return pcore_contenteditable_mode_take(dom_node_ref(node), out_mode);
}

PCORE_API int PCore_ContentEditableInfoById(HANDLE hDoc,
        const char *element_id, PCoreContentEditableInfo *out_info)
{
    dom_element *element;
    dom_string *content;
    int mode;
    size_t bytes;

    if (out_info == NULL || out_info->size < sizeof(*out_info) ||
            hDoc == NULL || element_id == NULL || element_id[0] == '\0') {
        return 1;
    }
    out_info->editable = 0;
    out_info->mode = PCORE_CONTENTEDITABLE_MODE_NONE;
    out_info->text_bytes = 0;
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    content = NULL;
    if (dom_node_get_text_content((dom_node *) element, &content) !=
            DOM_NO_ERR || content == NULL) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    bytes = dom_string_byte_length(content);
    dom_string_unref(content);
    if (bytes > (size_t) INT_MAX ||
            pcore_contenteditable_mode_take((dom_node *) element, &mode) !=
            0) {
        return 1;
    }
    out_info->mode = mode;
    out_info->editable = mode != PCORE_CONTENTEDITABLE_MODE_NONE ? 1 : 0;
    out_info->text_bytes = (int) bytes;
    return 0;
}

PCORE_API int PCore_ContentEditableSetTextById(HANDLE hDoc,
        const char *element_id, const char *text)
{
    dom_element *element;
    dom_string *content;
    int mode;
    size_t bytes;
    dom_exception error;

    if (hDoc == NULL || element_id == NULL || element_id[0] == '\0' ||
            text == NULL) {
        return 1;
    }
    bytes = strlen(text);
    if (bytes > PCORE_CONTENTEDITABLE_TEXT_MAX_BYTES) {
        return 3;
    }
    /* The core is UTF-8 at its public boundary. Keep malformed input from
     * entering the DOM even though libdom itself stores byte strings. */
    if (!pcore_contenteditable_utf8_valid(text)) {
        return 3;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    if (pcore_contenteditable_mode_take((dom_node *) element, &mode) != 0) {
        return 1;
    }
    if (mode == PCORE_CONTENTEDITABLE_MODE_NONE) {
        return 2;
    }
    content = NULL;
    if (dom_string_create((const uint8_t *) text, bytes, &content) !=
            DOM_NO_ERR || content == NULL) {
        return 1;
    }
    error = dom_node_set_text_content((dom_node *) element, content);
    dom_string_unref(content);
    if (error == DOM_NO_ERR) {
        pcore_render_invalidate((dom_document *) hDoc);
    }
    return (error == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeSetTextContentById(HANDLE hDoc,
        const char *element_id, const char *text)
{
    dom_element *element;
    dom_string *content;
    dom_exception err;

    if (text == NULL) {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    content = NULL;
    if (dom_string_create((const uint8_t *) text, strlen(text), &content) !=
            DOM_NO_ERR || content == NULL) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    err = dom_node_set_text_content((dom_node *) element, content);
    dom_string_unref(content);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate((dom_document *) hDoc);
    }
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* bounded parser-backed Element.innerHTML mutation                    */

typedef struct pcore_html_mutation_scan {
    dom_document *doc;
    dom_element *target;
    int allow_existing_inside_target;
    int allow_existing_target;
    int reject_script_elements;
    dom_string *id_name;
    dom_string *ids[PCORE_NODE_HTML_MUTATION_MAX_NODES];
    unsigned int node_count;
    unsigned int id_count;
} pcore_html_mutation_scan;

static void pcore_html_mutation_scan_release(pcore_html_mutation_scan *scan)
{
    unsigned int i;

    if (scan == NULL) {
        return;
    }
    for (i = 0; i < scan->id_count; i++) {
        if (scan->ids[i] != NULL) {
            dom_string_unref(scan->ids[i]);
            scan->ids[i] = NULL;
        }
    }
    scan->id_count = 0;
}

/* Test a retained element against an ancestor without borrowing any parent
 * pointer across the loop.  dom_node_get_parent_node returns a new reference
 * on every successful step, which keeps this safe on libdom's pending-list
 * implementation when the old subtree is detached later. */
static int pcore_html_mutation_is_inside(dom_node *node, dom_node *ancestor)
{
    dom_node *cursor;
    dom_node *parent;
    int inside;

    if (node == NULL || ancestor == NULL) {
        return 0;
    }
    cursor = dom_node_ref(node);
    inside = 0;
    while (cursor != NULL) {
        if (cursor == ancestor) {
            inside = 1;
            dom_node_unref(cursor);
            break;
        }
        parent = NULL;
        if (dom_node_get_parent_node(cursor, &parent) != DOM_NO_ERR) {
            dom_node_unref(cursor);
            break;
        }
        dom_node_unref(cursor);
        cursor = parent;
    }
    return inside;
}

/* Validate one id before the fragment is attached. Existing ids are allowed
 * only when they belong to the subtree about to be replaced (or are the
 * addressed element itself): the old node is then removed before the new
 * fragment takes over its id. */
static int pcore_html_mutation_scan_id(pcore_html_mutation_scan *scan,
        dom_string *id_value)
{
    dom_element *existing;
    const char *id_data;
    unsigned int i;

    if (scan == NULL || id_value == NULL) {
        return 1;
    }
    id_data = dom_string_data(id_value);
    if (id_data == NULL || id_data[0] == '\0') {
        return 0;
    }
    for (i = 0; i < scan->id_count; i++) {
        if (dom_string_isequal(scan->ids[i], id_value)) {
            return 3;
        }
    }
    existing = pcore_element_by_id(scan->doc, id_data);
    if (existing != NULL) {
        if (!scan->allow_existing_inside_target || scan->target == NULL ||
                ((dom_node *) existing == (dom_node *) scan->target &&
                !scan->allow_existing_target) ||
                ((dom_node *) existing != (dom_node *) scan->target &&
                !pcore_html_mutation_is_inside((dom_node *) existing,
                (dom_node *) scan->target))) {
            dom_node_unref((dom_node *) existing);
            return 3;
        }
        dom_node_unref((dom_node *) existing);
    }
    if (scan->id_count >= PCORE_NODE_HTML_MUTATION_MAX_NODES) {
        return 3;
    }
    scan->ids[scan->id_count] = dom_string_ref(id_value);
    scan->id_count++;
    return 0;
}

static int pcore_html_mutation_scan_node(pcore_html_mutation_scan *scan,
        dom_node *node, unsigned int depth)
{
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    dom_string *id_value;
    dom_exception err;
    unsigned int child_count;
    int result;

    if (scan == NULL || node == NULL) {
        return 1;
    }
    if (depth == 0 || depth > PCORE_NODE_HTML_MUTATION_MAX_DEPTH) {
        return 3;
    }
    if (scan->node_count >= PCORE_NODE_HTML_MUTATION_MAX_NODES) {
        return 3;
    }
    if (dom_node_get_node_type(node, &type) != DOM_NO_ERR) {
        return 1;
    }
    if (type != DOM_ELEMENT_NODE && type != DOM_TEXT_NODE &&
            type != DOM_COMMENT_NODE && type != DOM_CDATA_SECTION_NODE) {
        return 3;
    }
    if (type == DOM_ELEMENT_NODE && scan->reject_script_elements &&
            pcore_element_name_is((dom_element *) node, "script")) {
        return 3;
    }
    scan->node_count++;
    if (type != DOM_ELEMENT_NODE) {
        return 0;
    }

    id_value = NULL;
    err = dom_element_get_attribute((dom_element *) node, scan->id_name,
            &id_value);
    if (err != DOM_NO_ERR) {
        if (id_value != NULL) {
            dom_string_unref(id_value);
        }
        return 1;
    }
    if (id_value != NULL) {
        result = pcore_html_mutation_scan_id(scan, id_value);
        dom_string_unref(id_value);
        if (result != 0) {
            return result;
        }
    }

    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return 1;
    }
    child_count = 0;
    while (child != NULL) {
        child_count++;
        if (child_count > PCORE_NODE_HTML_MUTATION_MAX_CHILDREN) {
            dom_node_unref(child);
            return 3;
        }
        result = pcore_html_mutation_scan_node(scan, child, depth + 1);
        if (result != 0) {
            dom_node_unref(child);
            return result;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

static int pcore_html_mutation_scan_fragment(pcore_html_mutation_scan *scan,
        dom_document_fragment *fragment)
{
    dom_node *child;
    dom_node *next;
    unsigned int child_count;
    int result;

    if (scan == NULL || fragment == NULL) {
        return 1;
    }
    child = NULL;
    if (dom_node_get_first_child((dom_node *) fragment, &child) !=
            DOM_NO_ERR) {
        return 1;
    }
    child_count = 0;
    while (child != NULL) {
        child_count++;
        if (child_count > PCORE_NODE_HTML_MUTATION_MAX_CHILDREN) {
            dom_node_unref(child);
            return 3;
        }
        result = pcore_html_mutation_scan_node(scan, child, 1);
        if (result != 0) {
            dom_node_unref(child);
            return result;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

/* Fragment parsing is deliberately non-scripting.  In that mode Hubbub may
 * represent a script start tag as inert text instead of a DOM Element, so a
 * caller that must reject script insertion cannot rely on the detached tree
 * alone.  The document.write boundary is fail-closed for any ASCII
 * case-insensitive <script> start token with a real tag-name boundary. */
static int pcore_html_mutation_contains_script_tag(const char *html,
        size_t length)
{
    size_t i;
    size_t j;
    unsigned char c;

    if (html == NULL || length < 7) {
        return 0;
    }
    for (i = 0; i + 7 <= length; i++) {
        if (html[i] != '<') {
            continue;
        }
        j = i + 1;
        if (html[j] == '/' || html[j] == '!' || html[j] == '?') {
            continue;
        }
        if (j + 6 > length ||
                (html[j] != 's' && html[j] != 'S') ||
                (html[j + 1] != 'c' && html[j + 1] != 'C') ||
                (html[j + 2] != 'r' && html[j + 2] != 'R') ||
                (html[j + 3] != 'i' && html[j + 3] != 'I') ||
                (html[j + 4] != 'p' && html[j + 4] != 'P') ||
                (html[j + 5] != 't' && html[j + 5] != 'T')) {
            continue;
        }
        if (j + 6 == length) {
            return 1;
        }
        c = (unsigned char) html[j + 6];
        if (c == '>' || c == '/' || c == ' ' || c == '\t' ||
                c == '\r' || c == '\n' || c == '\f') {
            return 1;
        }
    }
    return 0;
}

static int pcore_html_mutation_parse_fragment(dom_document *doc,
        const char *html, size_t length, dom_document_fragment **out_fragment)
{
    dom_hubbub_parser_params params;
    dom_hubbub_parser *parser;
    dom_document_fragment *fragment;
    dom_document_fragment *normalized;
    dom_node *top;
    dom_node *body;
    dom_node *child;
    dom_node *next;
    dom_node *removed;
    dom_node *inserted;
    dom_node_type type;
    dom_exception err;
    dom_hubbub_error derr;

    if (out_fragment != NULL) {
        *out_fragment = NULL;
    }
    if (doc == NULL || html == NULL || out_fragment == NULL) {
        return 1;
    }
    memset(&params, 0, sizeof(params));
    params.enc = "UTF-8";
    params.fix_enc = true;
    params.enable_script = false;
    parser = NULL;
    fragment = NULL;
    derr = dom_hubbub_fragment_parser_create(&params, doc, &parser,
            &fragment);
    if (derr != DOM_HUBBUB_OK || parser == NULL || fragment == NULL) {
        if (fragment != NULL) {
            dom_node_unref((dom_node *) fragment);
        }
        if (parser != NULL) {
            dom_hubbub_parser_destroy(parser);
        }
        return 1;
    }
    derr = dom_hubbub_parser_parse_chunk(parser, (const uint8_t *) html,
            length);
    if (derr == DOM_HUBBUB_OK) {
        derr = dom_hubbub_parser_completed(parser);
    }
    dom_hubbub_parser_destroy(parser);
    parser = NULL;
    if (derr != DOM_HUBBUB_OK) {
        dom_node_unref((dom_node *) fragment);
        return 1;
    }

    top = NULL;
    if (dom_node_get_first_child((dom_node *) fragment, &top) != DOM_NO_ERR) {
        dom_node_unref((dom_node *) fragment);
        return 1;
    }
    if (top == NULL || dom_node_get_node_type(top, &type) != DOM_NO_ERR ||
            type != DOM_ELEMENT_NODE ||
            !pcore_element_name_is((dom_element *) top, "html")) {
        if (top != NULL) {
            dom_node_unref(top);
        }
        *out_fragment = fragment;
        return 0;
    }
    body = NULL;
    child = NULL;
    if (dom_node_get_first_child(top, &child) != DOM_NO_ERR) {
        dom_node_unref(top);
        dom_node_unref((dom_node *) fragment);
        return 1;
    }
    while (child != NULL) {
        if (dom_node_get_node_type(child, &type) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref(top);
            dom_node_unref((dom_node *) fragment);
            return 1;
        }
        if (type == DOM_ELEMENT_NODE &&
                pcore_element_name_is((dom_element *) child, "body")) {
            body = child;
            break;
        }
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref(top);
            dom_node_unref((dom_node *) fragment);
            return 1;
        }
        dom_node_unref(child);
        child = next;
    }
    if (body == NULL) {
        if (child != NULL) {
            dom_node_unref(child);
        }
        dom_node_unref(top);
        dom_node_unref((dom_node *) fragment);
        return 1;
    }
    normalized = NULL;
    err = dom_document_create_document_fragment(doc, &normalized);
    if (err != DOM_NO_ERR || normalized == NULL) {
        dom_node_unref((dom_node *) body);
        dom_node_unref(top);
        dom_node_unref((dom_node *) fragment);
        return 1;
    }
    child = NULL;
    if (dom_node_get_first_child(body, &child) != DOM_NO_ERR) {
        dom_node_unref((dom_node *) normalized);
        dom_node_unref((dom_node *) body);
        dom_node_unref(top);
        dom_node_unref((dom_node *) fragment);
        return 1;
    }
    while (child != NULL) {
        next = NULL;
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            dom_node_unref((dom_node *) body);
            dom_node_unref(top);
            dom_node_unref((dom_node *) normalized);
            dom_node_unref((dom_node *) fragment);
            return 1;
        }
        removed = NULL;
        err = dom_node_remove_child(body, child, &removed);
        dom_node_unref(child);
        if (err != DOM_NO_ERR || removed == NULL) {
            if (removed != NULL) {
                dom_node_unref(removed);
            }
            dom_node_unref((dom_node *) body);
            dom_node_unref(top);
            dom_node_unref((dom_node *) normalized);
            dom_node_unref((dom_node *) fragment);
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) normalized, removed,
                &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref(removed);
        if (err != DOM_NO_ERR) {
            dom_node_unref((dom_node *) body);
            dom_node_unref(top);
            dom_node_unref((dom_node *) normalized);
            dom_node_unref((dom_node *) fragment);
            return 1;
        }
        child = next;
    }
    dom_node_unref((dom_node *) body);
    dom_node_unref(top);
    dom_node_unref((dom_node *) fragment);
    *out_fragment = normalized;
    return 0;
}

/* Move the old children into a same-document fragment.  The fragment keeps
 * their original order and gives the caller a transaction rollback point. */
static int pcore_html_mutation_stash_children(dom_element *target,
        dom_document_fragment *stash)
{
    dom_node *child;
    dom_node *removed;
    dom_node *inserted;
    dom_exception err;

    if (target == NULL || stash == NULL) {
        return 1;
    }
    for (;;) {
        child = NULL;
        if (dom_node_get_first_child((dom_node *) target, &child) !=
                DOM_NO_ERR) {
            return 1;
        }
        if (child == NULL) {
            return 0;
        }
        removed = NULL;
        err = dom_node_remove_child((dom_node *) target, child, &removed);
        dom_node_unref(child);
        if (err != DOM_NO_ERR || removed == NULL) {
            if (removed != NULL) {
                dom_node_unref(removed);
            }
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) stash, removed, &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref(removed);
        if (err != DOM_NO_ERR) {
            return 1;
        }
    }
}

static int pcore_html_mutation_restore_children(dom_element *target,
        dom_document_fragment *stash)
{
    dom_node *inserted;
    dom_exception err;

    if (target == NULL || stash == NULL) {
        return 1;
    }
    inserted = NULL;
    err = dom_node_append_child((dom_node *) target, (dom_node *) stash,
            &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    return err == DOM_NO_ERR ? 0 : 1;
}

PCORE_API int PCore_NodeReplaceChildrenWithTextListById(HANDLE hDoc,
        const char *parent_id, const char *const *texts,
        unsigned int text_count)
{
    dom_document *doc;
    dom_element *parent;
    dom_document_fragment *fragment;
    dom_document_fragment *stash;
    dom_string *content;
    dom_text *new_text;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_exception err;
    size_t total_bytes;
    size_t bytes;
    unsigned int i;
    int result;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            text_count > PCORE_NODE_REPLACE_CHILDREN_TEXT_LIST_MAX ||
            (text_count > 0 && texts == NULL)) {
        return 1;
    }
    total_bytes = 0;
    for (i = 0; i < text_count; i++) {
        if (texts[i] == NULL || !pcore_contenteditable_utf8_valid(texts[i])) {
            return 3;
        }
        bytes = strlen(texts[i]);
        if (bytes > PCORE_NODE_REPLACE_CHILDREN_TEXT_MAX_BYTES ||
                total_bytes > PCORE_NODE_REPLACE_CHILDREN_TEXT_MAX_BYTES -
                bytes) {
            return 3;
        }
        total_bytes += bytes;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            pcore_document_structural_token((dom_node *) parent) != NULL) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    fragment = NULL;
    err = dom_document_create_document_fragment(doc, &fragment);
    if (err != DOM_NO_ERR || fragment == NULL) {
        if (fragment != NULL) {
            dom_node_unref((dom_node *) fragment);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        content = NULL;
        if (dom_string_create((const uint8_t *) texts[i], strlen(texts[i]),
                &content) != DOM_NO_ERR || content == NULL) {
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        new_text = NULL;
        err = dom_document_create_text_node(doc, content, &new_text);
        dom_string_unref(content);
        if (err != DOM_NO_ERR || new_text == NULL) {
            if (new_text != NULL) {
                dom_node_unref((dom_node *) new_text);
            }
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) fragment,
                (dom_node *) new_text, &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref((dom_node *) new_text);
        if (err != DOM_NO_ERR) {
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    stash = NULL;
    err = dom_document_create_document_fragment(doc, &stash);
    if (err != DOM_NO_ERR || stash == NULL) {
        if (stash != NULL) {
            dom_node_unref((dom_node *) stash);
        }
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    result = pcore_html_mutation_stash_children(parent, stash);
    if (result != 0) {
        (void) pcore_html_mutation_restore_children(parent, stash);
        dom_node_unref((dom_node *) stash);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    inserted = NULL;
    err = dom_node_append_child((dom_node *) parent,
            (dom_node *) fragment, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (err != DOM_NO_ERR) {
        (void) pcore_html_mutation_restore_children(parent, stash);
        dom_node_unref((dom_node *) stash);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    dom_node_unref((dom_node *) stash);
    dom_node_unref((dom_node *) fragment);
    dom_node_unref((dom_node *) parent);
    pcore_render_invalidate(doc);
    return 0;
}

/* Restore a previously snapshotted direct-child order.  The caller keeps one
 * reference for every entry in `nodes`; libdom reparents each node from the
 * temporary transaction fragment (or the target) without borrowing the
 * array.  Clear the target first so partial stash/commit failures cannot
 * leave newly-created Text nodes or a reordered subset in the document. */
static int pcore_html_mutation_restore_node_list(dom_element *target,
        dom_node **nodes, unsigned int node_count)
{
    dom_node *child;
    dom_node *removed;
    dom_node *inserted;
    dom_exception err;
    unsigned int i;

    if (target == NULL || nodes == NULL) {
        return node_count == 0 ? 0 : 1;
    }
    for (;;) {
        child = NULL;
        if (dom_node_get_first_child((dom_node *) target, &child) !=
                DOM_NO_ERR) {
            return 1;
        }
        if (child == NULL) {
            break;
        }
        removed = NULL;
        err = dom_node_remove_child((dom_node *) target, child, &removed);
        dom_node_unref(child);
        if (removed != NULL) {
            dom_node_unref(removed);
        }
        if (err != DOM_NO_ERR) {
            return 1;
        }
    }
    for (i = 0; i < node_count; i++) {
        if (nodes[i] == NULL) {
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) target, nodes[i],
                &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        if (err != DOM_NO_ERR) {
            return 1;
        }
    }
    return 0;
}

PCORE_API int PCore_NodeReplaceChildrenWithMixedListById(HANDLE hDoc,
        const char *parent_id, const PCoreNodeReplaceChildrenItem *items,
        unsigned int item_count)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *element;
    dom_node *actual_parent;
    dom_node *old_nodes[PCORE_NODE_HTML_MUTATION_MAX_CHILDREN];
    dom_node *prepared[PCORE_NODE_REPLACE_CHILDREN_MIXED_LIST_MAX];
    dom_node *inserted;
    dom_document_fragment *stash;
    dom_document_fragment *fragment;
    dom_nodelist *children;
    dom_string *content;
    dom_text *new_text;
    dom_node_type parent_type;
    dom_node_type item_type;
    dom_ulong old_length;
    dom_exception err;
    size_t total_bytes;
    size_t bytes;
    unsigned int old_count;
    unsigned int i;
    unsigned int j;
    int result;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            item_count > PCORE_NODE_REPLACE_CHILDREN_MIXED_LIST_MAX ||
            (item_count > 0 && items == NULL)) {
        return 1;
    }
    total_bytes = 0;
    for (i = 0; i < item_count; i++) {
        if (items[i].kind == PCORE_NODE_REPLACE_CHILDREN_ITEM_TEXT) {
            if (items[i].element_id != NULL || items[i].text == NULL ||
                    !pcore_contenteditable_utf8_valid(items[i].text)) {
                return 3;
            }
            bytes = strlen(items[i].text);
            if (bytes > PCORE_NODE_REPLACE_CHILDREN_MIXED_TEXT_MAX_BYTES ||
                    total_bytes >
                    PCORE_NODE_REPLACE_CHILDREN_MIXED_TEXT_MAX_BYTES -
                    bytes) {
                return 3;
            }
            total_bytes += bytes;
        } else if (items[i].kind == PCORE_NODE_REPLACE_CHILDREN_ITEM_ELEMENT) {
            if (items[i].element_id == NULL ||
                    items[i].element_id[0] == '\0' ||
                    items[i].text != NULL) {
                return 3;
            }
        } else {
            return 3;
        }
        prepared[i] = NULL;
    }
    for (i = item_count; i < PCORE_NODE_REPLACE_CHILDREN_MIXED_LIST_MAX;
            i++) {
        prepared[i] = NULL;
    }
    for (i = 0; i < PCORE_NODE_HTML_MUTATION_MAX_CHILDREN; i++) {
        old_nodes[i] = NULL;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            pcore_document_structural_token((dom_node *) parent) != NULL) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    children = NULL;
    old_length = 0;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &old_length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if (old_length > (dom_ulong) PCORE_NODE_HTML_MUTATION_MAX_CHILDREN) {
        dom_nodelist_unref(children);
        dom_node_unref((dom_node *) parent);
        return 3;
    }
    old_count = (unsigned int) old_length;
    for (i = 0; i < old_count; i++) {
        if (dom_nodelist_item(children, (dom_ulong) i, &old_nodes[i]) !=
                DOM_NO_ERR || old_nodes[i] == NULL) {
            dom_nodelist_unref(children);
            for (j = 0; j < old_count; j++) {
                if (old_nodes[j] != NULL) {
                    dom_node_unref(old_nodes[j]);
                }
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    dom_nodelist_unref(children);
    for (i = 0; i < item_count; i++) {
        if (items[i].kind == PCORE_NODE_REPLACE_CHILDREN_ITEM_ELEMENT) {
            element = pcore_element_by_id(doc, items[i].element_id);
            if (element == NULL) {
                result = 2;
                goto mixed_cleanup;
            }
            if (dom_node_get_node_type((dom_node *) element, &item_type) !=
                    DOM_NO_ERR || item_type != DOM_ELEMENT_NODE ||
                    pcore_document_structural_token((dom_node *) element) !=
                    NULL || element == parent) {
                dom_node_unref((dom_node *) element);
                result = 2;
                goto mixed_cleanup;
            }
            actual_parent = NULL;
            if (dom_node_get_parent_node((dom_node *) element,
                    &actual_parent) != DOM_NO_ERR || actual_parent == NULL ||
                    actual_parent != (dom_node *) parent) {
                if (actual_parent != NULL) {
                    dom_node_unref(actual_parent);
                }
                dom_node_unref((dom_node *) element);
                result = 2;
                goto mixed_cleanup;
            }
            dom_node_unref(actual_parent);
            for (j = 0; j < i; j++) {
                if (items[j].kind ==
                        PCORE_NODE_REPLACE_CHILDREN_ITEM_ELEMENT &&
                        prepared[j] == (dom_node *) element) {
                    dom_node_unref((dom_node *) element);
                    result = 2;
                    goto mixed_cleanup;
                }
            }
            prepared[i] = (dom_node *) element;
        } else {
            content = NULL;
            err = dom_string_create((const uint8_t *) items[i].text,
                    strlen(items[i].text), &content);
            if (err != DOM_NO_ERR || content == NULL) {
                result = 1;
                goto mixed_cleanup;
            }
            new_text = NULL;
            err = dom_document_create_text_node(doc, content, &new_text);
            dom_string_unref(content);
            if (err != DOM_NO_ERR || new_text == NULL) {
                if (new_text != NULL) {
                    dom_node_unref((dom_node *) new_text);
                }
                result = 1;
                goto mixed_cleanup;
            }
            prepared[i] = (dom_node *) new_text;
        }
    }
    for (i = 0; i < item_count; i++) {
        if (items[i].kind == PCORE_NODE_REPLACE_CHILDREN_ITEM_ELEMENT) {
            for (j = 0; j < old_count; j++) {
                if (old_nodes[j] == prepared[i]) {
                    break;
                }
            }
            if (j == old_count) {
                result = 2;
                goto mixed_cleanup;
            }
        }
    }
    stash = NULL;
    fragment = NULL;
    err = dom_document_create_document_fragment(doc, &stash);
    if (err != DOM_NO_ERR || stash == NULL) {
        if (stash != NULL) {
            dom_node_unref((dom_node *) stash);
        }
        result = 1;
        goto mixed_cleanup;
    }
    err = dom_document_create_document_fragment(doc, &fragment);
    if (err != DOM_NO_ERR || fragment == NULL) {
        if (fragment != NULL) {
            dom_node_unref((dom_node *) fragment);
        }
        dom_node_unref((dom_node *) stash);
        result = 1;
        goto mixed_cleanup;
    }
    if (pcore_html_mutation_stash_children(parent, stash) != 0) {
        (void) pcore_html_mutation_restore_node_list(parent, old_nodes,
                old_count);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) stash);
        result = 1;
        goto mixed_cleanup;
    }
    for (i = 0; i < item_count; i++) {
        inserted = NULL;
        err = dom_node_append_child((dom_node *) fragment, prepared[i],
                &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        if (err != DOM_NO_ERR) {
            (void) pcore_html_mutation_restore_node_list(parent, old_nodes,
                    old_count);
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) stash);
            result = 1;
            goto mixed_cleanup;
        }
    }
    inserted = NULL;
    err = dom_node_append_child((dom_node *) parent, (dom_node *) fragment,
            &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (err != DOM_NO_ERR) {
        (void) pcore_html_mutation_restore_node_list(parent, old_nodes,
                old_count);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) stash);
        result = 1;
        goto mixed_cleanup;
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref((dom_node *) stash);
    pcore_render_invalidate(doc);
    result = 0;

mixed_cleanup:
    for (i = 0; i < item_count; i++) {
        if (prepared[i] != NULL) {
            dom_node_unref(prepared[i]);
        }
    }
    for (i = 0; i < old_count; i++) {
        if (old_nodes[i] != NULL) {
            dom_node_unref(old_nodes[i]);
        }
    }
    dom_node_unref((dom_node *) parent);
    return result;
}

PCORE_API int PCore_NodeReplaceChildrenWithNodeListById(HANDLE hDoc,
        const char *parent_id,
        const PCoreNodeReplaceChildrenNodeItem *items,
        unsigned int item_count)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *element;
    dom_node *actual_parent;
    dom_node *candidate;
    dom_node *old_nodes[PCORE_NODE_HTML_MUTATION_MAX_CHILDREN];
    dom_node *prepared[PCORE_NODE_REPLACE_CHILDREN_NODE_LIST_MAX];
    dom_node *inserted;
    dom_document_fragment *stash;
    dom_document_fragment *fragment;
    dom_nodelist *children;
    dom_string *content;
    dom_text *new_text;
    dom_node_type parent_type;
    dom_node_type item_type;
    dom_ulong old_length;
    dom_exception err;
    size_t total_bytes;
    size_t bytes;
    unsigned int old_count;
    unsigned int i;
    unsigned int j;
    int result;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            item_count > PCORE_NODE_REPLACE_CHILDREN_NODE_LIST_MAX ||
            (item_count > 0 && items == NULL)) {
        return 1;
    }
    for (i = 0; i < PCORE_NODE_REPLACE_CHILDREN_NODE_LIST_MAX; i++) {
        prepared[i] = NULL;
    }
    for (i = 0; i < PCORE_NODE_HTML_MUTATION_MAX_CHILDREN; i++) {
        old_nodes[i] = NULL;
    }
    total_bytes = 0;
    for (i = 0; i < item_count; i++) {
        if (items[i].kind == PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_TEXT) {
            if (items[i].node_type != 0U || items[i].child_index != 0U ||
                    items[i].element_id != NULL || items[i].text == NULL ||
                    !pcore_contenteditable_utf8_valid(items[i].text)) {
                return 3;
            }
            bytes = strlen(items[i].text);
            if (bytes > PCORE_NODE_REPLACE_CHILDREN_NODE_TEXT_MAX_BYTES ||
                    total_bytes >
                    PCORE_NODE_REPLACE_CHILDREN_NODE_TEXT_MAX_BYTES -
                    bytes) {
                return 3;
            }
            total_bytes += bytes;
        } else if (items[i].kind ==
                PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_ELEMENT) {
            if (items[i].node_type != 0U || items[i].child_index != 0U ||
                    items[i].element_id == NULL ||
                    items[i].element_id[0] == '\0' ||
                    items[i].text != NULL) {
                return 3;
            }
        } else if (items[i].kind ==
                PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_CHARACTER_DATA) {
            if ((items[i].node_type != 3U && items[i].node_type != 4U &&
                    items[i].node_type != 8U) ||
                    items[i].element_id != NULL || items[i].text != NULL) {
                return 3;
            }
        } else {
            return 3;
        }
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            pcore_document_structural_token((dom_node *) parent) != NULL) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    children = NULL;
    old_length = 0;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &old_length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if (old_length > (dom_ulong) PCORE_NODE_HTML_MUTATION_MAX_CHILDREN) {
        dom_nodelist_unref(children);
        dom_node_unref((dom_node *) parent);
        return 3;
    }
    old_count = (unsigned int) old_length;
    for (i = 0; i < old_count; i++) {
        if (dom_nodelist_item(children, (dom_ulong) i, &old_nodes[i]) !=
                DOM_NO_ERR || old_nodes[i] == NULL) {
            dom_nodelist_unref(children);
            for (j = 0; j < old_count; j++) {
                if (old_nodes[j] != NULL) {
                    dom_node_unref(old_nodes[j]);
                }
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    dom_nodelist_unref(children);
    for (i = 0; i < item_count; i++) {
        if (items[i].kind == PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_TEXT) {
            content = NULL;
            err = dom_string_create((const uint8_t *) items[i].text,
                    strlen(items[i].text), &content);
            if (err != DOM_NO_ERR || content == NULL) {
                result = 1;
                goto node_list_cleanup;
            }
            new_text = NULL;
            err = dom_document_create_text_node(doc, content, &new_text);
            dom_string_unref(content);
            if (err != DOM_NO_ERR || new_text == NULL) {
                if (new_text != NULL) {
                    dom_node_unref((dom_node *) new_text);
                }
                result = 1;
                goto node_list_cleanup;
            }
            prepared[i] = (dom_node *) new_text;
        } else if (items[i].kind ==
                PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_ELEMENT) {
            element = pcore_element_by_id(doc, items[i].element_id);
            if (element == NULL) {
                result = 2;
                goto node_list_cleanup;
            }
            if (dom_node_get_node_type((dom_node *) element, &item_type) !=
                    DOM_NO_ERR || item_type != DOM_ELEMENT_NODE ||
                    pcore_document_structural_token((dom_node *) element) !=
                    NULL || element == parent) {
                dom_node_unref((dom_node *) element);
                result = 2;
                goto node_list_cleanup;
            }
            actual_parent = NULL;
            if (dom_node_get_parent_node((dom_node *) element,
                    &actual_parent) != DOM_NO_ERR || actual_parent == NULL ||
                    actual_parent != (dom_node *) parent) {
                if (actual_parent != NULL) {
                    dom_node_unref(actual_parent);
                }
                dom_node_unref((dom_node *) element);
                result = 2;
                goto node_list_cleanup;
            }
            dom_node_unref(actual_parent);
            for (j = 0; j < i; j++) {
                if (prepared[j] == (dom_node *) element) {
                    dom_node_unref((dom_node *) element);
                    result = 2;
                    goto node_list_cleanup;
                }
            }
            prepared[i] = (dom_node *) element;
        } else {
            if (items[i].child_index >= old_count) {
                result = 2;
                goto node_list_cleanup;
            }
            candidate = old_nodes[items[i].child_index];
            if (candidate == NULL ||
                    dom_node_get_node_type(candidate, &item_type) !=
                    DOM_NO_ERR ||
                    ((items[i].node_type == 3U &&
                    item_type != DOM_TEXT_NODE) ||
                    (items[i].node_type == 4U &&
                    item_type != DOM_CDATA_SECTION_NODE) ||
                    (items[i].node_type == 8U &&
                    item_type != DOM_COMMENT_NODE))) {
                result = 2;
                goto node_list_cleanup;
            }
            actual_parent = NULL;
            if (dom_node_get_parent_node(candidate, &actual_parent) !=
                    DOM_NO_ERR || actual_parent == NULL ||
                    actual_parent != (dom_node *) parent) {
                if (actual_parent != NULL) {
                    dom_node_unref(actual_parent);
                }
                result = 2;
                goto node_list_cleanup;
            }
            dom_node_unref(actual_parent);
            for (j = 0; j < i; j++) {
                if (prepared[j] == candidate) {
                    result = 2;
                    goto node_list_cleanup;
                }
            }
            prepared[i] = dom_node_ref(candidate);
            if (prepared[i] == NULL) {
                result = 1;
                goto node_list_cleanup;
            }
        }
    }
    for (i = 0; i < item_count; i++) {
        if (items[i].kind ==
                PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_ELEMENT) {
            for (j = 0; j < old_count; j++) {
                if (old_nodes[j] == prepared[i]) {
                    break;
                }
            }
            if (j == old_count) {
                result = 2;
                goto node_list_cleanup;
            }
        }
    }
    stash = NULL;
    fragment = NULL;
    err = dom_document_create_document_fragment(doc, &stash);
    if (err != DOM_NO_ERR || stash == NULL) {
        if (stash != NULL) {
            dom_node_unref((dom_node *) stash);
        }
        result = 1;
        goto node_list_cleanup;
    }
    err = dom_document_create_document_fragment(doc, &fragment);
    if (err != DOM_NO_ERR || fragment == NULL) {
        if (fragment != NULL) {
            dom_node_unref((dom_node *) fragment);
        }
        dom_node_unref((dom_node *) stash);
        result = 1;
        goto node_list_cleanup;
    }
    if (pcore_html_mutation_stash_children(parent, stash) != 0) {
        (void) pcore_html_mutation_restore_node_list(parent, old_nodes,
                old_count);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) stash);
        result = 1;
        goto node_list_cleanup;
    }
    for (i = 0; i < item_count; i++) {
        inserted = NULL;
        err = dom_node_append_child((dom_node *) fragment, prepared[i],
                &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        if (err != DOM_NO_ERR) {
            (void) pcore_html_mutation_restore_node_list(parent, old_nodes,
                    old_count);
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) stash);
            result = 1;
            goto node_list_cleanup;
        }
    }
    inserted = NULL;
    err = dom_node_append_child((dom_node *) parent, (dom_node *) fragment,
            &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (err != DOM_NO_ERR) {
        (void) pcore_html_mutation_restore_node_list(parent, old_nodes,
                old_count);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) stash);
        result = 1;
        goto node_list_cleanup;
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref((dom_node *) stash);
    pcore_render_invalidate(doc);
    result = 0;

node_list_cleanup:
    for (i = 0; i < item_count; i++) {
        if (prepared[i] != NULL) {
            dom_node_unref(prepared[i]);
        }
    }
    for (i = 0; i < old_count; i++) {
        if (old_nodes[i] != NULL) {
            dom_node_unref(old_nodes[i]);
        }
    }
    dom_node_unref((dom_node *) parent);
    return result;
}

PCORE_API int PCore_NodeSetInnerHTMLById(HANDLE hDoc,
        const char *element_id, const char *html)
{
    dom_document *doc;
    dom_element *target;
    dom_document_fragment *fragment;
    dom_document_fragment *stash;
    dom_node *inserted;
    dom_string *id_name;
    dom_exception err;
    pcore_html_mutation_scan scan;
    size_t length;
    int result;

    doc = (dom_document *) hDoc;
    if (doc == NULL || element_id == NULL || element_id[0] == '\0' ||
            html == NULL) {
        return 1;
    }
    length = strlen(html);
    if (length > PCORE_NODE_HTML_MUTATION_MAX_BYTES ||
            !pcore_contenteditable_utf8_valid(html)) {
        return 3;
    }
    target = pcore_element_by_id(doc, element_id);
    if (target == NULL) {
        return 2;
    }
    if (pcore_document_structural_token((dom_node *) target) != NULL) {
        dom_node_unref((dom_node *) target);
        return 2;
    }
    fragment = NULL;
    result = pcore_html_mutation_parse_fragment(doc, html, length, &fragment);
    if (result != 0 || fragment == NULL) {
        dom_node_unref((dom_node *) target);
        return result != 0 ? result : 1;
    }
    memset(&scan, 0, sizeof(scan));
    scan.doc = doc;
    scan.target = target;
    scan.allow_existing_inside_target = 1;
    id_name = NULL;
    if (dom_string_create_interned((const uint8_t *) "id", 2, &id_name) !=
            DOM_NO_ERR || id_name == NULL) {
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    scan.id_name = id_name;
    result = pcore_html_mutation_scan_fragment(&scan, fragment);
    dom_string_unref(id_name);
    scan.id_name = NULL;
    pcore_html_mutation_scan_release(&scan);
    if (result != 0) {
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) target);
        return result;
    }
    stash = NULL;
    err = dom_document_create_document_fragment(doc, &stash);
    if (err != DOM_NO_ERR || stash == NULL) {
        if (stash != NULL) {
            dom_node_unref((dom_node *) stash);
        }
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    if (pcore_html_mutation_stash_children(target, stash) != 0) {
        (void) pcore_html_mutation_restore_children(target, stash);
        dom_node_unref((dom_node *) stash);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    inserted = NULL;
    err = dom_node_append_child((dom_node *) target,
            (dom_node *) fragment, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (err != DOM_NO_ERR) {
        (void) pcore_html_mutation_restore_children(target, stash);
        dom_node_unref((dom_node *) stash);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref((dom_node *) stash);
    dom_node_unref((dom_node *) target);
    pcore_render_invalidate(doc);
    return 0;
}

PCORE_API int PCore_NodeInsertAdjacentHTMLById(HANDLE hDoc,
        const char *element_id, unsigned int position, const char *html)
{
    dom_document *doc;
    dom_element *target;
    dom_node *parent;
    dom_node *insert_parent;
    dom_node *reference;
    dom_document_fragment *fragment;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_string *id_name;
    dom_exception err;
    pcore_html_mutation_scan scan;
    size_t length;
    int result;

    doc = (dom_document *) hDoc;
    if (doc == NULL || element_id == NULL || element_id[0] == '\0' ||
            html == NULL) {
        return 1;
    }
    if (position != PCORE_NODE_ADJACENT_HTML_BEFORE_BEGIN &&
            position != PCORE_NODE_ADJACENT_HTML_AFTER_BEGIN &&
            position != PCORE_NODE_ADJACENT_HTML_BEFORE_END &&
            position != PCORE_NODE_ADJACENT_HTML_AFTER_END) {
        return 2;
    }
    length = strlen(html);
    if (length > PCORE_NODE_HTML_MUTATION_MAX_BYTES ||
            !pcore_contenteditable_utf8_valid(html)) {
        return 3;
    }
    target = pcore_element_by_id(doc, element_id);
    if (target == NULL) {
        return 2;
    }
    if (pcore_document_structural_token((dom_node *) target) != NULL) {
        dom_node_unref((dom_node *) target);
        return 2;
    }

    parent = NULL;
    insert_parent = (dom_node *) target;
    reference = NULL;
    if (position == PCORE_NODE_ADJACENT_HTML_BEFORE_BEGIN ||
            position == PCORE_NODE_ADJACENT_HTML_AFTER_END) {
        if (dom_node_get_parent_node((dom_node *) target, &parent) !=
                DOM_NO_ERR || parent == NULL ||
                dom_node_get_node_type(parent, &parent_type) != DOM_NO_ERR ||
                parent_type != DOM_ELEMENT_NODE ||
                pcore_element_name_is((dom_element *) parent, "html")) {
            if (parent != NULL) {
                dom_node_unref(parent);
            }
            dom_node_unref((dom_node *) target);
            return 2;
        }
        insert_parent = parent;
        if (position == PCORE_NODE_ADJACENT_HTML_BEFORE_BEGIN) {
            reference = dom_node_ref((dom_node *) target);
        } else if (dom_node_get_next_sibling((dom_node *) target,
                &reference) != DOM_NO_ERR) {
            reference = NULL;
            dom_node_unref(parent);
            dom_node_unref((dom_node *) target);
            return 1;
        }
    } else if (position == PCORE_NODE_ADJACENT_HTML_AFTER_BEGIN) {
        if (dom_node_get_first_child((dom_node *) target, &reference) !=
                DOM_NO_ERR) {
            dom_node_unref((dom_node *) target);
            return 1;
        }
    }

    fragment = NULL;
    result = pcore_html_mutation_parse_fragment(doc, html, length,
            &fragment);
    if (result != 0 || fragment == NULL) {
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        if (parent != NULL) {
            dom_node_unref(parent);
        }
        dom_node_unref((dom_node *) target);
        return result != 0 ? result : 1;
    }
    memset(&scan, 0, sizeof(scan));
    scan.doc = doc;
    scan.target = target;
    scan.allow_existing_inside_target = 0;
    id_name = NULL;
    if (dom_string_create_interned((const uint8_t *) "id", 2, &id_name) !=
            DOM_NO_ERR || id_name == NULL) {
        dom_node_unref((dom_node *) fragment);
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        if (parent != NULL) {
            dom_node_unref(parent);
        }
        dom_node_unref((dom_node *) target);
        return 1;
    }
    scan.id_name = id_name;
    result = pcore_html_mutation_scan_fragment(&scan, fragment);
    dom_string_unref(id_name);
    scan.id_name = NULL;
    pcore_html_mutation_scan_release(&scan);
    if (result != 0) {
        dom_node_unref((dom_node *) fragment);
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        if (parent != NULL) {
            dom_node_unref(parent);
        }
        dom_node_unref((dom_node *) target);
        return result;
    }

    inserted = NULL;
    err = dom_node_insert_before(insert_parent, (dom_node *) fragment,
            reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref((dom_node *) fragment);
    if (parent != NULL) {
        dom_node_unref(parent);
    }
    dom_node_unref((dom_node *) target);
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR || err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    if (err != DOM_NO_ERR) {
        return 1;
    }
    pcore_render_invalidate(doc);
    return 0;
}

/* The parser-facing primitive for document.write()/writeln().  Script
 * indices come from the same non-empty classic-script sequence as
 * PCore_GetScript, so the Browser host can set one context before each
 * synchronous evaluation without manufacturing an id for an otherwise
 * anonymous <script> element.  The fragment is inserted after the script;
 * rejecting script elements keeps the host's precomputed sequence stable. */
PCORE_API int PCore_NodeInsertHTMLAfterScriptByIndex(HANDLE hDoc,
        unsigned int script_index, const char *html)
{
    dom_document *doc;
    dom_element *target;
    dom_node *parent;
    dom_node *reference;
    dom_document_fragment *fragment;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_string *id_name;
    dom_exception err;
    pcore_html_mutation_scan scan;
    pcore_script_sequence_scan script_scan;
    size_t length;
    int result;

    doc = (dom_document *) hDoc;
    if (doc == NULL || html == NULL) {
        return 1;
    }
    length = strlen(html);
    if (length > 16384U ||
            !pcore_contenteditable_utf8_valid(html)) {
        return 3;
    }
    if (pcore_html_mutation_contains_script_tag(html, length)) {
        return 3;
    }

    memset(&script_scan, 0, sizeof(script_scan));
    if (pcore_script_sequence_scan_document(doc, script_index,
            &script_scan) != 0 || !script_scan.found ||
            script_scan.element == NULL) {
        pcore_script_sequence_release(&script_scan);
        return 2;
    }
    target = script_scan.element;
    script_scan.element = NULL;
    pcore_script_sequence_release(&script_scan);
    if (pcore_document_structural_token((dom_node *) target) != NULL) {
        dom_node_unref((dom_node *) target);
        return 2;
    }

    parent = NULL;
    reference = NULL;
    if (dom_node_get_parent_node((dom_node *) target, &parent) !=
            DOM_NO_ERR || parent == NULL ||
            dom_node_get_node_type(parent, &parent_type) != DOM_NO_ERR ||
            parent_type != DOM_ELEMENT_NODE ||
            pcore_element_name_is((dom_element *) parent, "html")) {
        if (parent != NULL) {
            dom_node_unref(parent);
        }
        dom_node_unref((dom_node *) target);
        return 2;
    }
    if (dom_node_get_next_sibling((dom_node *) target, &reference) !=
            DOM_NO_ERR) {
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 1;
    }

    fragment = NULL;
    result = pcore_html_mutation_parse_fragment(doc, html, length,
            &fragment);
    if (result != 0 || fragment == NULL) {
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return result != 0 ? result : 1;
    }
    memset(&scan, 0, sizeof(scan));
    scan.doc = doc;
    scan.target = target;
    scan.allow_existing_inside_target = 0;
    scan.reject_script_elements = 1;
    id_name = NULL;
    if (dom_string_create_interned((const uint8_t *) "id", 2, &id_name) !=
            DOM_NO_ERR || id_name == NULL) {
        dom_node_unref((dom_node *) fragment);
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    scan.id_name = id_name;
    result = pcore_html_mutation_scan_fragment(&scan, fragment);
    dom_string_unref(id_name);
    scan.id_name = NULL;
    pcore_html_mutation_scan_release(&scan);
    if (result != 0) {
        dom_node_unref((dom_node *) fragment);
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return result;
    }

    inserted = NULL;
    err = dom_node_insert_before(parent, (dom_node *) fragment, reference,
            &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref(parent);
    dom_node_unref((dom_node *) target);
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR || err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    if (err != DOM_NO_ERR) {
        return 1;
    }
    pcore_render_invalidate(doc);
    return 0;
}

/* Replace one live element with one parser-backed Element root.  Keeping the
 * root count deliberately narrow avoids pretending that this API implements
 * the context-sensitive HTML fragment algorithm; callers that need a list of
 * nodes should use innerHTML/insertAdjacentHTML instead. */
PCORE_API int PCore_NodeSetOuterHTMLById(HANDLE hDoc,
        const char *element_id, const char *html)
{
    dom_document *doc;
    dom_element *target;
    dom_node *parent;
    dom_node *root;
    dom_node *next;
    dom_node *replaced;
    dom_node *removed;
    dom_document_fragment *fragment;
    dom_node_type parent_type;
    dom_node_type root_type;
    dom_string *id_name;
    dom_exception err;
    pcore_html_mutation_scan scan;
    size_t length;
    int result;

    doc = (dom_document *) hDoc;
    if (doc == NULL || element_id == NULL || element_id[0] == '\0' ||
            html == NULL) {
        return 1;
    }
    length = strlen(html);
    if (length > PCORE_NODE_HTML_MUTATION_MAX_BYTES ||
            !pcore_contenteditable_utf8_valid(html)) {
        return 3;
    }
    target = pcore_element_by_id(doc, element_id);
    if (target == NULL) {
        return 2;
    }
    if (pcore_document_structural_token((dom_node *) target) != NULL) {
        dom_node_unref((dom_node *) target);
        return 2;
    }
    parent = NULL;
    if (dom_node_get_parent_node((dom_node *) target, &parent) != DOM_NO_ERR ||
            parent == NULL || dom_node_get_node_type(parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE) {
        if (parent != NULL) {
            dom_node_unref(parent);
        }
        dom_node_unref((dom_node *) target);
        return 2;
    }

    fragment = NULL;
    result = pcore_html_mutation_parse_fragment(doc, html, length,
            &fragment);
    if (result != 0 || fragment == NULL) {
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return result != 0 ? result : 1;
    }

    root = NULL;
    if (dom_node_get_first_child((dom_node *) fragment, &root) !=
            DOM_NO_ERR) {
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    if (root == NULL) {
        /* An empty outerHTML assignment removes the addressed element.  No
         * parser tree or id scan is needed, and all failure checks happened
         * before this single DOM operation. */
        removed = NULL;
        err = dom_node_remove_child(parent, (dom_node *) target, &removed);
        if (removed != NULL) {
            dom_node_unref(removed);
        }
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        if (err == DOM_NO_ERR) {
            pcore_render_invalidate(doc);
            return 0;
        }
        if (err == DOM_HIERARCHY_REQUEST_ERR ||
                err == DOM_WRONG_DOCUMENT_ERR || err == DOM_NOT_FOUND_ERR ||
                err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
            return 2;
        }
        return 1;
    }
    if (dom_node_get_node_type(root, &root_type) != DOM_NO_ERR ||
            root_type != DOM_ELEMENT_NODE) {
        dom_node_unref(root);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 3;
    }
    next = NULL;
    if (dom_node_get_next_sibling(root, &next) != DOM_NO_ERR) {
        dom_node_unref(root);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    if (next != NULL || pcore_element_name_is((dom_element *) root, "html") ||
            pcore_element_name_is((dom_element *) root, "head") ||
            pcore_element_name_is((dom_element *) root, "body")) {
        if (next != NULL) {
            dom_node_unref(next);
        }
        dom_node_unref(root);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 3;
    }

    memset(&scan, 0, sizeof(scan));
    scan.doc = doc;
    scan.target = target;
    scan.allow_existing_inside_target = 1;
    scan.allow_existing_target = 1;
    id_name = NULL;
    if (dom_string_create_interned((const uint8_t *) "id", 2, &id_name) !=
            DOM_NO_ERR || id_name == NULL) {
        dom_node_unref(root);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return 1;
    }
    scan.id_name = id_name;
    result = pcore_html_mutation_scan_fragment(&scan, fragment);
    dom_string_unref(id_name);
    scan.id_name = NULL;
    pcore_html_mutation_scan_release(&scan);
    if (result != 0) {
        dom_node_unref(root);
        dom_node_unref((dom_node *) fragment);
        dom_node_unref(parent);
        dom_node_unref((dom_node *) target);
        return result;
    }

    replaced = NULL;
    err = dom_node_replace_child(parent, (dom_node *) fragment,
            (dom_node *) target, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref(root);
    dom_node_unref((dom_node *) fragment);
    dom_node_unref(parent);
    dom_node_unref((dom_node *) target);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR || err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

static int pcore_node_set_character_data_child_impl(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text,
        int text_only)
{
    dom_element *parent;
    dom_node *child;
    dom_node_type child_type;
    dom_string *content;
    dom_exception err;
    int result;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            text == NULL) {
        return 1;
    }
    parent = pcore_element_by_id((dom_document *) hDoc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    child = NULL;
    result = pcore_relation_child_node_at((dom_node *) parent, child_index,
            &child);
    if (result != 0) {
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(child, &child_type) != DOM_NO_ERR) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if (child_type != DOM_TEXT_NODE &&
            (text_only || (child_type != DOM_COMMENT_NODE &&
            child_type != DOM_CDATA_SECTION_NODE))) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    content = NULL;
    if (dom_string_create((const uint8_t *) text, strlen(text), &content) !=
            DOM_NO_ERR || content == NULL) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    err = dom_node_set_node_value(child, content);
    dom_string_unref(content);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate((dom_document *) hDoc);
    }
    dom_node_unref(child);
    dom_node_unref((dom_node *) parent);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

/* Convert the browser-facing UTF-16 offset to libdom's UTF-8 code-point
 * offset. libdom's CharacterData implementation indexes decoded Unicode
 * scalar values, whereas ECMAScript strings expose UTF-16 code units. A
 * split inside an astral scalar cannot be represented by this UTF-8 DOM, so
 * report that boundary as an invalid offset instead of manufacturing a
 * malformed string. */
static int pcore_text_utf8_decode(const uint8_t *bytes, size_t remaining,
        uint32_t *out_codepoint, size_t *out_bytes)
{
    unsigned int codepoint;
    unsigned int first;
    int needed;
    int i;

    if (bytes == NULL || remaining == 0 || out_codepoint == NULL ||
            out_bytes == NULL) {
        return 1;
    }
    first = bytes[0];
    if (first < 0x80U) {
        *out_codepoint = first;
        *out_bytes = 1;
        return 0;
    }
    if (first >= 0xc2U && first <= 0xdfU) {
        needed = 1;
        codepoint = first & 0x1fU;
    } else if (first >= 0xe0U && first <= 0xefU) {
        needed = 2;
        codepoint = first & 0x0fU;
    } else if (first >= 0xf0U && first <= 0xf4U) {
        needed = 3;
        codepoint = first & 0x07U;
    } else {
        return 1;
    }
    if (remaining < (size_t) needed + 1) {
        return 1;
    }
    for (i = 1; i <= needed; i++) {
        if ((bytes[i] & 0xc0U) != 0x80U) {
            return 1;
        }
        codepoint = (codepoint << 6) | (bytes[i] & 0x3fU);
    }
    if ((needed == 2 && codepoint < 0x800U) ||
            (needed == 3 && codepoint < 0x10000U) ||
            (codepoint >= 0xd800U && codepoint <= 0xdfffU) ||
            codepoint > 0x10ffffU) {
        return 1;
    }
    *out_codepoint = codepoint;
    *out_bytes = (size_t) needed + 1;
    return 0;
}

static int pcore_text_utf16_offset(dom_string *data,
        unsigned int utf16_offset, uint32_t *out_codepoint_offset)
{
    const uint8_t *bytes;
    size_t byte_length;
    size_t byte_offset;
    size_t char_bytes;
    uint32_t codepoint;
    uint32_t character_offset;
    unsigned int unit_offset;
    unsigned int unit_width;

    if (data == NULL || out_codepoint_offset == NULL) {
        return 1;
    }
    bytes = (const uint8_t *) dom_string_data(data);
    byte_length = dom_string_byte_length(data);
    if (bytes == NULL && byte_length != 0) {
        return 1;
    }
    byte_offset = 0;
    character_offset = 0;
    unit_offset = 0;
    while (byte_offset < byte_length) {
        if (utf16_offset == unit_offset) {
            *out_codepoint_offset = character_offset;
            return 0;
        }
        if (pcore_text_utf8_decode(bytes + byte_offset,
                byte_length - byte_offset, &codepoint, &char_bytes) != 0 ||
                char_bytes == 0) {
            return 1;
        }
        unit_width = (codepoint > 0xffffU) ? 2U : 1U;
        if (unit_offset > UINT_MAX - unit_width) {
            return 2;
        }
        if (utf16_offset < unit_offset + unit_width) {
            return 2;
        }
        unit_offset += unit_width;
        character_offset++;
        byte_offset += char_bytes;
    }
    if (utf16_offset == unit_offset) {
        *out_codepoint_offset = character_offset;
        return 0;
    }
    return 2;
}

/* Text and CDATASection both implement the DOM Text surface.  Keep this
 * predicate at the Core boundary so wholeText/replaceWholeText do not
 * silently treat a CDATASection as an unrelated boundary. */
static int pcore_is_text_like_type(dom_node_type type)
{
    return type == DOM_TEXT_NODE || type == DOM_CDATA_SECTION_NODE;
}

PCORE_API int PCore_NodeSetTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text)
{
    return pcore_node_set_character_data_child_impl(hDoc, parent_id,
            child_index, text, 1);
}

PCORE_API int PCore_NodeSetCharacterDataChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text)
{
    return pcore_node_set_character_data_child_impl(hDoc, parent_id,
            child_index, text, 0);
}

PCORE_API int PCore_NodeSplitTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        unsigned int offset)
{
    dom_document *doc;
    dom_element *parent;
    dom_node *child;
    dom_node *next;
    dom_node *inserted;
    dom_node_type child_type;
    dom_string *old_data;
    dom_string *empty_data;
    dom_text *new_text;
    dom_exception err;
    uint32_t codepoint_offset;
    int result;
    int split_done;

    doc = (dom_document *) hDoc;
    if (doc == NULL || parent_id == NULL || parent_id[0] == '\0') {
        return 1;
    }
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    child = NULL;
    result = pcore_relation_child_node_at((dom_node *) parent, child_index,
            &child);
    if (result != 0) {
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(child, &child_type) != DOM_NO_ERR ||
            !pcore_is_text_like_type(child_type)) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    old_data = NULL;
    if (dom_node_get_node_value(child, &old_data) != DOM_NO_ERR ||
            old_data == NULL) {
        if (old_data != NULL) {
            dom_string_unref(old_data);
        }
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    result = pcore_text_utf16_offset(old_data, offset,
            &codepoint_offset);
    if (result != 0) {
        dom_string_unref(old_data);
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 3 : 1;
    }
    next = NULL;
    if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
        dom_string_unref(old_data);
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    new_text = NULL;
    split_done = 0;
    if (codepoint_offset < dom_string_length(old_data)) {
        err = dom_text_split_text((dom_text *) child, codepoint_offset,
                &new_text);
        if (err == DOM_NO_ERR) {
            split_done = 1;
        }
    } else {
        empty_data = NULL;
        err = dom_string_create((const uint8_t *) "", 0, &empty_data);
        if (err == DOM_NO_ERR && empty_data != NULL) {
            err = dom_document_create_text_node(doc, empty_data,
                    &new_text);
            dom_string_unref(empty_data);
        }
    }
    if (err != DOM_NO_ERR || new_text == NULL) {
        if (next != NULL) {
            dom_node_unref(next);
        }
        dom_string_unref(old_data);
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent,
            (dom_node *) new_text, next, &inserted);
    if (err != DOM_NO_ERR) {
        if (split_done) {
            (void) dom_node_set_node_value(child, old_data);
        }
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref((dom_node *) new_text);
        if (next != NULL) {
            dom_node_unref(next);
        }
        dom_string_unref(old_data);
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    dom_node_unref((dom_node *) new_text);
    if (next != NULL) {
        dom_node_unref(next);
    }
    dom_string_unref(old_data);
    dom_node_unref(child);
    dom_node_unref((dom_node *) parent);
    pcore_render_invalidate(doc);
    return 0;
}

/* Remove one logical-adjacent Text sibling at a time. The libdom
 * replaceWholeText helper walks an internal sibling cursor while dispatching
 * mutation callbacks; on the WM6 port that cursor can retain a stale pending
 * node after a prior split. Keeping the walk here explicit makes the public
 * boundary bounded and fail-closed while preserving libdom's normal remove
 * notifications and reference ownership. */
static int pcore_remove_adjacent_text_nodes(dom_node *parent,
        dom_node *target, int left)
{
    dom_node *neighbor;
    dom_node *removed;
    dom_node_type type;
    dom_exception err;

    if (parent == NULL || target == NULL) {
        return 1;
    }
    while (1) {
        neighbor = NULL;
        if (left) {
            err = dom_node_get_previous_sibling(target, &neighbor);
        } else {
            err = dom_node_get_next_sibling(target, &neighbor);
        }
        if (err != DOM_NO_ERR) {
            return 1;
        }
        if (neighbor == NULL) {
            return 0;
        }
        if (dom_node_get_node_type(neighbor, &type) != DOM_NO_ERR) {
            dom_node_unref(neighbor);
            return 1;
        }
        if (!pcore_is_text_like_type(type)) {
            dom_node_unref(neighbor);
            return 0;
        }
        removed = NULL;
        err = dom_node_remove_child(parent, neighbor, &removed);
        if (err != DOM_NO_ERR) {
            if (removed != NULL) {
                dom_node_unref(removed);
            }
            dom_node_unref(neighbor);
            return 1;
        }
        if (removed != NULL) {
            dom_node_unref(removed);
        }
        dom_node_unref(neighbor);
    }
}

PCORE_API int PCore_NodeReplaceWholeTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text)
{
    dom_document *doc;
    dom_element *parent;
    dom_node *child;
    dom_node_type child_type;
    dom_string *content;
    dom_exception err;
    int result;

    doc = (dom_document *) hDoc;
    if (doc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            text == NULL) {
        return 1;
    }
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    child = NULL;
    result = pcore_relation_child_node_at((dom_node *) parent, child_index,
            &child);
    if (result != 0) {
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(child, &child_type) != DOM_NO_ERR) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if (!pcore_is_text_like_type(child_type)) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    content = NULL;
    if (dom_string_create((const uint8_t *) text, strlen(text), &content) !=
            DOM_NO_ERR || content == NULL) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    err = dom_node_set_node_value(child, content);
    dom_string_unref(content);
    if (err == DOM_NO_ERR) {
        err = pcore_remove_adjacent_text_nodes((dom_node *) parent, child,
                1) == 0 ? DOM_NO_ERR : DOM_NOT_FOUND_ERR;
    }
    if (err == DOM_NO_ERR) {
        err = pcore_remove_adjacent_text_nodes((dom_node *) parent, child,
                0) == 0 ? DOM_NO_ERR : DOM_NOT_FOUND_ERR;
    }
    dom_node_unref(child);
    dom_node_unref((dom_node *) parent);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    pcore_render_invalidate(doc);
    return 0;
}

/* Normalize one direct child list without using libdom's cursor-based
 * replaceWholeText helper. The caller owns the recursion policy; this helper
 * removes empty Text/CDATA nodes and merges adjacent non-empty Text/CDATA
 * nodes into the first node in each run. */
static int pcore_normalize_direct_text_children(dom_node *parent,
        int *out_changed)
{
    dom_node *current;
    dom_node *next;
    dom_node *removed;
    dom_node_type type;
    dom_node_type next_type;
    dom_string *current_data;
    dom_string *next_data;
    dom_string *combined;
    dom_exception err;
    int changed;

    if (out_changed != NULL) {
        *out_changed = 0;
    }
    if (parent == NULL || out_changed == NULL) {
        return 1;
    }
    current = NULL;
    if (dom_node_get_first_child(parent, &current) != DOM_NO_ERR) {
        if (current != NULL) {
            dom_node_unref(current);
        }
        return 1;
    }
    changed = 0;
    while (current != NULL) {
        if (dom_node_get_node_type(current, &type) != DOM_NO_ERR) {
            dom_node_unref(current);
            return 1;
        }
        if (!pcore_is_text_like_type(type)) {
            next = NULL;
            err = dom_node_get_next_sibling(current, &next);
            dom_node_unref(current);
            if (err != DOM_NO_ERR) {
                if (next != NULL) {
                    dom_node_unref(next);
                }
                return 1;
            }
            current = next;
            continue;
        }

        current_data = NULL;
        err = dom_node_get_node_value(current, &current_data);
        if (err != DOM_NO_ERR || current_data == NULL) {
            if (current_data != NULL) {
                dom_string_unref(current_data);
            }
            dom_node_unref(current);
            return 1;
        }
        if (dom_string_length(current_data) == 0) {
            next = NULL;
            err = dom_node_get_next_sibling(current, &next);
            if (err != DOM_NO_ERR) {
                if (next != NULL) {
                    dom_node_unref(next);
                }
                dom_string_unref(current_data);
                dom_node_unref(current);
                return 1;
            }
            removed = NULL;
            err = dom_node_remove_child(parent, current, &removed);
            if (removed != NULL) {
                dom_node_unref(removed);
            }
            dom_node_unref(current);
            dom_string_unref(current_data);
            if (err != DOM_NO_ERR) {
                if (next != NULL) {
                    dom_node_unref(next);
                }
                return 1;
            }
            changed = 1;
            current = next;
            continue;
        }

        while (1) {
            next = NULL;
            err = dom_node_get_next_sibling(current, &next);
            if (err != DOM_NO_ERR) {
                if (next != NULL) {
                    dom_node_unref(next);
                }
                dom_string_unref(current_data);
                dom_node_unref(current);
                return 1;
            }
            if (next == NULL) {
                break;
            }
            if (dom_node_get_node_type(next, &next_type) != DOM_NO_ERR) {
                dom_node_unref(next);
                dom_string_unref(current_data);
                dom_node_unref(current);
                return 1;
            }
            if (!pcore_is_text_like_type(next_type)) {
                dom_node_unref(next);
                break;
            }
            next_data = NULL;
            err = dom_node_get_node_value(next, &next_data);
            if (err != DOM_NO_ERR || next_data == NULL) {
                if (next_data != NULL) {
                    dom_string_unref(next_data);
                }
                dom_node_unref(next);
                dom_string_unref(current_data);
                dom_node_unref(current);
                return 1;
            }
            if (dom_string_length(next_data) != 0) {
                combined = NULL;
                err = dom_string_concat(current_data, next_data, &combined);
                if (err != DOM_NO_ERR || combined == NULL) {
                    if (combined != NULL) {
                        dom_string_unref(combined);
                    }
                    dom_string_unref(next_data);
                    dom_node_unref(next);
                    dom_string_unref(current_data);
                    dom_node_unref(current);
                    return 1;
                }
                err = dom_node_set_node_value(current, combined);
                if (err != DOM_NO_ERR) {
                    dom_string_unref(combined);
                    dom_string_unref(next_data);
                    dom_node_unref(next);
                    dom_string_unref(current_data);
                    dom_node_unref(current);
                    return 1;
                }
                dom_string_unref(current_data);
                current_data = combined;
            }
            removed = NULL;
            err = dom_node_remove_child(parent, next, &removed);
            if (removed != NULL) {
                dom_node_unref(removed);
            }
            dom_string_unref(next_data);
            dom_node_unref(next);
            if (err != DOM_NO_ERR) {
                dom_string_unref(current_data);
                dom_node_unref(current);
                return 1;
            }
            changed = 1;
        }
        dom_string_unref(current_data);
        next = NULL;
        err = dom_node_get_next_sibling(current, &next);
        dom_node_unref(current);
        if (err != DOM_NO_ERR) {
            if (next != NULL) {
                dom_node_unref(next);
            }
            return 1;
        }
        current = next;
    }
    *out_changed = changed;
    return 0;
}

PCORE_API int PCore_NodeNormalizeById(HANDLE hDoc, const char *element_id)
{
    dom_document *doc;
    dom_element *element;
    dom_node_type type;
    int changed;

    doc = (dom_document *) hDoc;
    if (doc == NULL || element_id == NULL || element_id[0] == '\0') {
        return 1;
    }
    element = pcore_element_by_id(doc, element_id);
    if (element == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) element, &type) != DOM_NO_ERR ||
            type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) element);
        return 2;
    }
    changed = 0;
    if (pcore_normalize_direct_text_children((dom_node *) element,
            &changed) != 0) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    dom_node_unref((dom_node *) element);
    if (changed) {
        pcore_render_invalidate(doc);
    }
    return 0;
}

PCORE_API int PCore_NodeRemoveChildById(HANDLE hDoc,
        const char *parent_id, const char *child_id)
{
    dom_element *parent;
    dom_element *child;
    dom_node *actual_parent;
    dom_node *removed;
    dom_node_type parent_type;
    dom_node_type child_type;
    const char *structural;
    dom_exception err;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            child_id == NULL || child_id[0] == '\0') {
        return 1;
    }
    parent = pcore_element_by_id((dom_document *) hDoc, parent_id);
    child = pcore_element_by_id((dom_document *) hDoc, child_id);
    if (parent == NULL || child == NULL) {
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        if (child != NULL) {
            dom_node_unref((dom_node *) child);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) child,
            &child_type) != DOM_NO_ERR ||
            parent_type != DOM_ELEMENT_NODE || child_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) child);
    if (structural != NULL) {
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    actual_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) child, &actual_parent) !=
            DOM_NO_ERR || actual_parent == NULL) {
        if (actual_parent != NULL) {
            dom_node_unref(actual_parent);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    if (actual_parent != (dom_node *) parent) {
        dom_node_unref(actual_parent);
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    dom_node_unref(actual_parent);
    removed = NULL;
    err = dom_node_remove_child((dom_node *) parent, (dom_node *) child,
            &removed);
    if (err != DOM_NO_ERR) {
        if (removed != NULL) {
            dom_node_unref(removed);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    /* Boxes borrow DOM nodes. Invalidate them while the caller still owns a
     * reference to the detached child, then release all libdom references. */
    pcore_render_invalidate((dom_document *) hDoc);
    if (removed != NULL) {
        dom_node_unref(removed);
    }
    dom_node_unref((dom_node *) child);
    dom_node_unref((dom_node *) parent);
    return 0;
}

PCORE_API int PCore_NodeInsertChildById(HANDLE hDoc,
        const char *parent_id, const char *child_id,
        const char *reference_child_id)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *child;
    dom_element *reference;
    dom_node *actual_parent;
    dom_node *actual_reference_parent;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_node_type child_type;
    dom_node_type reference_type;
    const char *structural;
    dom_exception err;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            child_id == NULL || child_id[0] == '\0' ||
            (reference_child_id != NULL &&
            reference_child_id[0] == '\0')) {
        return 1;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    child = pcore_element_by_id(doc, child_id);
    reference = reference_child_id == NULL ? NULL :
            pcore_element_by_id(doc, reference_child_id);
    if (parent == NULL || child == NULL ||
            (reference_child_id != NULL && reference == NULL)) {
        if (reference != NULL) {
            dom_node_unref((dom_node *) reference);
        }
        if (child != NULL) {
            dom_node_unref((dom_node *) child);
        }
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) child,
            &child_type) != DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            child_type != DOM_ELEMENT_NODE) {
        if (reference != NULL) {
            dom_node_unref((dom_node *) reference);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) child);
    if (structural != NULL) {
        if (reference != NULL) {
            dom_node_unref((dom_node *) reference);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    if (reference != NULL) {
        structural = pcore_document_structural_token((dom_node *) reference);
        if (structural != NULL || dom_node_get_node_type(
                (dom_node *) reference, &reference_type) != DOM_NO_ERR ||
                reference_type != DOM_ELEMENT_NODE) {
            dom_node_unref((dom_node *) reference);
            dom_node_unref((dom_node *) child);
            dom_node_unref((dom_node *) parent);
            return 2;
        }
    }
    if (child == parent) {
        if (reference != NULL) {
            dom_node_unref((dom_node *) reference);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    actual_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) child, &actual_parent) !=
            DOM_NO_ERR || actual_parent == NULL) {
        if (actual_parent != NULL) {
            dom_node_unref(actual_parent);
        }
        if (reference != NULL) {
            dom_node_unref((dom_node *) reference);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    if (reference != NULL) {
        actual_reference_parent = NULL;
        if (dom_node_get_parent_node((dom_node *) reference,
                &actual_reference_parent) != DOM_NO_ERR ||
                actual_reference_parent == NULL ||
                actual_reference_parent != (dom_node *) parent) {
            if (actual_reference_parent != NULL) {
                dom_node_unref(actual_reference_parent);
            }
            dom_node_unref(actual_parent);
            dom_node_unref((dom_node *) reference);
            dom_node_unref((dom_node *) child);
            dom_node_unref((dom_node *) parent);
            return 2;
        }
        dom_node_unref(actual_reference_parent);
    }
    if (actual_parent == (dom_node *) parent && reference == child) {
        dom_node_unref(actual_parent);
        dom_node_unref((dom_node *) reference);
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 0;
    }
    dom_node_unref(actual_parent);
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) child,
            (dom_node *) reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (reference != NULL) {
        dom_node_unref((dom_node *) reference);
    }
    dom_node_unref((dom_node *) child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeInsertElementChildAtById(HANDLE hDoc,
        const char *parent_id, const char *child_id,
        unsigned int child_index)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *child;
    dom_nodelist *children;
    dom_ulong length;
    dom_node *reference;
    dom_node *actual_parent;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_node_type child_type;
    const char *structural;
    dom_exception err;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            child_id == NULL || child_id[0] == '\0') {
        return 1;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    child = pcore_element_by_id(doc, child_id);
    if (parent == NULL || child == NULL) {
        if (child != NULL) {
            dom_node_unref((dom_node *) child);
        }
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) child,
            &child_type) != DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            child_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) child);
    if (structural != NULL || child == parent) {
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    actual_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) child, &actual_parent) !=
            DOM_NO_ERR || actual_parent == NULL) {
        if (actual_parent != NULL) {
            dom_node_unref(actual_parent);
        }
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    children = NULL;
    length = 0;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref(actual_parent);
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if ((dom_ulong) child_index > length) {
        dom_nodelist_unref(children);
        dom_node_unref(actual_parent);
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    reference = NULL;
    if ((dom_ulong) child_index < length &&
            (dom_nodelist_item(children, (dom_ulong) child_index,
            &reference) != DOM_NO_ERR || reference == NULL)) {
        dom_nodelist_unref(children);
        dom_node_unref(actual_parent);
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    dom_nodelist_unref(children);
    if (actual_parent == (dom_node *) parent && reference ==
            (dom_node *) child) {
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref(actual_parent);
        dom_node_unref((dom_node *) child);
        dom_node_unref((dom_node *) parent);
        return 0;
    }
    dom_node_unref(actual_parent);
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) child,
            reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref((dom_node *) child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeCreateElementChildAtById(HANDLE hDoc,
        const char *parent_id, const char *tag_name,
        const char *element_id, unsigned int child_index)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *element;
    dom_element *existing;
    dom_string *tag;
    dom_string *id_name;
    dom_string *id_value;
    dom_nodelist *children;
    dom_node *reference;
    dom_node *inserted;
    dom_node_type parent_type;
    const char *parent_structural;
    dom_ulong length;
    dom_exception err;
    size_t tag_length;
    size_t id_length;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            tag_name == NULL || tag_name[0] == '\0' ||
            element_id == NULL || element_id[0] == '\0') {
        return 1;
    }
    tag_length = strlen(tag_name);
    id_length = strlen(element_id);
    if (tag_length > PCORE_NODE_CREATE_ELEMENT_TAG_MAX ||
            id_length > PCORE_NODE_CREATE_ELEMENT_ID_MAX ||
            !pcore_contenteditable_utf8_valid(tag_name) ||
            !pcore_contenteditable_utf8_valid(element_id)) {
        return 3;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    parent_structural = pcore_document_structural_token((dom_node *) parent);
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            (parent_structural != NULL && strcmp(parent_structural,
            PCORE_DOCUMENT_BODY_TOKEN) != 0)) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    existing = pcore_element_by_id(doc, element_id);
    if (existing != NULL) {
        dom_node_unref((dom_node *) existing);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    children = NULL;
    length = 0;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if ((dom_ulong) child_index > length) {
        dom_nodelist_unref(children);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    reference = NULL;
    if ((dom_ulong) child_index < length &&
            (dom_nodelist_item(children, (dom_ulong) child_index,
            &reference) != DOM_NO_ERR || reference == NULL)) {
        dom_nodelist_unref(children);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    dom_nodelist_unref(children);
    tag = NULL;
    if (dom_string_create((const uint8_t *) tag_name, tag_length, &tag) !=
            DOM_NO_ERR || tag == NULL) {
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    element = NULL;
    err = dom_document_create_element(doc, tag, &element);
    dom_string_unref(tag);
    if (err != DOM_NO_ERR || element == NULL) {
        if (element != NULL) {
            dom_node_unref((dom_node *) element);
        }
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref((dom_node *) parent);
        return err == DOM_INVALID_CHARACTER_ERR ? 2 : 1;
    }
    id_name = NULL;
    id_value = NULL;
    if (dom_string_create((const uint8_t *) "id", 2, &id_name) !=
            DOM_NO_ERR || id_name == NULL ||
            dom_string_create((const uint8_t *) element_id, id_length,
            &id_value) != DOM_NO_ERR || id_value == NULL) {
        if (id_value != NULL) {
            dom_string_unref(id_value);
        }
        if (id_name != NULL) {
            dom_string_unref(id_name);
        }
        dom_node_unref((dom_node *) element);
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    err = dom_element_set_attribute(element, id_name, id_value);
    if (err == DOM_NO_ERR) {
        err = dom_element_set_id_attribute(element, id_name, true);
    }
    dom_string_unref(id_value);
    dom_string_unref(id_name);
    if (err != DOM_NO_ERR) {
        dom_node_unref((dom_node *) element);
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) element,
            reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref((dom_node *) element);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeCreateCommentChildAtById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *data)
{
    dom_document *doc;
    dom_element *parent;
    dom_nodelist *children;
    dom_node *reference;
    dom_comment *comment;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_exception err;
    size_t data_length;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            data == NULL) {
        return 1;
    }
    data_length = strlen(data);
    if (data_length > PCORE_NODE_CREATE_COMMENT_DATA_MAX_BYTES ||
            !pcore_contenteditable_utf8_valid(data)) {
        return 3;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    children = NULL;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    {
        dom_ulong length;

        if (dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        if ((dom_ulong) child_index > length) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 2;
        }
    }
    reference = NULL;
    {
        dom_ulong length;

        if (dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        if ((dom_ulong) child_index < length &&
                (dom_nodelist_item(children, (dom_ulong) child_index,
                &reference) != DOM_NO_ERR || reference == NULL)) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    dom_nodelist_unref(children);
    {
        dom_string *content;

        content = NULL;
        if (dom_string_create((const uint8_t *) data, data_length,
                &content) != DOM_NO_ERR || content == NULL) {
            if (reference != NULL) {
                dom_node_unref(reference);
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        comment = NULL;
        err = dom_document_create_comment(doc, content, &comment);
        dom_string_unref(content);
    }
    if (err != DOM_NO_ERR || comment == NULL) {
        if (comment != NULL) {
            dom_node_unref((dom_node *) comment);
        }
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref((dom_node *) parent);
        return err == DOM_INVALID_CHARACTER_ERR ? 3 : 1;
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) comment,
            reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    dom_node_unref((dom_node *) comment);
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR || err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeCreateCDATAChildAtById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *data)
{
    dom_document *doc;
    dom_element *parent;
    dom_nodelist *children;
    dom_node *reference;
    dom_cdata_section *cdata;
    dom_node *inserted;
    dom_node_type parent_type;
    dom_exception err;
    size_t data_length;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            data == NULL) {
        return 1;
    }
    data_length = strlen(data);
    if (data_length > PCORE_NODE_CREATE_CDATA_DATA_MAX_BYTES ||
            !pcore_contenteditable_utf8_valid(data)) {
        return 3;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    children = NULL;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    {
        dom_ulong length;

        if (dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        if ((dom_ulong) child_index > length) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 2;
        }
    }
    reference = NULL;
    {
        dom_ulong length;

        if (dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        if ((dom_ulong) child_index < length &&
                (dom_nodelist_item(children, (dom_ulong) child_index,
                &reference) != DOM_NO_ERR || reference == NULL)) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    dom_nodelist_unref(children);
    {
        dom_string *content;

        content = NULL;
        if (dom_string_create((const uint8_t *) data, data_length,
                &content) != DOM_NO_ERR || content == NULL) {
            if (reference != NULL) {
                dom_node_unref(reference);
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        cdata = NULL;
        err = dom_document_create_cdata_section(doc, content, &cdata);
        dom_string_unref(content);
    }
    if (err != DOM_NO_ERR || cdata == NULL) {
        if (cdata != NULL) {
            dom_node_unref((dom_node *) cdata);
        }
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref((dom_node *) parent);
        return err == DOM_INVALID_CHARACTER_ERR ? 3 : 1;
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) cdata,
            reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    dom_node_unref((dom_node *) cdata);
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR || err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeInsertCharacterDataChildAtById(HANDLE hDoc,
        const char *source_parent_id, unsigned int source_index,
        unsigned int node_type, const char *target_parent_id,
        unsigned int target_index)
{
    dom_document *doc;
    dom_element *source_parent;
    dom_element *target_parent;
    dom_node *child;
    dom_node *reference;
    dom_node *actual_parent;
    dom_node *inserted;
    dom_nodelist *children;
    dom_ulong length;
    dom_node_type source_parent_type;
    dom_node_type target_parent_type;
    dom_node_type child_type;
    dom_exception err;
    int result;

    if (hDoc == NULL || source_parent_id == NULL ||
            source_parent_id[0] == '\0' ||
            target_parent_id == NULL || target_parent_id[0] == '\0' ||
            (node_type != 3U && node_type != 4U && node_type != 8U)) {
        return 1;
    }
    doc = (dom_document *) hDoc;
    source_parent = pcore_element_by_id(doc, source_parent_id);
    target_parent = pcore_element_by_id(doc, target_parent_id);
    if (source_parent == NULL || target_parent == NULL) {
        if (target_parent != NULL) {
            dom_node_unref((dom_node *) target_parent);
        }
        if (source_parent != NULL) {
            dom_node_unref((dom_node *) source_parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) source_parent,
            &source_parent_type) != DOM_NO_ERR ||
            dom_node_get_node_type((dom_node *) target_parent,
            &target_parent_type) != DOM_NO_ERR ||
            source_parent_type != DOM_ELEMENT_NODE ||
            target_parent_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 2;
    }
    child = NULL;
    result = pcore_relation_child_node_at((dom_node *) source_parent,
            source_index, &child);
    if (result != 0) {
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(child, &child_type) != DOM_NO_ERR ||
            ((node_type == 3U && child_type != DOM_TEXT_NODE) ||
            (node_type == 4U && child_type != DOM_CDATA_SECTION_NODE) ||
            (node_type == 8U && child_type != DOM_COMMENT_NODE))) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 2;
    }
    actual_parent = NULL;
    if (dom_node_get_parent_node(child, &actual_parent) != DOM_NO_ERR ||
            actual_parent == NULL || actual_parent !=
            (dom_node *) source_parent) {
        if (actual_parent != NULL) {
            dom_node_unref(actual_parent);
        }
        dom_node_unref(child);
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 2;
    }
    dom_node_unref(actual_parent);
    children = NULL;
    length = 0;
    if (dom_node_get_child_nodes((dom_node *) target_parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref(child);
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 1;
    }
    if ((dom_ulong) target_index > length) {
        dom_nodelist_unref(children);
        dom_node_unref(child);
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 2;
    }
    reference = NULL;
    if ((dom_ulong) target_index < length &&
            (dom_nodelist_item(children, (dom_ulong) target_index,
            &reference) != DOM_NO_ERR || reference == NULL)) {
        dom_nodelist_unref(children);
        dom_node_unref(child);
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 1;
    }
    dom_nodelist_unref(children);
    if (reference == child) {
        if (reference != NULL) {
            dom_node_unref(reference);
        }
        dom_node_unref(child);
        dom_node_unref((dom_node *) target_parent);
        dom_node_unref((dom_node *) source_parent);
        return 0;
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) target_parent, child,
            reference, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (reference != NULL) {
        dom_node_unref(reference);
    }
    dom_node_unref(child);
    dom_node_unref((dom_node *) target_parent);
    dom_node_unref((dom_node *) source_parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeReplaceCharacterDataChildById(HANDLE hDoc,
        const char *target_parent_id, unsigned int target_index,
        unsigned int target_node_type, const char *source_parent_id,
        unsigned int source_index, unsigned int source_node_type)
{
    dom_document *doc;
    dom_element *target_parent;
    dom_element *source_parent;
    dom_node *old_child;
    dom_node *new_child;
    dom_node *old_parent;
    dom_node *new_parent;
    dom_node *replaced;
    dom_node_type target_parent_type;
    dom_node_type source_parent_type;
    dom_node_type old_type;
    dom_node_type new_type;
    dom_exception err;
    int result;

    if (hDoc == NULL || target_parent_id == NULL ||
            target_parent_id[0] == '\0' || source_parent_id == NULL ||
            source_parent_id[0] == '\0' ||
            (target_node_type != 3U && target_node_type != 4U &&
            target_node_type != 8U) ||
            (source_node_type != 3U && source_node_type != 4U &&
            source_node_type != 8U)) {
        return 1;
    }
    doc = (dom_document *) hDoc;
    target_parent = pcore_element_by_id(doc, target_parent_id);
    source_parent = pcore_element_by_id(doc, source_parent_id);
    if (target_parent == NULL || source_parent == NULL) {
        if (source_parent != NULL) {
            dom_node_unref((dom_node *) source_parent);
        }
        if (target_parent != NULL) {
            dom_node_unref((dom_node *) target_parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) target_parent,
            &target_parent_type) != DOM_NO_ERR ||
            dom_node_get_node_type((dom_node *) source_parent,
            &source_parent_type) != DOM_NO_ERR ||
            target_parent_type != DOM_ELEMENT_NODE ||
            source_parent_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return 2;
    }
    old_child = NULL;
    result = pcore_relation_child_node_at((dom_node *) target_parent,
            target_index, &old_child);
    if (result != 0) {
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return result == 2 ? 2 : 1;
    }
    new_child = NULL;
    result = pcore_relation_child_node_at((dom_node *) source_parent,
            source_index, &new_child);
    if (result != 0) {
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(old_child, &old_type) != DOM_NO_ERR ||
            dom_node_get_node_type(new_child, &new_type) != DOM_NO_ERR ||
            ((target_node_type == 3U && old_type != DOM_TEXT_NODE) ||
            (target_node_type == 4U &&
            old_type != DOM_CDATA_SECTION_NODE) ||
            (target_node_type == 8U && old_type != DOM_COMMENT_NODE) ||
            (source_node_type == 3U && new_type != DOM_TEXT_NODE) ||
            (source_node_type == 4U &&
            new_type != DOM_CDATA_SECTION_NODE) ||
            (source_node_type == 8U && new_type != DOM_COMMENT_NODE))) {
        dom_node_unref(new_child);
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return 2;
    }
    old_parent = NULL;
    if (dom_node_get_parent_node(old_child, &old_parent) != DOM_NO_ERR ||
            old_parent == NULL || old_parent !=
            (dom_node *) target_parent) {
        if (old_parent != NULL) {
            dom_node_unref(old_parent);
        }
        dom_node_unref(new_child);
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return 2;
    }
    dom_node_unref(old_parent);
    new_parent = NULL;
    if (dom_node_get_parent_node(new_child, &new_parent) != DOM_NO_ERR ||
            new_parent == NULL || new_parent !=
            (dom_node *) source_parent) {
        if (new_parent != NULL) {
            dom_node_unref(new_parent);
        }
        dom_node_unref(new_child);
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return 2;
    }
    dom_node_unref(new_parent);
    if (old_child == new_child) {
        dom_node_unref(new_child);
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) target_parent);
        return 0;
    }
    replaced = NULL;
    err = dom_node_replace_child((dom_node *) target_parent, new_child,
            old_child, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref(new_child);
    dom_node_unref(old_child);
    dom_node_unref((dom_node *) source_parent);
    dom_node_unref((dom_node *) target_parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeReplaceElementChildWithCharacterDataById(
        HANDLE hDoc, const char *parent_id, const char *old_child_id,
        const char *source_parent_id, unsigned int source_index,
        unsigned int node_type)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *old_child;
    dom_element *source_parent;
    dom_node *new_child;
    dom_node *old_parent;
    dom_node *new_parent;
    dom_node *replaced;
    dom_node_type parent_type;
    dom_node_type old_type;
    dom_node_type source_parent_type;
    dom_node_type new_type;
    dom_node_type expected_type;
    const char *structural;
    dom_exception err;
    int result;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            old_child_id == NULL || old_child_id[0] == '\0' ||
            source_parent_id == NULL || source_parent_id[0] == '\0' ||
            (node_type != 3U && node_type != 4U && node_type != 8U)) {
        return 1;
    }
    if (node_type == 3U) {
        expected_type = DOM_TEXT_NODE;
    } else if (node_type == 4U) {
        expected_type = DOM_CDATA_SECTION_NODE;
    } else {
        expected_type = DOM_COMMENT_NODE;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    old_child = pcore_element_by_id(doc, old_child_id);
    source_parent = pcore_element_by_id(doc, source_parent_id);
    if (parent == NULL || old_child == NULL || source_parent == NULL) {
        if (source_parent != NULL) {
            dom_node_unref((dom_node *) source_parent);
        }
        if (old_child != NULL) {
            dom_node_unref((dom_node *) old_child);
        }
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) old_child,
            &old_type) != DOM_NO_ERR || dom_node_get_node_type(
            (dom_node *) source_parent, &source_parent_type) != DOM_NO_ERR ||
            parent_type != DOM_ELEMENT_NODE || old_type != DOM_ELEMENT_NODE ||
            source_parent_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) old_child);
    if (structural != NULL || old_child == parent) {
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    old_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) old_child, &old_parent) !=
            DOM_NO_ERR || old_parent == NULL || old_parent !=
            (dom_node *) parent) {
        if (old_parent != NULL) {
            dom_node_unref(old_parent);
        }
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    dom_node_unref(old_parent);
    new_child = NULL;
    result = pcore_relation_child_node_at((dom_node *) source_parent,
            source_index, &new_child);
    if (result != 0) {
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(new_child, &new_type) != DOM_NO_ERR ||
            new_type != expected_type) {
        dom_node_unref(new_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    new_parent = NULL;
    if (dom_node_get_parent_node(new_child, &new_parent) != DOM_NO_ERR ||
            new_parent == NULL || new_parent !=
            (dom_node *) source_parent) {
        if (new_parent != NULL) {
            dom_node_unref(new_parent);
        }
        dom_node_unref(new_child);
        dom_node_unref((dom_node *) source_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    dom_node_unref(new_parent);
    replaced = NULL;
    err = dom_node_replace_child((dom_node *) parent, new_child,
            (dom_node *) old_child, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref(new_child);
    dom_node_unref((dom_node *) source_parent);
    dom_node_unref((dom_node *) old_child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeReplaceElementChildById(HANDLE hDoc,
        const char *parent_id, const char *new_child_id,
        const char *old_child_id)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *new_child;
    dom_element *old_child;
    dom_node *new_parent;
    dom_node *old_parent;
    dom_node *replaced;
    dom_node_type parent_type;
    dom_node_type new_type;
    dom_node_type old_type;
    const char *structural;
    dom_exception err;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            new_child_id == NULL || new_child_id[0] == '\0' ||
            old_child_id == NULL || old_child_id[0] == '\0') {
        return 1;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    new_child = pcore_element_by_id(doc, new_child_id);
    old_child = pcore_element_by_id(doc, old_child_id);
    if (parent == NULL || new_child == NULL || old_child == NULL) {
        if (old_child != NULL) {
            dom_node_unref((dom_node *) old_child);
        }
        if (new_child != NULL) {
            dom_node_unref((dom_node *) new_child);
        }
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) new_child,
            &new_type) != DOM_NO_ERR || dom_node_get_node_type(
            (dom_node *) old_child, &old_type) != DOM_NO_ERR ||
            parent_type != DOM_ELEMENT_NODE || new_type != DOM_ELEMENT_NODE ||
            old_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) new_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) new_child);
    if (structural != NULL) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) new_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) old_child);
    if (structural != NULL || old_child == parent || new_child == parent) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) new_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    new_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) new_child, &new_parent) !=
            DOM_NO_ERR || new_parent == NULL) {
        if (new_parent != NULL) {
            dom_node_unref(new_parent);
        }
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) new_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    old_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) old_child, &old_parent) !=
            DOM_NO_ERR || old_parent == NULL || old_parent !=
            (dom_node *) parent) {
        if (old_parent != NULL) {
            dom_node_unref(old_parent);
        }
        dom_node_unref(new_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) new_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    if (new_child == old_child) {
        dom_node_unref(old_parent);
        dom_node_unref(new_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) new_child);
        dom_node_unref((dom_node *) parent);
        return 0;
    }
    dom_node_unref(old_parent);
    replaced = NULL;
    err = dom_node_replace_child((dom_node *) parent,
            (dom_node *) new_child, (dom_node *) old_child, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref(new_parent);
    dom_node_unref((dom_node *) old_child);
    dom_node_unref((dom_node *) new_child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeReplaceElementChildWithTextById(HANDLE hDoc,
        const char *parent_id, const char *old_child_id, const char *text)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *old_child;
    dom_node *old_parent;
    dom_string *content;
    dom_text *new_text;
    dom_node *replaced;
    dom_node_type parent_type;
    dom_node_type old_type;
    const char *structural;
    dom_exception err;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            old_child_id == NULL || old_child_id[0] == '\0' ||
            text == NULL || !pcore_contenteditable_utf8_valid(text)) {
        return 1;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    old_child = pcore_element_by_id(doc, old_child_id);
    if (parent == NULL || old_child == NULL) {
        if (old_child != NULL) {
            dom_node_unref((dom_node *) old_child);
        }
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) old_child,
            &old_type) != DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            old_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) old_child);
    if (structural != NULL || old_child == parent) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    old_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) old_child, &old_parent) !=
            DOM_NO_ERR || old_parent == NULL) {
        if (old_parent != NULL) {
            dom_node_unref(old_parent);
        }
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    if (old_parent != (dom_node *) parent) {
        dom_node_unref(old_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    dom_node_unref(old_parent);
    content = NULL;
    if (dom_string_create((const uint8_t *) text, strlen(text), &content) !=
            DOM_NO_ERR || content == NULL) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    new_text = NULL;
    err = dom_document_create_text_node(doc, content, &new_text);
    dom_string_unref(content);
    if (err != DOM_NO_ERR || new_text == NULL) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    replaced = NULL;
    err = dom_node_replace_child((dom_node *) parent, (dom_node *) new_text,
            (dom_node *) old_child, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref((dom_node *) new_text);
    dom_node_unref((dom_node *) old_child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeReplaceElementChildWithTextListById(HANDLE hDoc,
        const char *parent_id, const char *old_child_id,
        const char *const *texts, unsigned int text_count)
{
    dom_document *doc;
    dom_element *parent;
    dom_element *old_child;
    dom_node *old_parent;
    dom_document_fragment *fragment;
    dom_string *content;
    dom_text *new_text;
    dom_node *inserted;
    dom_node *replaced;
    dom_node_type parent_type;
    dom_node_type old_type;
    const char *structural;
    dom_exception err;
    unsigned int i;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            old_child_id == NULL || old_child_id[0] == '\0' ||
            texts == NULL || text_count == 0 ||
            text_count > PCORE_NODE_REPLACE_TEXT_LIST_MAX) {
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        if (texts[i] == NULL || !pcore_contenteditable_utf8_valid(texts[i])) {
            return 1;
        }
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    old_child = pcore_element_by_id(doc, old_child_id);
    if (parent == NULL || old_child == NULL) {
        if (old_child != NULL) {
            dom_node_unref((dom_node *) old_child);
        }
        if (parent != NULL) {
            dom_node_unref((dom_node *) parent);
        }
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || dom_node_get_node_type((dom_node *) old_child,
            &old_type) != DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE ||
            old_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    structural = pcore_document_structural_token((dom_node *) old_child);
    if (structural != NULL || old_child == parent) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    old_parent = NULL;
    if (dom_node_get_parent_node((dom_node *) old_child, &old_parent) !=
            DOM_NO_ERR || old_parent == NULL) {
        if (old_parent != NULL) {
            dom_node_unref(old_parent);
        }
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    if (old_parent != (dom_node *) parent) {
        dom_node_unref(old_parent);
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    dom_node_unref(old_parent);
    fragment = NULL;
    err = dom_document_create_document_fragment(doc, &fragment);
    if (err != DOM_NO_ERR || fragment == NULL) {
        dom_node_unref((dom_node *) old_child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        content = NULL;
        if (dom_string_create((const uint8_t *) texts[i], strlen(texts[i]),
                &content) != DOM_NO_ERR || content == NULL) {
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) old_child);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        new_text = NULL;
        err = dom_document_create_text_node(doc, content, &new_text);
        dom_string_unref(content);
        if (err != DOM_NO_ERR || new_text == NULL) {
            if (new_text != NULL) {
                dom_node_unref((dom_node *) new_text);
            }
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) old_child);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) fragment,
                (dom_node *) new_text, &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref((dom_node *) new_text);
        if (err != DOM_NO_ERR) {
            dom_node_unref((dom_node *) fragment);
            dom_node_unref((dom_node *) old_child);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    replaced = NULL;
    err = dom_node_replace_child((dom_node *) parent, (dom_node *) fragment,
            (dom_node *) old_child, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref((dom_node *) old_child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeReplaceCharacterDataChildWithTextListById(
        HANDLE hDoc, const char *parent_id, unsigned int child_index,
        unsigned int node_type, const char *const *texts,
        unsigned int text_count)
{
    dom_document *doc;
    dom_element *parent;
    dom_node *old_child;
    dom_document_fragment *fragment;
    dom_string *content;
    dom_text *new_text;
    dom_node *inserted;
    dom_node *replaced;
    dom_node_type expected_type;
    dom_node_type parent_type;
    dom_node_type old_type;
    dom_exception err;
    unsigned int i;
    int result;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            texts == NULL || text_count == 0 ||
            text_count > PCORE_NODE_REPLACE_CHARACTER_DATA_TEXT_LIST_MAX) {
        return 1;
    }
    if (node_type == 3U) {
        expected_type = DOM_TEXT_NODE;
    } else if (node_type == 4U) {
        expected_type = DOM_CDATA_SECTION_NODE;
    } else if (node_type == 8U) {
        expected_type = DOM_COMMENT_NODE;
    } else {
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        if (texts[i] == NULL || !pcore_contenteditable_utf8_valid(texts[i])) {
            return 1;
        }
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    if (dom_node_get_node_type((dom_node *) parent, &parent_type) !=
            DOM_NO_ERR || parent_type != DOM_ELEMENT_NODE) {
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    old_child = NULL;
    result = pcore_relation_child_node_at((dom_node *) parent, child_index,
            &old_child);
    if (result != 0) {
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(old_child, &old_type) != DOM_NO_ERR ||
            old_type != expected_type) {
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    fragment = NULL;
    err = dom_document_create_document_fragment(doc, &fragment);
    if (err != DOM_NO_ERR || fragment == NULL) {
        dom_node_unref(old_child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        content = NULL;
        err = dom_string_create((const uint8_t *) texts[i], strlen(texts[i]),
                &content);
        if (err != DOM_NO_ERR || content == NULL) {
            dom_node_unref((dom_node *) fragment);
            dom_node_unref(old_child);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        new_text = NULL;
        err = dom_document_create_text_node(doc, content, &new_text);
        dom_string_unref(content);
        if (err != DOM_NO_ERR || new_text == NULL) {
            if (new_text != NULL) {
                dom_node_unref((dom_node *) new_text);
            }
            dom_node_unref((dom_node *) fragment);
            dom_node_unref(old_child);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) fragment,
                (dom_node *) new_text, &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref((dom_node *) new_text);
        if (err != DOM_NO_ERR) {
            dom_node_unref((dom_node *) fragment);
            dom_node_unref(old_child);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    replaced = NULL;
    err = dom_node_replace_child((dom_node *) parent, (dom_node *) fragment,
            old_child, &replaced);
    if (replaced != NULL) {
        dom_node_unref(replaced);
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref(old_child);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_NO_ERR) {
        pcore_render_invalidate(doc);
        return 0;
    }
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    return 1;
}

PCORE_API int PCore_NodeInsertTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text)
{
    dom_document *doc;
    dom_element *parent;
    dom_nodelist *children;
    dom_ulong length;
    dom_node *ref;
    dom_string *content;
    dom_text *new_text;
    dom_node *inserted;
    dom_exception err;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            text == NULL || !pcore_contenteditable_utf8_valid(text)) {
        return 1;
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    children = NULL;
    length = 0;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if ((dom_ulong) child_index > length) {
        dom_nodelist_unref(children);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    ref = NULL;
    if ((dom_ulong) child_index < length) {
        if (dom_nodelist_item(children, (dom_ulong) child_index, &ref) !=
                DOM_NO_ERR || ref == NULL) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    dom_nodelist_unref(children);
    content = NULL;
    if (dom_string_create((const uint8_t *) text, strlen(text), &content) !=
            DOM_NO_ERR || content == NULL) {
        if (ref != NULL) {
            dom_node_unref(ref);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    new_text = NULL;
    err = dom_document_create_text_node(doc, content, &new_text);
    dom_string_unref(content);
    if (err != DOM_NO_ERR || new_text == NULL) {
        if (ref != NULL) {
            dom_node_unref(ref);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) new_text,
            ref, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (ref != NULL) {
        dom_node_unref(ref);
    }
    dom_node_unref((dom_node *) new_text);
    dom_node_unref((dom_node *) parent);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    pcore_render_invalidate(doc);
    return 0;
}

PCORE_API int PCore_NodeInsertTextChildListById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        const char *const *texts, unsigned int text_count)
{
    dom_document *doc;
    dom_element *parent;
    dom_nodelist *children;
    dom_ulong length;
    dom_node *ref;
    dom_document_fragment *fragment;
    dom_string *content;
    dom_text *new_text;
    dom_node *inserted;
    dom_exception err;
    unsigned int i;

    if (hDoc == NULL || parent_id == NULL || parent_id[0] == '\0' ||
            texts == NULL || text_count == 0 ||
            text_count > PCORE_NODE_INSERT_TEXT_LIST_MAX) {
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        if (texts[i] == NULL || !pcore_contenteditable_utf8_valid(texts[i])) {
            return 1;
        }
    }
    doc = (dom_document *) hDoc;
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    children = NULL;
    length = 0;
    if (dom_node_get_child_nodes((dom_node *) parent, &children) !=
            DOM_NO_ERR || children == NULL ||
            dom_nodelist_get_length(children, &length) != DOM_NO_ERR) {
        if (children != NULL) {
            dom_nodelist_unref(children);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    if ((dom_ulong) child_index > length) {
        dom_nodelist_unref(children);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    ref = NULL;
    if ((dom_ulong) child_index < length) {
        if (dom_nodelist_item(children, (dom_ulong) child_index, &ref) !=
                DOM_NO_ERR || ref == NULL) {
            dom_nodelist_unref(children);
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    dom_nodelist_unref(children);
    fragment = NULL;
    err = dom_document_create_document_fragment(doc, &fragment);
    if (err != DOM_NO_ERR || fragment == NULL) {
        if (ref != NULL) {
            dom_node_unref(ref);
        }
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    for (i = 0; i < text_count; i++) {
        content = NULL;
        err = dom_string_create((const uint8_t *) texts[i], strlen(texts[i]),
                &content);
        if (err != DOM_NO_ERR || content == NULL) {
            dom_node_unref((dom_node *) fragment);
            if (ref != NULL) {
                dom_node_unref(ref);
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        new_text = NULL;
        err = dom_document_create_text_node(doc, content, &new_text);
        dom_string_unref(content);
        if (err != DOM_NO_ERR || new_text == NULL) {
            if (new_text != NULL) {
                dom_node_unref((dom_node *) new_text);
            }
            dom_node_unref((dom_node *) fragment);
            if (ref != NULL) {
                dom_node_unref(ref);
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
        inserted = NULL;
        err = dom_node_append_child((dom_node *) fragment,
                (dom_node *) new_text, &inserted);
        if (inserted != NULL) {
            dom_node_unref(inserted);
        }
        dom_node_unref((dom_node *) new_text);
        if (err != DOM_NO_ERR) {
            dom_node_unref((dom_node *) fragment);
            if (ref != NULL) {
                dom_node_unref(ref);
            }
            dom_node_unref((dom_node *) parent);
            return 1;
        }
    }
    inserted = NULL;
    err = dom_node_insert_before((dom_node *) parent, (dom_node *) fragment,
            ref, &inserted);
    if (inserted != NULL) {
        dom_node_unref(inserted);
    }
    if (ref != NULL) {
        dom_node_unref(ref);
    }
    dom_node_unref((dom_node *) fragment);
    dom_node_unref((dom_node *) parent);
    if (err == DOM_HIERARCHY_REQUEST_ERR || err == DOM_WRONG_DOCUMENT_ERR ||
            err == DOM_NOT_FOUND_ERR ||
            err == DOM_NO_MODIFICATION_ALLOWED_ERR) {
        return 2;
    }
    if (err != DOM_NO_ERR) {
        return 1;
    }
    pcore_render_invalidate(doc);
    return 0;
}

static int pcore_node_remove_character_data_child_impl(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        dom_node_type expected_type)
{
    dom_document *doc;
    dom_element *parent;
    dom_node *child;
    dom_node *removed;
    dom_node_type child_type;
    dom_exception err;
    int result;

    doc = (dom_document *) hDoc;
    if (doc == NULL || parent_id == NULL || parent_id[0] == '\0') {
        return 1;
    }
    parent = pcore_element_by_id(doc, parent_id);
    if (parent == NULL) {
        return 2;
    }
    child = NULL;
    result = pcore_relation_child_node_at((dom_node *) parent, child_index,
            &child);
    if (result != 0) {
        dom_node_unref((dom_node *) parent);
        return result == 2 ? 2 : 1;
    }
    if (dom_node_get_node_type(child, &child_type) != DOM_NO_ERR ||
            child_type != expected_type) {
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 2;
    }
    removed = NULL;
    err = dom_node_remove_child((dom_node *) parent, child, &removed);
    if (err != DOM_NO_ERR) {
        if (removed != NULL) {
            dom_node_unref(removed);
        }
        dom_node_unref(child);
        dom_node_unref((dom_node *) parent);
        return 1;
    }
    pcore_render_invalidate(doc);
    if (removed != NULL) {
        dom_node_unref(removed);
    }
    dom_node_unref(child);
    dom_node_unref((dom_node *) parent);
    return 0;
}

PCORE_API int PCore_NodeRemoveTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index)
{
    return pcore_node_remove_character_data_child_impl(hDoc, parent_id,
            child_index, DOM_TEXT_NODE);
}

PCORE_API int PCore_NodeRemoveCharacterDataChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        unsigned int node_type)
{
    dom_node_type expected_type;

    if (node_type == 3U) {
        expected_type = DOM_TEXT_NODE;
    } else if (node_type == 4U) {
        expected_type = DOM_CDATA_SECTION_NODE;
    } else if (node_type == 8U) {
        expected_type = DOM_COMMENT_NODE;
    } else {
        return 1;
    }
    return pcore_node_remove_character_data_child_impl(hDoc, parent_id,
            child_index, expected_type);
}

PCORE_API int PCore_NodeAttributeById(HANDLE hDoc, const char *element_id,
        const char *name, char *value, int value_capacity, int *out_bytes)
{
    dom_element *element;
    dom_string *dom_name;
    dom_string *dom_value;
    dom_exception err;

    if (out_bytes != NULL) {
        *out_bytes = 0;
    }
    if (value != NULL && value_capacity > 0) {
        value[0] = '\0';
    }
    if (name == NULL || name[0] == '\0') {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    dom_name = NULL;
    dom_value = NULL;
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &dom_name) != DOM_NO_ERR || dom_name == NULL) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    err = dom_element_get_attribute(element, dom_name, &dom_value);
    dom_string_unref(dom_name);
    if (err != DOM_NO_ERR) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    if (dom_value == NULL) {
        dom_node_unref((dom_node *) element);
        return 2;
    }
    pcore_copy_dom_string(dom_value, value, value_capacity, out_bytes);
    dom_string_unref(dom_value);
    dom_node_unref((dom_node *) element);
    return 0;
}

PCORE_API int PCore_NodeSetAttributeById(HANDLE hDoc,
        const char *element_id, const char *name, const char *value)
{
    dom_element *element;
    dom_string *dom_name;
    dom_string *dom_value;
    dom_exception err;

    if (name == NULL || name[0] == '\0' || value == NULL) {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    dom_name = NULL;
    dom_value = NULL;
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &dom_name) != DOM_NO_ERR || dom_name == NULL ||
            dom_string_create((const uint8_t *) value, strlen(value),
            &dom_value) != DOM_NO_ERR || dom_value == NULL) {
        if (dom_name != NULL) { dom_string_unref(dom_name); }
        if (dom_value != NULL) { dom_string_unref(dom_value); }
        dom_node_unref((dom_node *) element);
        return 1;
    }
    err = dom_element_set_attribute(element, dom_name, dom_value);
    dom_string_unref(dom_value);
    dom_string_unref(dom_name);
    if (err == DOM_NO_ERR && pcore_node_name_is((dom_node *) element, "img") &&
            (_stricmp(name, "width") == 0 || _stricmp(name, "height") == 0)) {
        pcore_render_invalidate((dom_document *) hDoc);
    }
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeRemoveAttributeById(HANDLE hDoc,
        const char *element_id, const char *name)
{
    dom_element *element;
    dom_string *dom_name;
    dom_exception err;

    if (name == NULL || name[0] == '\0') {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    dom_name = NULL;
    if (dom_string_create((const uint8_t *) name, strlen(name),
            &dom_name) != DOM_NO_ERR || dom_name == NULL) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    err = dom_element_remove_attribute(element, dom_name);
    dom_string_unref(dom_name);
    if (err == DOM_NO_ERR && pcore_node_name_is((dom_node *) element, "img") &&
            (_stricmp(name, "width") == 0 || _stricmp(name, "height") == 0)) {
        pcore_render_invalidate((dom_document *) hDoc);
    }
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeValueById(HANDLE hDoc, const char *element_id,
        char *value, int value_capacity, int *out_bytes)
{
    dom_element *element;
    dom_string *dom_value;
    dom_exception err;

    if (out_bytes != NULL) { *out_bytes = 0; }
    if (value != NULL && value_capacity > 0) { value[0] = '\0'; }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    dom_value = NULL;
    if (pcore_element_name_is(element, "input")) {
        err = dom_html_input_element_get_value(
                (dom_html_input_element *) element, &dom_value);
    } else if (pcore_element_name_is(element, "textarea")) {
        err = dom_html_text_area_element_get_value(
                (dom_html_text_area_element *) element, &dom_value);
    } else if (pcore_element_name_is(element, "select")) {
        err = dom_html_select_element_get_value(
                (dom_html_select_element *) element, &dom_value);
    } else if (pcore_element_name_is(element, "output")) {
        err = pcore_output_get_value(element, &dom_value) == 0 ?
                DOM_NO_ERR : DOM_NOT_SUPPORTED_ERR;
    } else {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    if (err != DOM_NO_ERR) {
        if (dom_value != NULL) { dom_string_unref(dom_value); }
        dom_node_unref((dom_node *) element);
        return 1;
    }
    pcore_copy_dom_string(dom_value, value, value_capacity, out_bytes);
    if (dom_value != NULL) { dom_string_unref(dom_value); }
    dom_node_unref((dom_node *) element);
    return 0;
}

PCORE_API int PCore_NodeSetValueById(HANDLE hDoc, const char *element_id,
        const char *value)
{
    dom_element *element;
    dom_string *dom_value;
    dom_exception err;
    char *normalised;
    size_t source;
    size_t target;
    size_t length;

    if (value == NULL) {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    if (pcore_element_name_is(element, "output")) {
        err = pcore_output_set_value(element, value);
        dom_node_unref((dom_node *) element);
        return err == 0 ? 0 : 1;
    }
    normalised = NULL;
    length = strlen(value);
    if (pcore_element_name_is(element, "textarea")) {
        normalised = (char *) malloc(length + 1);
        if (normalised == NULL) {
            dom_node_unref((dom_node *) element);
            return 1;
        }
        source = 0;
        target = 0;
        while (source < length) {
            if (value[source] == '\r') {
                normalised[target++] = '\n';
                source++;
                if (source < length && value[source] == '\n') {
                    source++;
                }
            } else {
                normalised[target++] = value[source++];
            }
        }
        normalised[target] = '\0';
        value = normalised;
        length = target;
    }
    dom_value = NULL;
    if (dom_string_create((const uint8_t *) value, length,
            &dom_value) != DOM_NO_ERR || dom_value == NULL) {
        free(normalised);
        dom_node_unref((dom_node *) element);
        return 1;
    }
    if (pcore_element_name_is(element, "input")) {
        if (!pcore_dom_input_preserve_default(
                (dom_html_input_element *) element)) {
            err = DOM_NO_MEM_ERR;
        } else {
            err = dom_html_input_element_set_value(
                    (dom_html_input_element *) element, dom_value);
        }
    } else if (pcore_element_name_is(element, "textarea")) {
        err = dom_html_text_area_element_set_value(
                (dom_html_text_area_element *) element, dom_value);
    } else if (pcore_element_name_is(element, "select")) {
        err = dom_html_select_element_set_value(
                (dom_html_select_element *) element, dom_value);
    } else {
        err = DOM_NOT_SUPPORTED_ERR;
    }
    dom_string_unref(dom_value);
    free(normalised);
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeDefaultValueById(HANDLE hDoc,
        const char *element_id, char *value, int value_capacity,
        int *out_bytes)
{
    dom_element *element;
    dom_string *dom_value;
    dom_exception err;

    if (out_bytes != NULL) { *out_bytes = 0; }
    if (value != NULL && value_capacity > 0) { value[0] = '\0'; }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    dom_value = NULL;
    if (pcore_element_name_is(element, "input")) {
        err = dom_html_input_element_get_default_value(
                (dom_html_input_element *) element, &dom_value);
    } else if (pcore_element_name_is(element, "textarea")) {
        err = dom_html_text_area_element_get_default_value(
                (dom_html_text_area_element *) element, &dom_value);
    } else if (pcore_element_name_is(element, "output")) {
        err = pcore_output_get_default_value(element, &dom_value) == 0 ?
                DOM_NO_ERR : DOM_NOT_SUPPORTED_ERR;
    } else {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    if (err != DOM_NO_ERR) {
        if (dom_value != NULL) { dom_string_unref(dom_value); }
        dom_node_unref((dom_node *) element);
        return 1;
    }
    pcore_copy_dom_string(dom_value, value, value_capacity, out_bytes);
    if (dom_value != NULL) { dom_string_unref(dom_value); }
    dom_node_unref((dom_node *) element);
    return 0;
}

PCORE_API int PCore_NodeSetDefaultValueById(HANDLE hDoc,
        const char *element_id, const char *value)
{
    dom_element *element;
    dom_string *dom_value;
    dom_exception err;

    if (value == NULL) {
        return 1;
    }
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        return 1;
    }
    if (pcore_element_name_is(element, "output")) {
        err = pcore_output_set_default_value(element, value);
        dom_node_unref((dom_node *) element);
        return err == 0 ? 0 : 1;
    }
    dom_value = NULL;
    if (dom_string_create((const uint8_t *) value, strlen(value),
            &dom_value) != DOM_NO_ERR || dom_value == NULL) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    if (pcore_element_name_is(element, "input")) {
        err = dom_html_input_element_set_default_value(
                (dom_html_input_element *) element, dom_value);
    } else if (pcore_element_name_is(element, "textarea")) {
        err = dom_html_text_area_element_set_default_value(
                (dom_html_text_area_element *) element, dom_value);
    } else {
        err = DOM_NOT_SUPPORTED_ERR;
    }
    dom_string_unref(dom_value);
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeCheckedById(HANDLE hDoc, const char *element_id,
        int *out_checked)
{
    dom_element *element;
    bool checked;
    dom_exception err;

    if (out_checked == NULL) {
        return 1;
    }
    *out_checked = 0;
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL) {
        if (element != NULL) { dom_node_unref((dom_node *) element); }
        return 1;
    }
    checked = false;
    if (pcore_element_name_is(element, "input")) {
        err = dom_html_input_element_get_checked(
                (dom_html_input_element *) element, &checked);
    } else if (pcore_element_name_is(element, "option")) {
        err = dom_html_option_element_get_selected(
                (dom_html_option_element *) element, &checked);
    } else {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    dom_node_unref((dom_node *) element);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    *out_checked = checked ? 1 : 0;
    return 0;
}

PCORE_API int PCore_NodeSetCheckedById(HANDLE hDoc,
        const char *element_id, int checked)
{
    dom_element *element;
    dom_html_input_element *input;
    bool default_checked;
    dom_exception err;

    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "input")) {
        if (element != NULL) { dom_node_unref((dom_node *) element); }
        return 1;
    }
    input = (dom_html_input_element *) element;
    default_checked = false;
    if (dom_html_input_element_get_default_checked(input,
            &default_checked) != DOM_NO_ERR ||
            dom_html_input_element_set_default_checked(input,
                    default_checked) != DOM_NO_ERR) {
        dom_node_unref((dom_node *) element);
        return 1;
    }
    err = dom_html_input_element_set_checked(input,
            checked ? true : false);
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeDefaultCheckedById(HANDLE hDoc,
        const char *element_id, int *out_checked)
{
    dom_element *element;
    bool checked;
    dom_exception err;

    if (out_checked == NULL) {
        return 1;
    }
    *out_checked = 0;
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "input")) {
        if (element != NULL) { dom_node_unref((dom_node *) element); }
        return 1;
    }
    checked = false;
    err = dom_html_input_element_get_default_checked(
            (dom_html_input_element *) element, &checked);
    dom_node_unref((dom_node *) element);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    *out_checked = checked ? 1 : 0;
    return 0;
}

PCORE_API int PCore_NodeSetDefaultCheckedById(HANDLE hDoc,
        const char *element_id, int checked)
{
    dom_element *element;
    dom_exception err;

    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "input")) {
        if (element != NULL) { dom_node_unref((dom_node *) element); }
        return 1;
    }
    err = dom_html_input_element_set_default_checked(
            (dom_html_input_element *) element, checked ? true : false);
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

/* libdom represents an option's live selected state with the selected
 * attribute. Mark the current defaultSelected value as explicit before
 * changing that attribute so a live mutation cannot accidentally rewrite the
 * parser/default baseline. */
static dom_exception pcore_option_set_selected_live(
        dom_html_option_element *option, bool selected)
{
    bool default_selected;
    dom_exception err;

    default_selected = false;
    err = dom_html_option_element_get_default_selected(option,
            &default_selected);
    if (err != DOM_NO_ERR) {
        return err;
    }
    err = dom_html_option_element_set_default_selected(option,
            default_selected);
    if (err != DOM_NO_ERR) {
        return err;
    }
    return dom_html_option_element_set_selected(option, selected);
}

/* Keep the DOM fallback's select numbering aligned with the retained box
 * bridge.  Box construction visits styled, non-display:none elements in
 * document order and skips a hidden subtree; mirror that bounded walk here so
 * a native control can still commit its state after a script mutation has
 * invalidated the retained layout. */
#define PCORE_SELECT_DOM_MAX_DEPTH 256U

typedef struct pcore_select_dom_lookup {
    unsigned int target;
    unsigned int current;
    dom_html_select_element *select;
} pcore_select_dom_lookup;

static int pcore_select_dom_walk(dom_node *node, unsigned int depth,
        pcore_select_dom_lookup *lookup)
{
    dom_node *child;
    dom_node *next;
    dom_node_type type;
    css_computed_style *style;
    int result;

    if (node == NULL || lookup == NULL || depth >
            PCORE_SELECT_DOM_MAX_DEPTH) {
        return -1;
    }
    if (dom_node_get_node_type(node, &type) != DOM_NO_ERR) {
        return -1;
    }
    if (type == DOM_ELEMENT_NODE) {
        style = pcore_node_computed_style(node);
        /* The box builder omits an unstyled element and its descendants. */
        if (style == NULL || css_computed_display(style, false) ==
                CSS_DISPLAY_NONE) {
            return 0;
        }
        if (pcore_element_name_is((dom_element *) node, "select")) {
            if (lookup->current == lookup->target) {
                lookup->select = (dom_html_select_element *) dom_node_ref(node);
                return lookup->select != NULL ? 1 : -1;
            }
            if (lookup->current == UINT_MAX) {
                return -1;
            }
            lookup->current++;
        }
    }
    child = NULL;
    if (dom_node_get_first_child(node, &child) != DOM_NO_ERR) {
        return -1;
    }
    while (child != NULL) {
        next = NULL;
        result = pcore_select_dom_walk(child, depth + 1U, lookup);
        if (result != 0) {
            dom_node_unref(child);
            return result;
        }
        if (dom_node_get_next_sibling(child, &next) != DOM_NO_ERR) {
            dom_node_unref(child);
            return -1;
        }
        dom_node_unref(child);
        child = next;
    }
    return 0;
}

int pcore_select_dom_at(dom_document *doc, unsigned int select_index,
        dom_html_select_element **out_select)
{
    dom_element *root;
    pcore_select_dom_lookup lookup;
    int result;

    if (out_select == NULL) {
        return 1;
    }
    *out_select = NULL;
    if (doc == NULL) {
        return 1;
    }
    root = NULL;
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        if (root != NULL) {
            dom_node_unref((dom_node *) root);
        }
        return 1;
    }
    lookup.target = select_index;
    lookup.current = 0;
    lookup.select = NULL;
    result = pcore_select_dom_walk((dom_node *) root, 0, &lookup);
    dom_node_unref((dom_node *) root);
    if (result < 0 || lookup.select == NULL) {
        if (lookup.select != NULL) {
            dom_node_unref((dom_node *) lookup.select);
        }
        return 1;
    }
    *out_select = lookup.select;
    return 0;
}

static int pcore_select_set_selected_index_dom(
        dom_html_select_element *select, int index);

int pcore_select_set_option_selected_dom(dom_document *doc,
        unsigned int select_index, unsigned int option_index, int selected)
{
    dom_html_select_element *select;
    dom_html_options_collection *options;
    dom_node *target;
    bool multiple;
    bool select_disabled;
    bool option_disabled;
    dom_exception err;
    uint32_t length;
    int result;

    select = NULL;
    options = NULL;
    target = NULL;
    if (pcore_select_dom_at(doc, select_index, &select) != 0 ||
            select == NULL) {
        return 1;
    }
    select_disabled = false;
    if (pcore_node_effectively_disabled((dom_node *) select, NULL,
            &select_disabled) != 0) {
        dom_node_unref((dom_node *) select);
        return 1;
    }
    if (dom_html_select_element_get_multiple(select, &multiple) !=
            DOM_NO_ERR || dom_html_select_element_get_options(select,
            &options) != DOM_NO_ERR || options == NULL ||
            dom_html_options_collection_get_length(options, &length) !=
            DOM_NO_ERR || option_index >= length) {
        if (options != NULL) {
            dom_html_options_collection_unref(options);
        }
        dom_node_unref((dom_node *) select);
        return 1;
    }
    if (dom_html_options_collection_item(options, option_index, &target) !=
            DOM_NO_ERR || target == NULL) {
        dom_html_options_collection_unref(options);
        dom_node_unref((dom_node *) select);
        return 1;
    }
    option_disabled = false;
    if (pcore_node_effectively_disabled(target, NULL, &option_disabled) !=
            0) {
        dom_node_unref(target);
        dom_html_options_collection_unref(options);
        dom_node_unref((dom_node *) select);
        return 1;
    }
    if (select_disabled || option_disabled) {
        dom_node_unref(target);
        dom_html_options_collection_unref(options);
        dom_node_unref((dom_node *) select);
        return 2;
    }
    if (multiple || !selected) {
        err = pcore_option_set_selected_live(
                (dom_html_option_element *) target, selected ? true : false);
        result = (err == DOM_NO_ERR) ? 0 : 1;
    } else {
        result = pcore_select_set_selected_index_dom(select,
                (int) option_index);
    }
    dom_node_unref(target);
    dom_html_options_collection_unref(options);
    dom_node_unref((dom_node *) select);
    return result;
}

/* Return the retained <select> ancestor for an option. Options nested in an
 * optgroup are included; detached options are not addressable by the public
 * document-id API and therefore fail closed. */
static dom_html_select_element *pcore_option_owner_select(dom_node *option)
{
    dom_node *current;
    dom_node *parent;
    dom_node_type type;
    dom_exception err;

    current = NULL;
    if (option == NULL || dom_node_get_parent_node(option, &current) !=
            DOM_NO_ERR) {
        return NULL;
    }
    while (current != NULL) {
        err = dom_node_get_node_type(current, &type);
        if (err != DOM_NO_ERR) {
            dom_node_unref(current);
            return NULL;
        }
        if (type == DOM_ELEMENT_NODE && pcore_element_name_is(
                (dom_element *) current, "select")) {
            return (dom_html_select_element *) current;
        }
        parent = NULL;
        err = dom_node_get_parent_node(current, &parent);
        dom_node_unref(current);
        if (err != DOM_NO_ERR) {
            if (parent != NULL) {
                dom_node_unref(parent);
            }
            return NULL;
        }
        current = parent;
    }
    return NULL;
}

PCORE_API int PCore_NodeSelectedById(HANDLE hDoc, const char *element_id,
        int *out_selected)
{
    dom_element *element;
    bool selected;
    dom_exception err;

    if (out_selected == NULL) {
        return 1;
    }
    *out_selected = 0;
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "option")) {
        if (element != NULL) {
            dom_node_unref((dom_node *) element);
        }
        return 1;
    }
    selected = false;
    err = dom_html_option_element_get_selected(
            (dom_html_option_element *) element, &selected);
    dom_node_unref((dom_node *) element);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    *out_selected = selected ? 1 : 0;
    return 0;
}

PCORE_API int PCore_NodeSetSelectedById(HANDLE hDoc,
        const char *element_id, int selected)
{
    dom_element *element;
    dom_html_select_element *select;
    dom_html_options_collection *options;
    dom_node *node;
    dom_exception err;
    bool multiple;
    uint32_t length;
    uint32_t i;
    int found;
    int result;

    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "option")) {
        if (element != NULL) {
            dom_node_unref((dom_node *) element);
        }
        return 1;
    }
    select = pcore_option_owner_select((dom_node *) element);
    if (select == NULL || dom_html_select_element_get_multiple(select,
            &multiple) != DOM_NO_ERR) {
        if (select != NULL) {
            dom_node_unref((dom_node *) select);
        }
        dom_node_unref((dom_node *) element);
        return 1;
    }
    result = 1;
    if (!selected || multiple) {
        err = pcore_option_set_selected_live(
                (dom_html_option_element *) element, selected ? true : false);
        result = (err == DOM_NO_ERR) ? 0 : 1;
    } else {
        options = NULL;
        length = 0;
        found = -1;
        if (dom_html_select_element_get_options(select, &options) ==
                DOM_NO_ERR && options != NULL &&
                dom_html_options_collection_get_length(options, &length) ==
                DOM_NO_ERR) {
            for (i = 0; i < length; i++) {
                node = NULL;
                err = dom_html_options_collection_item(options, i, &node);
                if (err != DOM_NO_ERR || node == NULL) {
                    result = 1;
                    break;
                }
                if (node == (dom_node *) element) {
                    found = (int) i;
                }
                dom_node_unref(node);
            }
            if (found >= 0) {
                result = pcore_select_set_selected_index_dom(select, found);
            }
        }
        if (options != NULL) {
            dom_html_options_collection_unref(options);
        }
    }
    dom_node_unref((dom_node *) select);
    dom_node_unref((dom_node *) element);
    return result;
}

PCORE_API int PCore_NodeDefaultSelectedById(HANDLE hDoc,
        const char *element_id, int *out_selected)
{
    dom_element *element;
    bool selected;
    dom_exception err;

    if (out_selected == NULL) {
        return 1;
    }
    *out_selected = 0;
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "option")) {
        if (element != NULL) {
            dom_node_unref((dom_node *) element);
        }
        return 1;
    }
    selected = false;
    err = dom_html_option_element_get_default_selected(
            (dom_html_option_element *) element, &selected);
    dom_node_unref((dom_node *) element);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    *out_selected = selected ? 1 : 0;
    return 0;
}

PCORE_API int PCore_NodeSetDefaultSelectedById(HANDLE hDoc,
        const char *element_id, int selected)
{
    dom_element *element;
    dom_exception err;

    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "option")) {
        if (element != NULL) {
            dom_node_unref((dom_node *) element);
        }
        return 1;
    }
    err = dom_html_option_element_set_default_selected(
            (dom_html_option_element *) element, selected ? true : false);
    dom_node_unref((dom_node *) element);
    return (err == DOM_NO_ERR) ? 0 : 1;
}

PCORE_API int PCore_NodeSelectedIndexById(HANDLE hDoc,
        const char *element_id, int *out_index)
{
    dom_element *element;
    int32_t index;
    dom_exception err;

    if (out_index == NULL) {
        return 1;
    }
    *out_index = -1;
    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "select")) {
        if (element != NULL) { dom_node_unref((dom_node *) element); }
        return 1;
    }
    index = -1;
    err = dom_html_select_element_get_selected_index(
            (dom_html_select_element *) element, &index);
    dom_node_unref((dom_node *) element);
    if (err != DOM_NO_ERR) {
        return 1;
    }
    *out_index = (int) index;
    return 0;
}

static int pcore_select_set_selected_index_dom(
        dom_html_select_element *select, int index)
{
    dom_html_options_collection *options;
    dom_node *node;
    dom_exception err;
    uint32_t length;
    uint32_t i;
    int ok;

    options = NULL;
    if (dom_html_select_element_get_options(select, &options) !=
            DOM_NO_ERR || options == NULL) {
        return 1;
    }
    length = 0;
    if (dom_html_options_collection_get_length(options, &length) !=
            DOM_NO_ERR || (index < -1 ||
            (index >= 0 && (uint32_t) index >= length))) {
        dom_html_options_collection_unref(options);
        return 1;
    }
    ok = 1;
    for (i = 0; i < length; i++) {
        node = NULL;
        err = dom_html_options_collection_item(options, i, &node);
        if (err != DOM_NO_ERR || node == NULL) {
            ok = 0;
            break;
        }
        err = pcore_option_set_selected_live(
                (dom_html_option_element *) node,
                index >= 0 && i == (uint32_t) index);
        dom_node_unref(node);
        if (err != DOM_NO_ERR) {
            ok = 0;
            break;
        }
    }
    dom_html_options_collection_unref(options);
    return ok ? 0 : 1;
}

PCORE_API int PCore_NodeSetSelectedIndexById(HANDLE hDoc,
        const char *element_id, int index)
{
    dom_element *element;
    int result;

    element = pcore_element_by_id((dom_document *) hDoc, element_id);
    if (element == NULL || !pcore_element_name_is(element, "select")) {
        if (element != NULL) { dom_node_unref((dom_node *) element); }
        return 1;
    }
    result = pcore_select_set_selected_index_dom(
            (dom_html_select_element *) element, index);
    dom_node_unref((dom_node *) element);
    return result;
}

PCORE_API int PCore_NodeComputedColor(HANDLE hDoc, const char *tag,
        unsigned long *out_argb)
{
    dom_document *doc = (dom_document *) hDoc;
    dom_node     *root = NULL;
    dom_node     *elem = NULL;
    lwc_string   *want = NULL;
    void         *style = NULL;
    css_color     color;
    int           rc = 1;

    if (doc == NULL || tag == NULL || out_argb == NULL) {
        return 1;
    }
    if (pcore_style_key == NULL) {
        return 1;   /* PCore_StyleDocument has not run */
    }
    if (lwc_intern_string(tag, strlen(tag), &want) != lwc_error_ok) {
        return 1;
    }
    if (dom_document_get_document_element(doc, &root) != DOM_NO_ERR ||
            root == NULL) {
        goto cleanup;
    }
    elem = find_named(root, want);
    if (elem == NULL) {
        goto cleanup;
    }
    if (dom_node_get_user_data(elem, pcore_style_key, &style) != DOM_NO_ERR ||
            style == NULL) {
        goto cleanup;
    }

    (void) css_computed_color((css_computed_style *) style, &color);
    *out_argb = (unsigned long) color;
    rc = 0;

cleanup:
    if (elem != NULL) {
        dom_node_unref(elem);
    }
    if (root != NULL) {
        dom_node_unref(root);
    }
    if (want != NULL) {
        lwc_string_unref(want);
    }
    return rc;
}
