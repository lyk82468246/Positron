/*
 * pcore_internal.h - cross-file API used WITHIN positron_core.dll only.
 *
 * These symbols are not part of the public PCore_* surface in positron_core.h;
 * they let the engine's own translation units share state (e.g. the per-node
 * computed style that PCore_StyleDocument attaches via libdom user-data).
 */

#ifndef PCORE_INTERNAL_H
#define PCORE_INTERNAL_H

#include <dom/dom.h>
#include <libcss/libcss.h>

#include "positron_core.h"

/* Redraw-private GDI context. NetSurf calls plot_clip repeatedly with an
 * absolute logical rectangle; the plotter restores the host page/update clip
 * before applying each one so sibling clips do not accumulate. */
typedef struct pcore_plot_ctx {
    HDC hdc;
    int base_save;
    int base_active;
    int origin_x;
    int origin_y;
    int has_clip;
    int clip_x0;
    int clip_y0;
    int clip_x1;
    int clip_y1;
    int corner_radius;
    HRGN clip_rgn;
} pcore_plot_ctx;

void pcore_plot_context_begin(pcore_plot_ctx *ctx, HDC hdc);
void pcore_plot_context_end(pcore_plot_ctx *ctx);

/* Source selection is intentionally bounded for WM6 callers.  The public
 * relation bridge may still truncate a returned string to its caller-owned
 * buffer, but Core never allocates an unbounded candidate while scanning or
 * laying out an image. */
#define PCORE_IMAGE_SOURCE_MAX_BYTES      2048
#define PCORE_IMAGE_SRCSET_MAX_CANDIDATES 16
#define PCORE_IMAGE_SIZES_MAX_COMPONENTS  16
#define PCORE_IMAGE_PICTURE_MAX_SOURCES   8
#define PCORE_IMAGE_PICTURE_MAX_DEPTH     16
#define PCORE_IMAGE_PICTURE_MAX_NODES     64
#define PCORE_IMAGE_SOURCE_MAX_CSS_PX     1000000

struct pcore_css_resolve_recorder;
struct pcore_css_doc_vars;

struct pcore_css_doc_vars *pcore_css_doc_vars_create(void);
void pcore_css_doc_vars_destroy(struct pcore_css_doc_vars *dv);
void pcore_css_doc_vars_collect(struct pcore_css_doc_vars *dv,
        const char *css, unsigned int len, const char *source_url);
void pcore_css_doc_vars_collect_inline(struct pcore_css_doc_vars *dv,
        const char *style, unsigned int len);
unsigned int pcore_css_doc_vars_count(const struct pcore_css_doc_vars *dv);
int pcore_css_doc_vars_has_other_source(const struct pcore_css_doc_vars *dv,
        const char *url);
int pcore_css_has_var_call(const char *css, unsigned int len);

css_stylesheet *pcore_parse_css_recorded(const char *css, unsigned int len,
        const char *url, PCoreResolveUrlFn resolve, void *resolve_pw,
        struct pcore_css_resolve_recorder *recorder, css_error *out_done);

css_stylesheet *pcore_parse_css_recorded_vars(const char *css,
        unsigned int len, const char *url, PCoreResolveUrlFn resolve,
        void *resolve_pw, struct pcore_css_resolve_recorder *recorder,
        const struct pcore_css_doc_vars *doc_vars, css_error *out_done);

css_stylesheet *pcore_parse_inline_css_vars(const char *css,
        unsigned int len, const char *url, PCoreResolveUrlFn resolve,
        void *resolve_pw, const struct pcore_css_doc_vars *doc_vars,
        css_error *out_done);

int pcore_css_resolve_one(PCoreResolveUrlFn resolve, void *pw,
        const char *base, const char *rel, char *out, size_t out_cap);

/* Parse one stylesheet through Positron's compatibility transforms. Unlike
 * the public PCore_ParseCSS entry point, this may return CSS_IMPORTS_PENDING
 * so pcore_select can fetch and register the native libcss import tree. */
css_stylesheet *pcore_parse_css_internal(const char *css, unsigned int len,
        const char *url, PCoreResolveUrlFn resolve, void *resolve_pw,
        css_error *out_done);

/* Parse an element's style="..." declaration list. libcss requires an
 * inline stylesheet flag here; parsing it as a normal rule sheet silently
 * drops the declarations. */
css_stylesheet *pcore_parse_inline_css_internal(const char *css,
        unsigned int len, const char *url, PCoreResolveUrlFn resolve,
        void *resolve_pw, css_error *out_done);

/* Return the css_computed_style PCore_StyleDocument attached to `node`, or NULL
 * if the node is not an element / has not been styled. Borrowed pointer (owned
 * by the node's user-data). */
css_computed_style *pcore_node_computed_style(struct dom_node *node);

css_computed_style *pcore_node_pseudo_style(struct dom_node *node,
        int is_after);

/* Return the default computed style retained on a styled document. Anonymous
 * NetSurf boxes compose this with their parent style. Borrowed pointer. */
css_computed_style *pcore_document_default_style(struct dom_document *doc);

/* Resolve the effective disabled state of a form-associated control. `applies`
 * (when non-NULL) is false for nodes that are not input/button/select/textarea/
 * option/optgroup; `disabled` includes a disabled ancestor fieldset except for
 * descendants of that fieldset's first legend, and an option's disabled
 * optgroup ancestor. Returns non-zero when the DOM traversal could not be
 * completed. */
int pcore_node_effectively_disabled(struct dom_node *node, bool *applies,
        bool *disabled);

/* Resolve a styled SELECT by the same document-order index used by the
 * retained native-control bridge. The returned element is retained and must
 * be released by the caller. */
int pcore_select_dom_at(struct dom_document *doc, unsigned int select_index,
        struct dom_html_select_element **out_select);

/* Set one select option through the live DOM when the retained box tree is
 * unavailable (for example, a script listener invalidated layout while a
 * native control was dispatching a key event). The select index follows the
 * same document-order, visible/styled control enumeration as the box bridge.
 * Return values match PCore_SelectSetOptionSelected: zero for success, one
 * for a missing/invalid select or option, and two for an effectively disabled
 * select or option. */
int pcore_select_set_option_selected_dom(struct dom_document *doc,
        unsigned int select_index, unsigned int option_index, int selected);

/* Resolve a supported form-associated node's current owner from the DOM. A present
 * `form` attribute sets *out_has_attribute even when its value is empty or
 * invalid; in that case *out_owner remains NULL and no ancestor fallback is
 * allowed. When the attribute is absent, the nearest ancestor form is
 * returned. A non-NULL owner is retained for the caller. */
int pcore_form_control_owner(struct dom_document *doc,
        struct dom_node *control, struct dom_element **out_owner,
        int *out_has_attribute);

/* Visit supported input/select/textarea/button controls owned by `form` in
 * document order. The visitor sees a retained node for the duration of its
 * call and must not unref it. Return 0 to continue, a positive value to stop
 * successfully, or a negative value to abort. The traversal returns zero for
 * completion/early stop and non-zero for invalid input or DOM failure. */
typedef int (*pcore_form_control_visit_fn)(struct dom_node *node, void *pw);
int pcore_form_controls_visit(struct dom_document *doc,
        struct dom_element *form, pcore_form_control_visit_fn visit,
        void *pw);
/* Visit output elements owned by `form` in document order. This separate
 * traversal keeps output out of validation/submission visitors while allowing
 * form reset to restore its default-value state. */
int pcore_form_outputs_visit(struct dom_document *doc,
        struct dom_element *form, pcore_form_control_visit_fn visit,
        void *pw);

/* Output elements keep a small Core-owned default-value override so the
 * Browser `value`/`defaultValue` properties and form reset share one state.
 * These helpers return zero on success and non-zero on invalid input, DOM or
 * allocation failure. Returned dom_string values are owned by the caller and
 * must be unref'd. */
int pcore_output_get_value(struct dom_element *output,
        dom_string **out_value);
int pcore_output_set_value(struct dom_element *output, const char *value);
int pcore_output_get_default_value(struct dom_element *output,
        dom_string **out_value);
int pcore_output_set_default_value(struct dom_element *output,
        const char *value);
int pcore_output_reset(struct dom_node *output);

/* Resolve the effective contenteditable mode for a borrowed element node.
 * Unlike the public DOM query this helper does not consume the node
 * reference; it is used by layout/focus snapshots inside the core DLL. */
int pcore_contenteditable_mode(struct dom_node *node, int *out_mode);

/* The engine's unit-conversion context (viewport + dpi), for feeding NetSurf
 * layout's html_content.unit_len_ctx. Implemented in pcore_select.c. */
const css_unit_ctx *pcore_get_unit_ctx(void);

/* Return the authoritative device DPI for Core layout and GDI paint. The
 * public viewport setters update this value before styling/layout; keeping
 * the helper internal prevents measurement code from selecting a different
 * DPI from the paint HDC. */
int pcore_get_device_dpi(void);

/* True when the next public layout must preserve the CSS viewport installed
 * by PCore_SetDeviceViewport while using its physical layout extent. */
extern int pcore_device_viewport_pending;

/* Dynamic selector state retained by the document. Nodes are referenced until
 * replaced or the document is freed. Return 1 when state changed, 0 when it was
 * already equal, and -1 on invalid input/allocation failure. */
int pcore_interaction_set_node(struct dom_document *doc,
        unsigned int state_flags, struct dom_node *node);
void pcore_interaction_snapshot(struct dom_document *doc,
        struct dom_node **focus_node, struct dom_node **active_node,
        struct dom_node **hover_node);

/* Look up raw image bytes cached on `doc` by PCore_FetchImageResources.
 * Returned data is borrowed and remains valid until the document is freed. */
int pcore_image_resource_get(struct dom_document *doc, const char *url,
        const char **out_data, int *out_len);
int pcore_image_resource_retained_get(struct dom_document *doc,
        const char *url, int *out_attempted, void **out_native_image,
        void **out_svg, int *out_width, int *out_height);
int pcore_image_resource_retained_store(struct dom_document *doc,
        const char *url, void *native_image, void *svg,
        int width, int height, const PCoreImageDecodeStats *decode_stats);
/* Resolve one <img> to the bounded source that Core should fetch, decode and
 * expose as currentSrc. The selector accepts at most 16 homogeneous density
 * (x) or width (w) candidates. An img in a picture may instead use the first
 * matching source in document order (at most 8 preceding source elements),
 * with the same media/type and px/vw/vh sizes bounds. Unsupported candidates
 * fall back to the img's own srcset/src. `out_url` is caller-owned UTF-8;
 * out_bytes excludes its terminator. */
int pcore_image_selected_source(struct dom_node *image, char *out_url,
        int url_capacity, int *out_bytes);
void pcore_image_shared_shutdown(void);
void pcore_select_shutdown(void);

/* Build a NetSurf box tree (struct box) from the styled document element
 * `root`, allocating under talloc context `ctx`. Returns the root box, or NULL.
 * The tree is freed by talloc_free(ctx). Boxes borrow DOM node pointers. */
struct box *pcore_box_construct(struct dom_node *root, void *ctx);
struct box *pcore_box_construct_profile(struct dom_node *root, void *ctx,
        PCoreBoxStats *stats);

/* Return the current border-box geometry for one DOM element. Coordinates and
 * dimensions are document CSS pixels; the box tree remains private to the
 * core DLL. Returns 0 when a laid-out box exists and non-zero when the
 * document/element has no usable box. */
int pcore_box_geometry_for_node(struct dom_document *doc,
        struct dom_node *node, int *x, int *y, int *w, int *h);
/* Return the bounded visual fragment count or -1 when the document/element
 * has no laid-out box. Indexed fragments are document CSS-pixel border boxes;
 * the box tree remains private to the core DLL. */
int pcore_box_layout_fragment_count(struct dom_document *doc,
        struct dom_node *node);
int pcore_box_layout_fragment_at(struct dom_document *doc,
        struct dom_node *node, unsigned int index, int *x, int *y,
        int *w, int *h);
/* Return the read-only integer CSS-pixel box metrics used by the script
 * relation boundary. Metrics are available only for laid-out block,
 * replaced, table and flex boxes; the private box tree remains hidden. */
int pcore_box_layout_metrics_for_node(struct dom_document *doc,
        struct dom_node *node, int *offset_width, int *offset_height,
        int *client_width, int *client_height, int *scroll_width,
        int *scroll_height);
/* Return or set retained CSS overflow offsets for one laid-out element. A
 * requested axis of -1 leaves that axis unchanged; outputs are always CSS
 * pixels. */
int pcore_box_overflow_scroll_for_node(struct dom_document *doc,
        struct dom_node *node, int requested_x, int requested_y,
        int *scroll_x, int *scroll_y);
/* Report whether a laid-out element owns a retained horizontal (axis 0) or
 * vertical (axis 1) overflow scrollbar. The helper materializes the same
 * lazy scrollbar pair used by the public scroll setter so relation reads do
 * not depend on a prior paint. Returns 0 with *out_available set to 0/1,
 * 2 when no usable box exists and 1 for invalid input. */
int pcore_box_overflow_axis_available(struct dom_document *doc,
        struct dom_node *node, int axis, int *out_available);
/* Return the document-CSS-pixel origin of a laid-out box's padding/client
 * edge. This is a read-only geometry primitive for the Browser scrollport
 * bridge; it keeps border asymmetry and high-DPI conversion in Core. */
int pcore_box_layout_client_origin_for_node(struct dom_document *doc,
        struct dom_node *node, int *x, int *y);

/* Drop the retained box tree before a DOM tree mutation can detach nodes it
 * borrows. The helper is a no-op for an unlaid-out document and is owned by
 * the Core layout translation unit. */
void pcore_render_invalidate(struct dom_document *doc);

/* Overflow scrollbar helpers owned by pcore_box_inspect.c. */
struct scrollbar;
bool pcore_scrollbar_is_dragging(struct scrollbar *scrollbar);
struct box *pcore_scrollbar_owner(struct scrollbar *scrollbar);
void pcore_box_scrollbars_destroy(struct box *box);

/* Intern the corestrings the ported NetSurf layout.c references. Call once
 * before layout (PCore_Init). Implemented in pcore_nsshim.c. */
void pcore_nsshim_init(void);

/* WM GDI fallback fonts, loaded from the fonts directory beside the DLL. */
int pcore_font_initialize(HMODULE module);
void pcore_font_shutdown(void);
void pcore_font_status(int *symbols_loaded, int *emoji_loaded);
int pcore_font_supports(unsigned long codepoint);

/* The GDI plotter table (defined in pcore_plot_gdi.c), for building a
 * redraw_context to drive NetSurf's html_redraw. */
struct plotter_table;
extern const struct plotter_table pcore_gdi_plotters;

#endif /* PCORE_INTERNAL_H */
