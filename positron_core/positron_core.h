/*
 * positron_core.h - the Positron rendering core.
 *
 * positron_core.dll is the product-level boundary behind which the ported
 * NetSurf engine lives. The four NetSurf static libraries (libwapcaplet /
 * libparserutils / libhubbub via positron_netsurf+positron_hubbub, libcss,
 * libdom) are linked *into* this DLL; callers see only the small PCore_* API
 * below and never include a NetSurf header. This keeps the engine's ~hundreds
 * of internal symbols hidden and gives Positron apps one stable .dll/.lib to
 * link, exactly like positron_tls / positron_json / positron_http.
 *
 * Lifetime contract:
 *   PCore_Init        -> call once before any parse; PCore_Shutdown once after.
 *   PCore_ParseHTML   -> returns a document HANDLE; caller MUST free it with
 *                        PCore_FreeDocument.
 *   PCore_ParseCSS    -> returns a stylesheet HANDLE; caller MUST free it with
 *                        PCore_FreeStylesheet.
 *
 * All string I/O is UTF-8. Opaque HANDLEs wrap the underlying dom_document /
 * css_stylesheet so callers stay decoupled from NetSurf's types.
 */

#ifndef POSITRON_CORE_H
#define POSITRON_CORE_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef POSITRON_CORE_EXPORTS
#  define PCORE_API __declspec(dllexport)
#else
#  define PCORE_API __declspec(dllimport)
#endif

/* Initialise the rendering core. Returns 0 on success, non-zero on failure.
 * This also loads the bundled static fallback fonts from the fonts directory
 * beside positron_core.dll. Missing fonts degrade gracefully; callers can use
 * PCore_FontFallbackStatus to diagnose deployment. */
PCORE_API int PCore_Init(void);

/* Tear down the rendering core and release session font resources. Pair with
 * PCore_Init; nested pairs are reference-counted. */
PCORE_API void PCore_Shutdown(void);

/* Evict unborrowed entries from Core's cross-document parsed CSS cache under
 * low-memory pressure (e.g. WM_HIBERNATE). Preserves live documents and UA
 * default styling. */
PCORE_API void PCore_TrimCaches(void);

/* Report whether the bundled symbols and monochrome emoji fonts were loaded
 * into the current Windows CE session. Output pointers may be NULL. */
PCORE_API void PCore_FontFallbackStatus(int *symbols_loaded,
                                        int *emoji_loaded);

/* Return non-zero when a Unicode scalar is covered by one of the currently
 * loaded bundled symbol/monochrome emoji fonts. This diagnoses packaged font
 * coverage; it does not query arbitrary system or web fonts. */
PCORE_API int PCore_BundledFontSupports(unsigned long codepoint);

/* Parse a UTF-8 HTML document into a DOM tree (hubbub -> libdom binding).
 * `len` may be 0 to mean "html is NUL-terminated, use strlen". Returns an
 * opaque document HANDLE, or NULL on failure. Caller MUST free with
 * PCore_FreeDocument. */
PCORE_API HANDLE PCore_ParseHTML(const char *html, unsigned int len);

/* Free a document HANDLE from PCore_ParseHTML. NULL-safe. */
PCORE_API void PCore_FreeDocument(HANDLE hDoc);

/* Parse a UTF-8 CSS stylesheet (libcss). `len` may be 0 to mean "css is
 * NUL-terminated, use strlen". `url` is the sheet's base URL for @import
 * resolution; pass NULL to use a placeholder (the test sheets have no
 * @import). Returns an opaque stylesheet HANDLE, or NULL on failure. Caller
 * MUST free with PCore_FreeStylesheet. */
PCORE_API HANDLE PCore_ParseCSS(const char *css, unsigned int len,
                                const char *url);

/* Free a stylesheet HANDLE from PCore_ParseCSS. NULL-safe. */
PCORE_API void PCore_FreeStylesheet(HANDLE hSheet);

/* --- Select / computed style (engine layer 2) ----------------------- */

/* Compute the CSS 'color' of the first element named `tag` (case-insensitive,
 * e.g. "p" / "body") in document `hDoc`, applying stylesheet `hSheet` as an
 * author sheet. On success returns 0 and writes the colour to *out_argb in
 * libcss order (0xAARRGGBB); returns non-zero if the element is not found or
 * selection fails. First probe of the select/computed-style layer: it drives
 * the full libcss selection machinery (a select context + a libdom-backed
 * select handler) against the real DOM, the precursor to per-element computed
 * styles for layout. */
PCORE_API int PCore_ComputeColor(HANDLE hDoc, HANDLE hSheet,
                                 const char *tag, unsigned long *out_argb);

/* --- Whole-document styling (engine layer 2, milestone A) ----------- */

/* Style the entire document: walk the DOM top-down and, for each element,
 * compute its style from the UA default sheet + author sheet `hSheet`,
 * resolving inheritance by composing with the parent's computed style. The
 * resulting css_computed_style is attached to each element node (freed when
 * the document is freed). Returns 0 on success. This is the precursor to
 * layout: it turns a parsed DOM + stylesheet into a fully-styled tree. */
PCORE_API int PCore_StyleDocument(HANDLE hDoc, HANDLE hSheet);

/* Embedder-provided resource fetch, used to pull external resources the engine
 * references (<link rel="stylesheet"> CSS, and now <img src> discovery). The
 * engine stays transport-agnostic: legacy calls receive raw references, while
 * the base-aware styling API can hand canonical URLs to `fetch` through the
 * embedder's resolver (e.g. WinINet + positron_http). On success `fetch` returns
 * 0 and sets *out_data
 * (raw bytes owned by the embedder) + *out_len; the engine consumes or copies
 * them before calling `freefn` to release the embedder buffer. `fetch` returns
 * non-zero to skip the resource. CSS and FetchScriptResourcesEx2 accept an
 * empty success: return 0, non-NULL *out_data (at least one owned storage byte)
 * and *out_len=0. No payload byte is read or invented; freefn still releases
 * that buffer exactly once. Negative lengths/NULL data are unavailable. CSS
 * retains empty sheets in its existing bounded cache, including @import.
 * Legacy script discovery and image decoding still require nonempty data.
 * `pw` is passed through opaquely. */
typedef int  (*PCoreFetchFn)(void *pw, const char *url,
                             char **out_data, int *out_len);
typedef void (*PCoreFreeFn)(void *pw, char *data);

/* Image discovery has a versioned callback contract in
 * PCore_FetchImageResourcesEx.  READY keeps the synchronous callback shape
 * and means that a non-empty body was returned.  PENDING means that the
 * embedder registered/queued the URL but does not have bytes yet; Core must
 * not retain a terminal failure for that URL and will call the callback again
 * on a later scan.  TERMINAL_FAIL means that the URL is unavailable or was
 * cancelled and may be retained as a terminal fallback.  A PENDING callback
 * must return NULL/0 output; Core does not cache its result. */
#define PCORE_IMAGE_FETCH_READY        0
#define PCORE_IMAGE_FETCH_PENDING      1
#define PCORE_IMAGE_FETCH_TERMINAL_FAIL 2
typedef PCoreFetchFn PCoreImageFetchFn;

/* Resolve `reference` against `base_url` into the caller-provided buffer.
 * Return 0 on success. This keeps URL policy in the embedder while allowing
 * libcss to resolve @import and url() relative to their owning stylesheet. */
typedef int (*PCoreResolveUrlFn)(void *pw, const char *base_url,
                                const char *reference,
                                char *out_url, int out_capacity);

/* As PCore_StyleDocument, but also fetches and applies external
 * <link rel="stylesheet"> sheets via the embedder's `fetch`/`freefn` (pass NULL
 * for both to skip external CSS, which makes this identical to
 * PCore_StyleDocument). The fetched sheets are author-origin, applied in
 * document order alongside the page's inline <style> blocks. */
PCORE_API int PCore_StyleDocumentEx(HANDLE hDoc, HANDLE hSheet,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw);

/* Base-aware extension of PCore_StyleDocumentEx. `document_url` should be the
 * absolute URL of the document. `resolve` is used for linked stylesheets,
 * nested @import and CSS url() values; pass NULL to retain the legacy raw-URL
 * behavior. Imported sheets use libcss's native pending/register-import API,
 * including media conditions. Failed imports are registered as empty sheets
 * so the rest of the parent stylesheet remains usable. */
PCORE_API int PCore_StyleDocumentEx2(HANDLE hDoc, HANDLE hSheet,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw);

/* Scan the document for non-empty <img src> and computed background-image
 * resources and invoke the embedder's fetch callback for each one. Background
 * URLs are visible after PCore_StyleDocument[Ex]. Successful bodies are copied
 * into a per-document URL cache, so repeated URLs do not fetch again; the cache
 * is freed with the document. A subsequent PCore_LayoutDocument turns cached
 * WM-Imaging or libsvgtiny-decodable resources into NetSurf image carriers;
 * PaintDocument draws them through the matching public image service.
 * A non-zero legacy callback result is treated as a terminal failure, so
 * synchronous callers retain the element's alt/src text fallback.
 * `out_found` receives the number of non-empty image references; `out_fetched`
 * receives the number available from cache or a successful non-empty fetch.
 * Either output pointer may be NULL. Returns 0 when the DOM was scanned. */
PCORE_API int PCore_FetchImageResources(HANDLE hDoc, PCoreFetchFn fetch,
        PCoreFreeFn freefn, void *pw, int *out_found, int *out_fetched);

/* Versioned image-resource discovery for asynchronous embedders.  The
 * document walk and cache ownership are identical to the legacy entry point,
 * but `fetch` must return one of PCORE_IMAGE_FETCH_READY,
 * PCORE_IMAGE_FETCH_PENDING or PCORE_IMAGE_FETCH_TERMINAL_FAIL.  READY
 * requires a non-empty body and stores it before `freefn` is called.  PENDING
 * does not create or update a cache entry, so the next scan retries that URL;
 * TERMINAL_FAIL creates the same terminal fallback used by the legacy
 * non-zero result.  Unknown statuses and malformed READY output fail closed
 * as terminal failures.  Existing PCore_FetchImageResources callers and
 * PCoreFetchFn callbacks keep their original ABI and non-zero semantics. */
PCORE_API int PCore_FetchImageResourcesEx(HANDLE hDoc,
        PCoreImageFetchFn fetch, PCoreFreeFn freefn, void *pw,
        int *out_found, int *out_fetched);

/* External script resource discovery is deliberately separate from JavaScript
 * execution. Scan non-empty <script src> attributes, resolve references when
 * a document URL and resolver are supplied, and invoke the embedder fetch
 * callback for each distinct URL. Inline script text is not executed or
 * cached, and the type attribute is not interpreted by this transport layer;
 * a future script runtime owns those policy decisions. Successful bodies are
 * copied into a per-document cache and repeated references do not fetch again.
 * out_found counts eligible external references (including duplicates), while
 * out_fetched counts references available from cache or a successful non-empty
 * fetch. Either output pointer may be NULL. Returns 0 when the DOM was
 * scanned. */
PCORE_API int PCore_FetchScriptResources(HANDLE hDoc, PCoreFetchFn fetch,
        PCoreFreeFn freefn, void *pw, int *out_found, int *out_fetched);

/* Base-aware form of PCore_FetchScriptResources. document_url is the page URL
 * and resolve is called for each relative reference. Passing NULL for both
 * retains the raw-reference behavior of the legacy function. The resolver
 * and fetch callback receive the same opaque pw. No JavaScript is run by
 * either API. */
PCORE_API int PCore_FetchScriptResourcesEx(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw,
        int *out_found, int *out_fetched);

/* Opt-in empty external scripts; same resolver, ownership, limits and order
 * as Ex. Successful non-NULL/0 callbacks are cached and counted as fetched.
 * GetScriptResource and GetScript report available=1/data_bytes=0 and a
 * document-borrowed non-NULL pointer until document destruction. An empty
 * classic script is a no-op, not a fetch failure. Do not replace its explicit
 * zero length with strlen. Legacy fetch calls still count only nonempty
 * scripts, including when inspecting a cache previously populated by Ex2.
 * This API does not execute scripts, classify MIME/type or grant services. */
#define PCORE_FETCH_SCRIPTS_SKIP_ASYNC 0x01u

PCORE_API int PCore_FetchScriptResourcesEx2(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found, int *out_fetched);
/* Like PCore_FetchScriptResourcesEx2, with optional flags (for example
 * PCORE_FETCH_SCRIPTS_SKIP_ASYNC to skip non-render-blocking <script async>
 * external fetches during the initial blocking pass). */
PCORE_API int PCore_FetchScriptResourcesEx3(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        unsigned int flags, int *out_found, int *out_fetched);
/* Walk non-disabled, non-alternate <link rel="stylesheet" href> elements and
 * invoke fetch for each resolved URL so embedders can prefetch stylesheets in
 * parallel with scripts before PCore_StyleDocumentEx2 runs. */
PCORE_API int PCore_PrefetchStylesheetResources(HANDLE hDoc,
        const char *document_url, PCoreResolveUrlFn resolve,
        PCoreFetchFn fetch, PCoreFreeFn freefn, void *pw_fetch,
        int *out_found);

typedef struct PCoreScriptResourceInfo {
    int available;
    int url_bytes;
    int data_bytes;
} PCoreScriptResourceInfo;

/* Read the successful script bodies retained by the document cache. The count
 * is in document discovery order and returns -1 for an invalid handle.
 * PCore_GetScriptResource returns 0 for a valid index, copies the URL into
 * url when capacity is positive, and returns out_data as a borrowed pointer
 * valid until the document is freed. url_bytes/data_bytes exclude the URL
 * terminator; failed fetches are not cached. */
PCORE_API int PCore_GetScriptResourceCount(HANDLE hDoc);
PCORE_API int PCore_GetScriptResource(HANDLE hDoc, unsigned int index,
        PCoreScriptResourceInfo *out_info, char *url, int url_capacity,
        const char **out_data);

typedef struct PCoreInlineScriptInfo {
    int source_bytes;
    int type_bytes;
} PCoreInlineScriptInfo;

/* Enumerate non-empty inline <script> bodies in document order. Elements with
 * a non-empty src attribute are excluded because their bytes belong to the
 * external resource cache above. The raw type attribute is returned for the
 * embedding runtime to interpret; core does not claim JavaScript execution.
 * Probe calls may pass NULL buffers and use the byte counts to allocate exact
 * UTF-8 storage. A valid index returns 0. */
PCORE_API int PCore_GetInlineScriptCount(HANDLE hDoc);
PCORE_API int PCore_GetInlineScript(HANDLE hDoc, unsigned int index,
        PCoreInlineScriptInfo *out_info, char *source, int source_capacity,
        char *type, int type_capacity);

typedef struct PCoreScriptInfo {
    int kind;             /* 1 = inline body, 2 = external src */
    int available;        /* external body is present in the document cache */
    int source_bytes;     /* non-zero for inline scripts */
    int url_bytes;        /* non-zero for external scripts */
    int type_bytes;
    int data_bytes;       /* cached external body bytes */
} PCoreScriptInfo;

/* Enumerate all non-empty classic script elements in DOM order. Inline bodies
 * and external references are each returned once; an element with both src
 * and text follows the HTML external-src rule and returns only the reference.
 * The resolver arguments must match PCore_FetchScriptResourcesEx if external
 * data should be found in that document cache. The returned external data is
 * borrowed until the document is freed. */
PCORE_API int PCore_GetScriptCount(HANDLE hDoc);
#define PCORE_SCRIPT_FLAG_ASYNC 0x01u
#define PCORE_SCRIPT_FLAG_DEFER 0x02u

PCORE_API int PCore_GetScript(HANDLE hDoc, unsigned int index,
        const char *document_url, PCoreResolveUrlFn resolve, void *pw,
        PCoreScriptInfo *out_info, char *source, int source_capacity,
        char *url, int url_capacity, char *type, int type_capacity,
        const char **out_data);
/* Query HTML boolean script scheduling flags (PCORE_SCRIPT_FLAG_ASYNC /
 * PCORE_SCRIPT_FLAG_DEFER) for the script at DOM index. Returns 0 on success. */
PCORE_API int PCore_GetScriptFlags(HANDLE hDoc, unsigned int index,
        unsigned int *out_flags);

/* Minimal DOM text boundary for an external script/runtime host. IDs and text
 * are UTF-8. The getter reports the full byte count even when the caller only
 * probes or supplies a smaller buffer; an element with no text returns a
 * successful zero-byte result. A successful setter mutates the DOM and drops
 * retained layout; the caller must run style/layout again before painting an
 * already styled page. */
PCORE_API int PCore_NodeExistsById(HANDLE hDoc, const char *element_id);
PCORE_API int PCore_NodeTextContentById(HANDLE hDoc, const char *element_id,
        char *text, int text_capacity, int *out_bytes);
PCORE_API int PCore_NodeSetTextContentById(HANDLE hDoc,
        const char *element_id, const char *text);

/* Read or replace the document's metadata title.  The getter follows the
 * HTML document.title projection: it returns the text content of the first
 * direct <title> child of <head>, or a successful empty snapshot when the
 * document has no usable head/title.  `text` is optional for a size probe and
 * receives a NUL-terminated UTF-8 snapshot when capacity is positive;
 * out_bytes excludes that terminator and reports the complete byte count even
 * when the caller's buffer is smaller.  The setter accepts bounded, valid
 * UTF-8, updates the first title or creates one under the existing head, and
 * invalidates retained layout.  Getter/setter return 0 on success, 2 when a
 * setter cannot address the document head, 3 for malformed or over-budget
 * setter input, and 1 for invalid arguments or another DOM failure. */
#define PCORE_DOCUMENT_TITLE_MAX_BYTES 4096u
PCORE_API int PCore_DocumentTitle(HANDLE hDoc, char *text,
        int text_capacity, int *out_bytes);
PCORE_API int PCore_DocumentSetTitle(HANDLE hDoc, const char *text);

/* Replace all direct children of one live element with a bounded list of
 * newly-created UTF-8 Text nodes. `texts` contains zero to four borrowed
 * strings; a zero count clears the child list and may pass NULL. The complete
 * list is built in a same-document DocumentFragment and committed after the
 * existing children are stashed, so validation/allocation/DOM failure does
 * not leave a partial replacement. Returns 0 after success, 2 when the
 * element is absent or a document-structure token, 3 for invalid UTF-8 or a
 * byte/list bound violation, and 1 for another DOM failure. A successful
 * replacement invalidates retained layout; callers must re-query and style/
 * layout/paint again. This primitive does not reparent existing nodes,
 * dispatch events, execute resources or expose the fragment to callers. */
#define PCORE_NODE_REPLACE_CHILDREN_TEXT_LIST_MAX 4u
#define PCORE_NODE_REPLACE_CHILDREN_TEXT_MAX_BYTES 16384u
PCORE_API int PCore_NodeReplaceChildrenWithTextListById(HANDLE hDoc,
        const char *parent_id, const char *const *texts,
        unsigned int text_count);

/* A bounded mixed child-list item for Element.replaceChildren().  ELEMENT
 * items must name an already-connected direct Element child of the target;
 * TEXT items carry a borrowed UTF-8 string.  The list is borrowed only for
 * the synchronous call and is never retained by Core. */
#define PCORE_NODE_REPLACE_CHILDREN_MIXED_LIST_MAX 4u
#define PCORE_NODE_REPLACE_CHILDREN_MIXED_TEXT_MAX_BYTES 16384u
#define PCORE_NODE_REPLACE_CHILDREN_ITEM_TEXT 1u
#define PCORE_NODE_REPLACE_CHILDREN_ITEM_ELEMENT 2u
typedef struct PCoreNodeReplaceChildrenItem {
    unsigned int kind;
    const char *element_id;
    const char *text;
} PCoreNodeReplaceChildrenItem;
/* Replace all direct children with zero to four primitive Text values and/or
 * existing direct Element children of the same target.  Core stages the
 * complete result and commits it atomically; a failed validation, allocation
 * or DOM operation leaves the old child order intact.  Cross-parent elements,
 * fragments, CharacterData nodes, document structure tokens and duplicate
 * elements return 2; malformed UTF-8, invalid items or byte/list limits return
 * 3; other failures return 1.  A successful replacement invalidates retained
 * layout and returns 0. */
PCORE_API int PCore_NodeReplaceChildrenWithMixedListById(HANDLE hDoc,
        const char *parent_id, const PCoreNodeReplaceChildrenItem *items,
        unsigned int item_count);

/* A bounded node-aware child-list item for Element.replaceChildren().  TEXT
 * items carry a borrowed primitive UTF-8 string.  ELEMENT items name an
 * already-connected direct Element child of the target.  CHARACTER_DATA
 * items address an already-connected direct Text, Comment or CDATA child by
 * its pre-mutation child index and node type.  The item array and all
 * referenced strings are borrowed only for the synchronous call. */
#define PCORE_NODE_REPLACE_CHILDREN_NODE_LIST_MAX 4u
#define PCORE_NODE_REPLACE_CHILDREN_NODE_TEXT_MAX_BYTES 16384u
#define PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_TEXT 1u
#define PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_ELEMENT 2u
#define PCORE_NODE_REPLACE_CHILDREN_NODE_ITEM_CHARACTER_DATA 3u
typedef struct PCoreNodeReplaceChildrenNodeItem {
    unsigned int kind;
    unsigned int node_type;
    const char *element_id;
    unsigned int child_index;
    const char *text;
} PCoreNodeReplaceChildrenNodeItem;
/* Replace all direct children with zero to four primitive Text values and/or
 * existing direct Element or CharacterData children of the same target.
 * Core stages the complete result and commits it atomically; a failed
 * validation, allocation or DOM operation leaves the old child order intact.
 * Cross-parent nodes, fragments, document structure tokens and duplicate
 * nodes return 2; malformed UTF-8, invalid items or byte/list bounds return
 * 3; other failures return 1.  A successful replacement invalidates retained
 * layout and returns 0. */
PCORE_API int PCore_NodeReplaceChildrenWithNodeListById(HANDLE hDoc,
        const char *parent_id,
        const PCoreNodeReplaceChildrenNodeItem *items,
        unsigned int item_count);

/* Replace one live element's child list with a UTF-8 HTML fragment. The
 * parser-backed operation is deliberately bounded: input is limited to
 * PCORE_NODE_HTML_MUTATION_MAX_BYTES, the fragment to
 * PCORE_NODE_HTML_MUTATION_MAX_NODES and
 * PCORE_NODE_HTML_MUTATION_MAX_CHILDREN direct children per element, and
 * nesting to PCORE_NODE_HTML_MUTATION_MAX_DEPTH. Only Element, Text, Comment
 * and CDATA nodes are accepted; document structure tokens, duplicate ids and
 * ids that collide outside the replaced subtree fail before any mutation.
 * The target element keeps its identity, while its old descendants become
 * detached. No script execution, resource fetch or DOM event dispatch is
 * exposed by this boundary. Returns 0 on success, 2 when the target is
 * absent or a document-structure element, 3 for invalid UTF-8 or a bound
 * violation, and 1 for another DOM/parser failure. A successful update
 * invalidates retained layout; callers must style/layout/paint again. */
#define PCORE_NODE_HTML_MUTATION_MAX_BYTES   65536U
#define PCORE_NODE_HTML_MUTATION_MAX_NODES     512U
#define PCORE_NODE_HTML_MUTATION_MAX_DEPTH      64U
#define PCORE_NODE_HTML_MUTATION_MAX_CHILDREN  256U
PCORE_API int PCore_NodeSetInnerHTMLById(HANDLE hDoc,
        const char *element_id, const char *html);

/* Insert a UTF-8 HTML fragment immediately around one live element. Position
 * is one of PCORE_NODE_ADJACENT_HTML_BEFORE_BEGIN, AFTER_BEGIN, BEFORE_END
 * or AFTER_END. The same parser/node/depth/direct-child bounds and element,
 * text, comment and CDATA node subset as innerHTML apply. Existing document
 * ids are never shadowed by the inserted fragment, and no mutation occurs on
 * malformed, duplicate or conflicting input. Returns 0 on success, 2 when
 * the target, parent, position or document structure is unavailable, 3 for
 * invalid UTF-8, id conflict or a bound violation, and 1 for another
 * parser/DOM failure. The target and its existing children keep their
 * identity; a successful insertion invalidates retained layout. No script,
 * resource fetch or DOM event dispatch is exposed by this boundary. */
#define PCORE_NODE_ADJACENT_HTML_BEFORE_BEGIN  1U
#define PCORE_NODE_ADJACENT_HTML_AFTER_BEGIN   2U
#define PCORE_NODE_ADJACENT_HTML_BEFORE_END    3U
#define PCORE_NODE_ADJACENT_HTML_AFTER_END    4U
PCORE_API int PCore_NodeInsertAdjacentHTMLById(HANDLE hDoc,
        const char *element_id, unsigned int position, const char *html);

/* Insert a bounded UTF-8 HTML fragment immediately after the non-empty
 * classic script at `script_index` in document discovery order. This is the
 * Core primitive used by Browser document.write()/writeln() while that
 * script is executing. The fragment uses the same Element/Text/Comment/CDATA
 * parser subset and byte/node/depth/direct-child limits as
 * PCore_NodeInsertAdjacentHTMLById, but script elements are rejected so the
 * host's already enumerated script sequence cannot be reordered or executed
 * implicitly. The script, its parent and existing nodes retain identity;
 * malformed UTF-8, duplicate/conflicting ids, unsupported nodes, an invalid
 * index or an unavailable parent fail before mutation. Returns 0 on success,
 * 2 when the script/index/parent is unavailable, 3 for invalid input or a
 * bound violation, and 1 for another parser/DOM failure. No script, resource
 * fetch or DOM event dispatch is performed. */
PCORE_API int PCore_NodeInsertHTMLAfterScriptByIndex(HANDLE hDoc,
        unsigned int script_index, const char *html);

/* Replace one live element with a parser-backed UTF-8 HTML fragment. This
 * bounded outerHTML surface accepts either one Element root or an empty
 * string (which removes the target); top-level text/comment/multiple roots,
 * document structure elements, duplicate ids and ids colliding outside the
 * replaced subtree fail before mutation. The same byte/node/depth/direct-
 * child limits as innerHTML apply. The old element and descendants become
 * detached, while the new root is inserted at the same parent/index. Returns
 * 0 on success, 2 when the target/parent/structure is unavailable, 3 for
 * invalid UTF-8 or a bound/shape/id violation, and 1 for another parser/DOM
 * failure. No script, resource fetch or DOM event dispatch is exposed; a
 * successful update invalidates retained layout. */
PCORE_API int PCore_NodeSetOuterHTMLById(HANDLE hDoc,
        const char *element_id, const char *html);

/* Replace the data of one direct Text child without changing the child list.
 * `parent_id` is a UTF-8 element id (or a supported document-structure token)
 * and `child_index` is the unfiltered childNodes index, so text/comment and
 * element children retain their DOM positions.  Returns 0 after a Text node
 * was updated, 2 when the parent or index is unavailable or the child is not
 * a Text node, and 1 for invalid input or a DOM failure.  A successful update
 * invalidates retained layout; callers must style/layout/paint again before
 * using geometry or native-control snapshots.  This primitive does not
 * insert, remove or reparent nodes and does not dispatch events. */
PCORE_API int PCore_NodeSetTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text);

/* Replace the data of one direct CharacterData child without changing the
 * child list. The child must be an existing DOM_TEXT_NODE,
 * DOM_COMMENT_NODE or DOM_CDATA_SECTION_NODE; `child_index` is the unfiltered
 * childNodes index. Returns 0 after an update, 2 when the parent/index is
 * unavailable or the child is not CharacterData, and 1 for invalid input or
 * a DOM failure. A successful update invalidates retained layout. This is
 * additive to PCore_NodeSetTextChildById and still does not insert, remove,
 * reparent or dispatch events. */
PCORE_API int PCore_NodeSetCharacterDataChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text);

/* Split one direct Text child at a UTF-16 code-unit boundary. The original
 * child keeps the prefix and a new Text sibling containing the suffix is
 * inserted immediately after it; an offset equal to the length creates an
 * empty sibling. `parent_id` is a UTF-8 element id (or a supported
 * document-structure token) and `child_index` is the unfiltered childNodes
 * index. Text and CDATASection children are accepted; the returned suffix is
 * a Text node. Returns 0 after insertion, 2 when the parent/index is
 * unavailable or the child is not Text/CDATA, 3 when the offset is outside
 * the UTF-16 range or falls inside an encoded astral code point, and 1 for
 * invalid input or another DOM failure. A successful split invalidates
 * retained layout; callers must style/layout/paint again before using
 * geometry or native snapshots. This primitive only changes the CharacterData
 * child list and does not dispatch events, reparent existing nodes or merge
 * adjacent Text/CDATA nodes. */
PCORE_API int PCore_NodeSplitTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        unsigned int offset);

/* Replace one direct Text/CDATA child and all logically adjacent Text/CDATA
 * siblings with one UTF-8 value. The target keeps its DOM identity and is
 * placed at the first position of the adjacent run; element and comment
 * boundaries stop the run. `parent_id` is the UTF-8 element id (or a
 * supported document-structure token), and `child_index` is the unfiltered
 * childNodes index of the target before replacement. Returns 0 after the
 * replacement, 2 when the parent/index is unavailable or the child is not a
 * Text/CDATA node, and 1 for invalid input or another DOM failure. A
 * successful replacement invalidates retained layout; callers must
 * style/layout/paint again before using geometry or native-control snapshots.
 * This primitive does not dispatch events and does not expose detached-node
 * mutation. */
PCORE_API int PCore_NodeReplaceWholeTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text);

/* Normalize the direct child list of one addressed element. Empty Text and
 * CDATASection children are removed and adjacent Text/CDATA children are
 * merged into the first non-empty node in each run; other children are
 * boundaries. The operation is intentionally bounded to this element's
 * direct children so a caller can control recursive traversal and cache
 * reconciliation. Returns 0 after normalization, 2 when the element is
 * unavailable/non-element and 1 for invalid input or another DOM failure. A
 * changed list invalidates retained layout; callers must style/layout/paint
 * again. No events, resource fetches, reparenting or general live collection
 * are provided. */
PCORE_API int PCore_NodeNormalizeById(HANDLE hDoc, const char *element_id);

/* Remove one element child from one element parent. Both arguments are
 * UTF-8 DOM ids (the three reserved document-structure tokens are rejected
 * as removable children). The operation requires the child to be a direct
 * child of the named parent; it never re-parents, clones or removes a
 * document root. Returns 0 after removal, 2 when either element is absent,
 * non-removable or not a direct parent/child pair, and 1 for invalid input or
 * a DOM failure. Any retained layout is invalidated after a successful
 * removal; callers must style/layout/paint again before using geometry or
 * native-control snapshots. No events, resource fetches or native-control
 * work are dispatched by this Core primitive. */
PCORE_API int PCore_NodeRemoveChildById(HANDLE hDoc,
        const char *parent_id, const char *child_id);

/* Insert one existing element before another direct element child, or append
 * it when `reference_child_id` is NULL. Both node ids are UTF-8 and must
 * address elements in this document; the child may be moved from its current
 * element parent, but document structure tokens, Text nodes, fragments and
 * detached nodes are outside this bounded surface. The reference id, when
 * supplied, must be a direct child of `parent_id`. Returns 0 after insertion,
 * 2 when an id, direct relation or hierarchy is unavailable, and 1 for
 * invalid input or another DOM failure. A successful move invalidates retained
 * layout; callers must style/layout/paint again before using geometry or
 * native-control snapshots. No events, resource fetches or live collections
 * are dispatched by this Core primitive. */
PCORE_API int PCore_NodeInsertChildById(HANDLE hDoc,
        const char *parent_id, const char *child_id,
        const char *reference_child_id);

/* Insert one existing element at an unfiltered childNodes index. Both ids
 * are UTF-8 and must address connected elements in this document; the child
 * may be moved from its current element parent. `child_index` may equal the
 * current child count to append, and the indexed reference may be Text,
 * Comment, CDATA or an id-less element. Document structure tokens, detached
 * nodes and hierarchy cycles are rejected. Returns 0 after insertion
 * (including a same-parent no-op before itself), 2 when an id, parent,
 * insertion index or hierarchy is unavailable, and 1 for invalid input or
 * another DOM failure. A successful move invalidates retained layout; callers
 * must style/layout/paint again. No events, resource fetches or live
 * collections are dispatched by this Core primitive. */
PCORE_API int PCore_NodeInsertElementChildAtById(HANDLE hDoc,
        const char *parent_id, const char *child_id,
        unsigned int child_index);

/* Create one new HTML Element and insert it at an unfiltered childNodes
 * index. `parent_id`, `tag_name` and `element_id` are borrowed UTF-8; the
 * parent must be a connected, addressable Element and `element_id` must be
 * non-empty and unique in the document. The new Element starts with no
 * children or attributes beyond its id, so callers may add bounded attributes
 * and Text children through the other Core primitives. `child_index` may
 * equal the current child count to append. Document structure tokens, empty
 * or malformed names, duplicate ids and unavailable parents/indices return
 * 2; malformed UTF-8 or length/name bounds return 3; other DOM/allocation
 * failures return 1. A successful insertion invalidates retained layout;
 * callers must re-query and style/layout/paint before using geometry. No
 * events, script execution, resource fetches or fragment exposure are part
 * of this primitive. */
#define PCORE_NODE_CREATE_ELEMENT_TAG_MAX 32u
#define PCORE_NODE_CREATE_ELEMENT_ID_MAX 255u
PCORE_API int PCore_NodeCreateElementChildAtById(HANDLE hDoc,
        const char *parent_id, const char *tag_name,
        const char *element_id, unsigned int child_index);

/* Create one new Comment and insert it at an unfiltered childNodes index.
 * `parent_id` and `data` are borrowed UTF-8; the parent must be a connected
 * addressable Element and `child_index` may equal its current child count.
 * The returned Comment has no public Core handle: Browser owns any detached
 * wrapper and later materializes it through this primitive. Returns 0 after
 * insertion, 2 when the parent or index is unavailable, 3 for malformed
 * UTF-8 or data over PCORE_NODE_CREATE_COMMENT_DATA_MAX_BYTES, and 1 for
 * invalid input or another DOM/allocation failure. A successful insertion
 * invalidates retained layout; no events, script, resource fetches or
 * DocumentFragment exposure are part of this primitive. */
#define PCORE_NODE_CREATE_COMMENT_DATA_MAX_BYTES 65535u
PCORE_API int PCore_NodeCreateCommentChildAtById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *data);

/* Create one new CDATASection and insert it at an unfiltered childNodes
 * index. `parent_id` and `data` are borrowed UTF-8; the parent must be a
 * connected addressable Element and `child_index` may equal its current child
 * count. The returned CDATASection has no public Core handle: Browser owns any
 * detached wrapper and later materializes it through this primitive. Returns
 * 0 after insertion, 2 when the parent or index is unavailable, 3 for
 * malformed UTF-8 or data over PCORE_NODE_CREATE_CDATA_DATA_MAX_BYTES, and 1
 * for invalid input or another DOM/allocation failure. A successful insertion
 * invalidates retained layout; no events, script, resource fetches or
 * DocumentFragment exposure are part of this primitive. */
#define PCORE_NODE_CREATE_CDATA_DATA_MAX_BYTES 65535u
PCORE_API int PCore_NodeCreateCDATAChildAtById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *data);

/* Move one existing connected CharacterData child at an unfiltered
 * childNodes index. `source_parent_id`/`source_index` identify a direct
 * Text, CDATA or Comment child and `target_parent_id`/`target_index` identify
 * the destination element and its pre-move insertion position; an index equal
 * to the destination count appends. The node keeps its identity and may move
 * between element parents. The indexed destination reference may be any
 * bounded direct child. Document structure tokens, detached nodes, wrong
 * node types and hierarchy cycles are rejected. Returns 0 after insertion
 * (including a same-parent no-op before itself), 2 when a parent, relation,
 * node type or index is unavailable, and 1 for invalid input or another DOM
 * failure. A successful move invalidates retained layout; callers must
 * re-query and style/layout/paint again. No events, resource fetches or live
 * collections are dispatched by this Core primitive. */
PCORE_API int PCore_NodeInsertCharacterDataChildAtById(HANDLE hDoc,
        const char *source_parent_id, unsigned int source_index,
        unsigned int node_type, const char *target_parent_id,
        unsigned int target_index);

/* Replace one existing direct CharacterData child with another connected
 * CharacterData node from this document. `target_parent_id`/`target_index`
 * identify the old direct Text, CDATA or Comment child and
 * `source_parent_id`/`source_index` identify the new direct child; the two
 * explicit node types must match their indexed nodes. The new node keeps its
 * identity and may move between element parents. Replacing a node with
 * itself is a successful no-op. Document structure tokens, detached nodes,
 * wrong node types and unavailable relations are rejected. Returns 0 after
 * replacement, 2 when a parent, relation, type or index is unavailable, and
 * 1 for invalid input or another DOM failure. A successful replacement
 * invalidates retained layout; callers must re-query and style/layout/paint
 * again. No events, resource fetches or live collections are dispatched. */
PCORE_API int PCore_NodeReplaceCharacterDataChildById(HANDLE hDoc,
        const char *target_parent_id, unsigned int target_index,
        unsigned int target_node_type, const char *source_parent_id,
        unsigned int source_index, unsigned int source_node_type);

/* Replace one direct element child with an existing connected CharacterData
 * node from this document. `parent_id`/`old_child_id` identify the target
 * element and its direct element child; `source_parent_id`/`source_index`
 * identify the new direct Text, CDATA or Comment child and `node_type` must
 * match that indexed node. The new node keeps its identity and may move from
 * another element parent. The old element becomes detached; reserved
 * document/head/body child tokens are rejected. Returns 0 after replacement,
 * 2 when a parent, relation, type or
 * hierarchy is unavailable, and 1 for invalid input or another DOM failure.
 * A successful replacement invalidates retained layout; callers must
 * re-query and style/layout/paint again. No events, native-control work or
 * live collections are dispatched. */
PCORE_API int PCore_NodeReplaceElementChildWithCharacterDataById(
        HANDLE hDoc, const char *parent_id, const char *old_child_id,
        const char *source_parent_id, unsigned int source_index,
        unsigned int node_type);

/* Replace one direct element child with another connected element from the
 * same document. Both ids must resolve to element nodes; old_child_id must
 * name a direct child of parent_id and new_child_id must name an attached
 * element. The replacement may move the new element from another parent or
 * from a later position in the same parent. This bounded operation returns
 * 0 on success (including replacing a node with itself), 2 when the ids,
 * direct-child relation, node types or hierarchy are unavailable, and 1 for
 * argument/DOM failures. It invalidates retained layout on success and does
 * not dispatch events, touch native controls or implement fragments/text
 * insertion. */
PCORE_API int PCore_NodeReplaceElementChildById(HANDLE hDoc,
        const char *parent_id, const char *new_child_id,
        const char *old_child_id);

/* Replace one direct element child with a new UTF-8 Text node. Both ids are
 * UTF-8; `old_child_id` must name a direct element child of `parent_id`.
 * The new Text is inserted at the old child's exact childNodes position and
 * the old element becomes detached. Returns 0 after replacement, 2 when the
 * parent/child relation or node type is unavailable, and 1 for invalid input,
 * malformed UTF-8 or another DOM failure. A successful replacement
 * invalidates retained layout; callers must style/layout/paint again. This
 * primitive does not dispatch events, reparent nodes or implement fragments.
 */
PCORE_API int PCore_NodeReplaceElementChildWithTextById(HANDLE hDoc,
        const char *parent_id, const char *old_child_id, const char *text);

/* Replace one direct element child with a bounded list of newly-created UTF-8
 * Text nodes. `texts` contains `text_count` borrowed strings; the count must
 * be between one and four. The list is inserted at the old child's exact
 * childNodes position in one DOM operation, and the old element becomes
 * detached. Returns 0 after replacement, 2 when the parent/child relation or
 * node type is unavailable, and 1 for invalid input, malformed UTF-8, a list
 * limit violation or another DOM failure. A successful replacement
 * invalidates retained layout; callers must style/layout/paint again. This
 * primitive does not reparent existing nodes, dispatch events or expose a
 * DocumentFragment to callers.
 */
#define PCORE_NODE_REPLACE_TEXT_LIST_MAX 4u
PCORE_API int PCore_NodeReplaceElementChildWithTextListById(HANDLE hDoc,
        const char *parent_id, const char *old_child_id,
        const char *const *texts, unsigned int text_count);

/* Replace one direct CharacterData child with a bounded list of newly-created
 * UTF-8 Text nodes. `node_type` must be the DOM value 3 (Text), 4 (CDATA) or
 * 8 (Comment); `child_index` is the unfiltered childNodes index and `texts`
 * contains one to four borrowed strings. The complete list is built in a
 * DocumentFragment and replaces the target in one DOM operation, so a
 * validation/allocation failure cannot leave a partial mutation. Returns 0
 * after replacement, 2 when the parent/index/type is unavailable and 1 for
 * invalid input, malformed UTF-8, a list limit violation or another DOM
 * failure. A successful replacement invalidates retained layout; callers must
 * re-query and style/layout/paint again. The old CharacterData node is
 * detached; this primitive does not dispatch events or reparent existing
 * nodes. */
#define PCORE_NODE_REPLACE_CHARACTER_DATA_TEXT_LIST_MAX 4u
PCORE_API int PCore_NodeReplaceCharacterDataChildWithTextListById(
        HANDLE hDoc, const char *parent_id, unsigned int child_index,
        unsigned int node_type, const char *const *texts,
        unsigned int text_count);

/* Insert one new UTF-8 Text child at an unfiltered childNodes index. The
 * parent must be an addressable element; child_index may equal the current
 * child count to append. The inserted node is always new and never reuses or
 * reparents an existing node. Returns 0 after insertion, 2 when the parent
 * or insertion index is unavailable, and 1 for invalid input, malformed
 * UTF-8 or another DOM failure. A successful insertion invalidates retained
 * layout; callers must style/layout/paint again before using geometry or
 * native-control snapshots. This primitive does not dispatch events, remove
 * nodes, or provide a live collection. */
PCORE_API int PCore_NodeInsertTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index, const char *text);

/* Insert a bounded list of newly-created UTF-8 Text children at an
 * unfiltered childNodes index. `texts` contains `text_count` borrowed
 * strings; the count must be between one and four. The complete list is
 * created in a DocumentFragment and inserted in one DOM operation, so
 * validation or allocation failure cannot leave a partial mutation. Returns
 * 0 after insertion, 2 when the parent or index is unavailable, and 1 for
 * invalid input, malformed UTF-8, a list limit violation or another DOM
 * failure. A successful insertion invalidates retained layout; callers must
 * re-query and style/layout/paint again. This primitive never reparents
 * existing nodes, dispatches events or exposes the fragment to callers.
 */
#define PCORE_NODE_INSERT_TEXT_LIST_MAX 4u
PCORE_API int PCore_NodeInsertTextChildListById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        const char *const *texts, unsigned int text_count);

/* Remove one existing direct Text child at an unfiltered childNodes index.
 * The parent must be an addressable element and the indexed child must be a
 * DOM_TEXT_NODE; no other node type, reparenting or document-structure token
 * is accepted. Returns 0 after removal, 2 when the parent/index/type is not
 * available, and 1 for invalid input or another DOM failure. A successful
 * removal invalidates retained layout; callers must style/layout/paint again
 * before using geometry or native-control snapshots. */
PCORE_API int PCore_NodeRemoveTextChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index);

/* Remove one existing direct CharacterData child at an unfiltered
 * childNodes index. `node_type` must be the DOM value 3 (Text), 4 (CDATA)
 * or 8 (Comment); the indexed child must have that exact type. The parent
 * must be an addressable element. Returns 0 after removal, 2 when the
 * parent/index/type is unavailable, and 1 for invalid input or another DOM
 * failure. A successful removal invalidates retained layout; callers must
 * style/layout/paint again before using geometry or native-control
 * snapshots. This additive primitive does not dispatch events, fetch
 * resources, reparent nodes or provide a live collection. The older
 * PCore_NodeRemoveTextChildById entry point remains ABI-compatible and is
 * the Text-only wrapper of this contract. */
PCORE_API int PCore_NodeRemoveCharacterDataChildById(HANDLE hDoc,
        const char *parent_id, unsigned int child_index,
        unsigned int node_type);

/* Minimal single-element contenteditable boundary for browser/runtime hosts.
 * The effective state walks the element's ancestors: an explicit true or
 * empty value enables editing, false disables it, plaintext-only enables the
 * bounded plain-text mode, and an unknown value inherits.  `mode` is zero
 * when the effective element is not editable, one for the ordinary bounded
 * text mode and two for plaintext-only.  text_bytes is the current UTF-8
 * textContent byte count.  The query is DOM-only and does not require style
 * or layout. */
#define PCORE_CONTENTEDITABLE_MODE_NONE          0
#define PCORE_CONTENTEDITABLE_MODE_TEXT          1
#define PCORE_CONTENTEDITABLE_MODE_PLAINTEXT_ONLY 2
#define PCORE_CONTENTEDITABLE_TEXT_MAX_BYTES     8192
typedef struct PCoreContentEditableInfo {
    unsigned long size;
    int editable;
    int mode;
    int text_bytes;
} PCoreContentEditableInfo;

/* Read the effective contenteditable state of the element addressed by its
 * UTF-8 id. Returns 0 for an existing element, or non-zero for invalid input,
 * an absent id, a short output structure or a DOM failure. */
PCORE_API int PCore_ContentEditableInfoById(HANDLE hDoc,
        const char *element_id, PCoreContentEditableInfo *out_info);

/* Replace one editable element's textContent with bounded valid UTF-8 plain
 * text. This intentionally collapses child markup into one text node and
 * never dispatches input events; the Browser/host input transaction owns
 * beforeinput cancellation and input dispatch. A successful mutation drops
 * retained layout; the caller must style/layout/paint again. Returns 0 on
 * success, 1 for invalid/absent DOM, 2 when the effective element is not
 * editable, and 3 when the text exceeds
 * PCORE_CONTENTEDITABLE_TEXT_MAX_BYTES or is invalid UTF-8. */
PCORE_API int PCore_ContentEditableSetTextById(HANDLE hDoc,
        const char *element_id, const char *text);

/* Bounded laid-out editing-host snapshot for a native/browser host. Only
 * effective editing hosts with a non-empty id, a visible box and at most
 * PCORE_CONTENTEDITABLE_TEXT_MAX_BYTES of UTF-8 text are returned. A nested
 * editable descendant is not a second host: the nearest effective editing
 * ancestor owns the native surface. DOM order is stable and the index is
 * bounded by PCORE_CONTENTEDITABLE_TARGET_MAX. The output structure must be
 * size-tagged; id/text buffers are optional probes and report byte counts
 * excluding their terminating NUL. Return 0 for a target, 1 for an absent
 * target/layout or DOM failure, and 2 when a supplied buffer is too small. */
#define PCORE_CONTENTEDITABLE_TARGET_MAX 16U
typedef struct PCoreContentEditableTargetInfo {
    unsigned long size;
    int x;
    int y;
    int width;
    int height;
    int mode;
    int text_bytes;
    int id_bytes;
} PCoreContentEditableTargetInfo;
PCORE_API int PCore_ContentEditableTargetInfo(HANDLE hDoc,
        unsigned int index, PCoreContentEditableTargetInfo *out_info,
        char *element_id, int id_capacity, char *text, int text_capacity);
/* Minimal UTF-8 attribute boundary for script/runtime hosts. The getter
 * returns 0 when present, 2 when the element exists but the attribute does
 * not, and 1 for invalid input/DOM failure. out_bytes excludes the NUL. */
PCORE_API int PCore_NodeAttributeById(HANDLE hDoc, const char *element_id,
        const char *name, char *value, int value_capacity, int *out_bytes);
PCORE_API int PCore_NodeSetAttributeById(HANDLE hDoc,
        const char *element_id, const char *name, const char *value);
PCORE_API int PCore_NodeRemoveAttributeById(HANDLE hDoc,
        const char *element_id, const char *name);

/* A native form-control event may target a control whose author markup has
 * no id.  The host receives a short-lived opaque token for that synchronous
 * event and may use these bounded attribute operations while the callback is
 * active.  The token is never a persistent DOM id and must not be retained. */
PCORE_API int PCore_FormControlAttributeByIndex(HANDLE hDoc,
        unsigned int index, const char *name, char *value, int value_capacity,
        int *out_bytes);
PCORE_API int PCore_FormControlSetAttributeByIndex(HANDLE hDoc,
        unsigned int index, const char *name, const char *value);
PCORE_API int PCore_FormControlRemoveAttributeByIndex(HANDLE hDoc,
        unsigned int index, const char *name);

/* Bounded DOM relationship boundary for script/runtime hosts. The document
 * is intentionally exposed through ID-addressable element wrappers plus the
 * three reserved structural tokens below; elements without a non-empty id
 * are otherwise skipped by the legacy child/sibling collections and are
 * reported as an unavailable relationship. The
 * CHILD_NODE_* relations are the separate, read-only childNodes snapshot:
 * they enumerate every direct child (including text/comment nodes) by index;
 * an element child id is returned when that child has a non-empty id or is
 * one of the reserved documentElement/head/body structural nodes.
 * String results use the same probe/truncation contract as
 * PCore_NodeTextContentById. Numeric results are returned through
 * out_number; ATTRIBUTE_NAME_AT and ATTRIBUTE_VALUE_AT enumerate the
 * element's bounded NamedNodeMap in parser order. The four LAYOUT_RECT_*
 * relations return the current laid-out border-box x/y/width/height in
 * document CSS pixels and are unavailable until a successful layout. The
 * LAYOUT_FRAGMENT_COUNT and LAYOUT_FRAGMENT_*_AT relations expose a bounded
 * visual fragment snapshot for the same element. A block-level element has
 * one fragment; an inline element may have several line fragments. The
 * fragment count is capped at PCORE_NODE_LAYOUT_FRAGMENT_MAX, and an indexed
 * query returns the corresponding document-CSS-pixel border-box component.
 * The LAYOUT_OFFSET_*, LAYOUT_CLIENT_* and LAYOUT_SCROLL_* relations return
 * integer CSS-pixel width/height metrics for block, replaced and common
 * table/flex boxes. They are read-only snapshots from the last successful
 * layout; inline/text/hidden/unavailable boxes return unavailable. Offset
 * metrics include borders, client metrics include the retained scrollport's
 * padding (the current scrollbar implementation overlays the edge rather
 * than subtracting a fixed width), and scroll metrics include the bounded
 * descendant extent. The overflow scroll relations below expose the current
 * retained scroll offsets and the two axis-availability flags without forcing
 * a re-layout. A scrollable flag is true only when the retained Core box owns
 * that axis' scrollbar; it does not imply a complete scroll-container tree
 * or scroll chaining. LAYOUT_CLIENT_X/Y expose the padding/client edge origin
 * in document CSS pixels for the bounded Browser scrollport calculation.
 * FORM_CONTROL_DISABLED is a string relationship for input, button, select,
 * textarea, option and optgroup elements: it returns the effective disabled
 * state as UTF-8 "0" or "1", including the supported fieldset and optgroup
 * inheritance rules. FORM_OPTION_DEFAULT_SELECTED is a numeric relationship
 * for option elements: it returns the option's parser/default-selected state
 * as 1 or 0, independently of the live selected state. Both relationships
 * are unavailable for other element types. IMAGE_NATURAL_WIDTH,
 * IMAGE_NATURAL_HEIGHT and IMAGE_COMPLETE are numeric img-only snapshots.
 * They read the document-owned image cache without fetching, decoding or
 * laying out: natural dimensions are zero until a retained decode attempt,
 * complete is true for a source-less image or a terminal cached failure, and
 * non-img targets are unavailable. IMAGE_CURRENT_SRC returns the same
 * bounded source candidate used by image fetching/layout. Up to 16 candidates
 * are accepted. A homogeneous set of positive density (x) descriptors is
 * selected against the current Core device DPI. A homogeneous set of positive
 * width (w) descriptors is selected against a bounded source size: `sizes`
 * accepts a simple CSS length in px/vw/vh and an optional single
 * `(min-width|max-width: <length>)` condition per comma component; an absent
 * or unsupported size falls back to the viewport width. Mixed/invalid
 * descriptors fall back to src. URLs are capped at 2047 bytes.
 * FORM_OWNER resolves a supported form-associated control, fieldset, img,
 * object or output element to its nearest ancestor form. A present `form` attribute instead names a form by id;
 * an empty, invalid, or non-form target has no owner and never falls back to the
 * ancestor. FORM_CONTROL_COUNT and FORM_CONTROL_AT enumerate
 * all supported listed input, select, textarea, button, fieldset, object and
 * output form-associated elements owned by the form
 * in document order, including controls outside the form that use that explicit
 * attribute. Fieldsets, object and output elements are included for
 * HTMLFormElement.elements but remain excluded from the separate
 * successful-control visitor used by submission and FormData. Img has an owner
 * projection but is not listed in either form collection. Fieldset, img, object
 * and output results
 * are read snapshots for one relation query.
 * return value is 0 for a relationship that was found, 2 for an
 * absent/unavailable relationship and 1 for invalid input or a DOM failure.
 * The tree and attribute map are read snapshots for the duration of the host
 * script call; CHILD_NODE_WHOLE_TEXT is available for a direct Text or
 * CDATASection child and returns the logical-adjacent Text/CDATA projection
 * as a bounded UTF-8 snapshot, stopping at element/comment/processing-
 * instruction boundaries. ELEMENT_INNER_HTML and ELEMENT_OUTER_HTML are read-only,
 * bounded UTF-8 serialization projections for an ID-addressable element;
 * they traverse the complete libdom subtree without mutation, events,
 * resource work or layout. Mutation remains on the existing attribute/text
 * APIs. */
#define PCORE_DOCUMENT_ELEMENT_TOKEN "__positron_document_element__"
#define PCORE_DOCUMENT_HEAD_TOKEN    "__positron_document_head__"
#define PCORE_DOCUMENT_BODY_TOKEN    "__positron_document_body__"
/* Prefix for an ephemeral, host-side event target wrapper.  A token with
 * this prefix is valid only during the synchronous native-button callback;
 * it is not an element id and must never be stored in page state. */
#define PCORE_NATIVE_BUTTON_TARGET_PREFIX "__positron_native_button_"
#define PCORE_NATIVE_BUTTON_TARGET_MAX    64u

#define PCORE_NODE_RELATION_PARENT_ELEMENT       1u
#define PCORE_NODE_RELATION_FIRST_CHILD          2u
#define PCORE_NODE_RELATION_LAST_CHILD           3u
#define PCORE_NODE_RELATION_PREVIOUS_SIBLING     4u
#define PCORE_NODE_RELATION_NEXT_SIBLING         5u
#define PCORE_NODE_RELATION_CHILD_COUNT          6u
#define PCORE_NODE_RELATION_TAG_NAME             7u
#define PCORE_NODE_RELATION_FORM_OWNER           8u
#define PCORE_NODE_RELATION_FORM_CONTROL_COUNT   9u
#define PCORE_NODE_RELATION_FORM_CONTROL_AT     10u
#define PCORE_NODE_RELATION_ATTRIBUTE_COUNT     11u
#define PCORE_NODE_RELATION_ATTRIBUTE_NAME_AT   12u
#define PCORE_NODE_RELATION_ATTRIBUTE_VALUE_AT  13u
#define PCORE_NODE_RELATION_CHILD_NODE_COUNT    14u
#define PCORE_NODE_RELATION_CHILD_NODE_TYPE_AT  15u
#define PCORE_NODE_RELATION_CHILD_NODE_NAME_AT  16u
#define PCORE_NODE_RELATION_CHILD_NODE_VALUE_AT 17u
#define PCORE_NODE_RELATION_CHILD_NODE_ID_AT    18u
#define PCORE_NODE_RELATION_CHILD_NODE_TEXT_AT  19u
#define PCORE_NODE_RELATION_LABEL_CONTROL       20u
#define PCORE_NODE_RELATION_CONTROL_LABEL_COUNT 21u
#define PCORE_NODE_RELATION_CONTROL_LABEL_AT    22u
#define PCORE_NODE_RELATION_LAYOUT_RECT_X       23u
#define PCORE_NODE_RELATION_LAYOUT_RECT_Y       24u
#define PCORE_NODE_RELATION_LAYOUT_RECT_WIDTH   25u
#define PCORE_NODE_RELATION_LAYOUT_RECT_HEIGHT  26u
#define PCORE_NODE_RELATION_LAYOUT_FRAGMENT_COUNT 27u
#define PCORE_NODE_RELATION_LAYOUT_FRAGMENT_X_AT   28u
#define PCORE_NODE_RELATION_LAYOUT_FRAGMENT_Y_AT   29u
#define PCORE_NODE_RELATION_LAYOUT_FRAGMENT_WIDTH_AT 30u
#define PCORE_NODE_RELATION_LAYOUT_FRAGMENT_HEIGHT_AT 31u
#define PCORE_NODE_LAYOUT_FRAGMENT_MAX            16u
#define PCORE_NODE_RELATION_LAYOUT_OFFSET_WIDTH   32u
#define PCORE_NODE_RELATION_LAYOUT_OFFSET_HEIGHT  33u
#define PCORE_NODE_RELATION_LAYOUT_CLIENT_WIDTH   34u
#define PCORE_NODE_RELATION_LAYOUT_CLIENT_HEIGHT  35u
#define PCORE_NODE_RELATION_LAYOUT_SCROLL_WIDTH   36u
#define PCORE_NODE_RELATION_LAYOUT_SCROLL_HEIGHT  37u
#define PCORE_NODE_RELATION_LAYOUT_SCROLL_LEFT    38u
#define PCORE_NODE_RELATION_LAYOUT_SCROLL_TOP     39u
#define PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_X   40u
#define PCORE_NODE_RELATION_LAYOUT_SCROLLABLE_Y   41u
#define PCORE_NODE_RELATION_LAYOUT_CLIENT_X       42u
#define PCORE_NODE_RELATION_LAYOUT_CLIENT_Y       43u
#define PCORE_NODE_RELATION_FORM_CONTROL_DISABLED 44u
#define PCORE_NODE_RELATION_FORM_OPTION_DEFAULT_SELECTED 45u
#define PCORE_NODE_RELATION_IMAGE_NATURAL_WIDTH  46u
#define PCORE_NODE_RELATION_IMAGE_NATURAL_HEIGHT 47u
#define PCORE_NODE_RELATION_IMAGE_COMPLETE       48u
#define PCORE_NODE_RELATION_IMAGE_CURRENT_SRC   49u
#define PCORE_NODE_RELATION_CHILD_NODE_WHOLE_TEXT 50u
#define PCORE_NODE_RELATION_ELEMENT_INNER_HTML  51u
#define PCORE_NODE_RELATION_ELEMENT_OUTER_HTML  52u

PCORE_API int PCore_NodeRelationById(HANDLE hDoc, const char *element_id,
        unsigned int relation, unsigned int index, char *out_value,
        int value_capacity, int *out_bytes, int *out_number);
/* One forward child pass using the relationship identity projection (including
 * duplicate IDs). Packed records: four little-endian length bytes, then raw
 * UTF-8 bytes, without a terminator. max_children <= 0 defaults to 256; larger
 * values clamp to 256. out_cap must be 0..65536, with a buffer when positive.
 * Returns 0 complete, 1 truncated, 2 absent/unsupported parent, -1 error.
 * Outputs are initialized before validation. On truncation out_bytes describes
 * the packed prefix; out_count counts observed eligible children, stopping at
 * max_children+1 (so it may exceed the packed record count). Never consume a
 * truncated prefix as complete. All three output pointers are required. */
PCORE_API int PCore_NodeChildElementIdsById(HANDLE hDoc, const char *element_id,
        int max_children, char *out_buf, int out_cap, int *out_bytes,
        int *out_count, int *out_truncated);
/* Version 1 bounded single-compound query. Root is excluded when nonempty;
 * otherwise includes the document element. Output is newline-separated canonical
 * relationship IDs, NUL terminated (out_bytes excludes NUL). No partial output.
 * Returns 0 success, 1 invalid arguments, 2 unsupported/unrepresentable,
 * 3 capacity/allocation failure. No probe/truncation contract. */
#define PCORE_SIMPLE_QUERY_VERSION 1UL
#define PCORE_SIMPLE_QUERY_MAX_DEPTH 256
#define PCORE_SIMPLE_QUERY_MAX_NODES 65536
#define PCORE_SIMPLE_QUERY_MAX_MATCHES 4096
#define PCORE_SIMPLE_QUERY_MAX_BYTES 65535
PCORE_API int PCore_QuerySimpleSelector(HANDLE hDoc, unsigned long version,
        const char *root_id, const char *selector, int first_only,
        char *out_ids, int out_capacity, int *out_bytes);
/* Set one element's retained CSS overflow position and return the actual
 * clamped CSS-pixel position. The element must have a laid-out box; elements
 * without a retained scrollbar are valid no-ops and return zero offsets.
 * Coordinates are non-negative and use -1 only internally for a read
 * snapshot; this public setter always applies both axes. It does not perform
 * scroll chaining, smooth animation or a re-layout. Return 0 on success, 2
 * when the element has no usable laid-out box, and 1 for invalid input. */
PCORE_API int PCore_NodeOverflowScrollToById(HANDLE hDoc,
        const char *element_id, int scroll_x, int scroll_y,
        int *out_x, int *out_y);
/* DOM-level form properties for script/runtime hosts. Value/defaultValue
 * support input, textarea, select.value and output; output.value reflects its
 * descendant text, while setting it keeps a Core-owned default-value override
 * so defaultValue and form reset remain independent. Setting output.defaultValue
 * updates that override while a live value exists, or its text when no override
 * exists; form reset restores the default and clears the override. checked reads
 * input.checked or an option's live selected state, while defaultChecked and
 * checked mutation support input; selectedIndex supports select. Option
 * selected/defaultSelected are exposed separately below so a live selection
 * mutation never changes the parser/default baseline. These functions do not
 * require a styled/layout box tree, so parser-complete scripts may use them
 * before the first layout. String getters use the same probe/truncation
 * contract as PCore_NodeTextContentById. */
PCORE_API int PCore_NodeValueById(HANDLE hDoc, const char *element_id,
        char *value, int value_capacity, int *out_bytes);
PCORE_API int PCore_NodeSetValueById(HANDLE hDoc, const char *element_id,
        const char *value);
PCORE_API int PCore_NodeDefaultValueById(HANDLE hDoc,
        const char *element_id, char *value, int value_capacity,
        int *out_bytes);
PCORE_API int PCore_NodeSetDefaultValueById(HANDLE hDoc,
        const char *element_id, const char *value);
PCORE_API int PCore_NodeCheckedById(HANDLE hDoc, const char *element_id,
        int *out_checked);
PCORE_API int PCore_NodeSetCheckedById(HANDLE hDoc,
        const char *element_id, int checked);
PCORE_API int PCore_NodeDefaultCheckedById(HANDLE hDoc,
        const char *element_id, int *out_checked);
PCORE_API int PCore_NodeSetDefaultCheckedById(HANDLE hDoc,
        const char *element_id, int checked);
/* Option-only live/default selection properties. Getters write 0/1 to the
 * required output and return zero on success; setters return zero on success
 * and non-zero for a missing/non-option id or DOM failure. The live setter
 * applies select single/multiple rules. The default setter changes only the
 * parser/default baseline and does not rewrite the live selected state or
 * trigger layout, paint or native-control work. */
PCORE_API int PCore_NodeSelectedById(HANDLE hDoc, const char *element_id,
        int *out_selected);
PCORE_API int PCore_NodeSetSelectedById(HANDLE hDoc,
        const char *element_id, int selected);
PCORE_API int PCore_NodeDefaultSelectedById(HANDLE hDoc,
        const char *element_id, int *out_selected);
PCORE_API int PCore_NodeSetDefaultSelectedById(HANDLE hDoc,
        const char *element_id, int selected);
PCORE_API int PCore_NodeSelectedIndexById(HANDLE hDoc,
        const char *element_id, int *out_index);
PCORE_API int PCore_NodeSetSelectedIndexById(HANDLE hDoc,
        const char *element_id, int index);

/* Legacy one-shot image helpers. New consumers should use positron_image.dll's
 * retained PImage_CreateBitmapFromMemory/BitmapGetInfo/DrawBitmap API. These
 * exports remain ABI-compatible and forward to that public image service. */
PCORE_API int PCore_ImageInfoFromMemory(const char *data, int len,
        int *out_w, int *out_h);

/* If w/h are <= 0, the image's natural dimensions are used. */
PCORE_API int PCore_DrawImageFromMemory(const char *data, int len, HDC hdc,
        int x, int y, int w, int h);

/* Last WM Imaging bridge failure, for device-side diagnostics. `stage` is:
 * 0 none/success, 1 invalid argument, 2 COM init, 3 factory creation,
 * 4 image-from-buffer, 5 image-info, 6 draw. `hr` is the HRESULT. */
PCORE_API void PCore_ImageLastError(int *out_stage, unsigned long *out_hr);

/* Read back the computed 'color' (0xAARRGGBB) that PCore_StyleDocument
 * attached to the first element named `tag` (case-insensitive). Returns 0 on
 * success, non-zero if the element/style is absent. Used to verify inheritance
 * end-to-end (a child with no color of its own returns its ancestor's). */
PCORE_API int PCore_NodeComputedColor(HANDLE hDoc, const char *tag,
                                      unsigned long *out_argb);

/* --- Block layout (engine layer 3, milestone B) --------------------- */

/* Lay out the styled document through NetSurf's layout_document, given a
 * target extent of `viewport_w` x `viewport_h` device px. Must be called after
 * PCore_StyleDocument. For a high-DPI host, call PCore_SetDeviceViewport
 * before styling; the CSS viewport is then kept separately while this extent
 * remains physical. Legacy callers that do not use that entry point retain
 * the historical explicit-CSS-pixel compatibility behavior. The resulting
 * NetSurf box tree supplies geometry, margin collapse, inline wrapping, flex
 * and common table layout. Returns 0 on success. */
PCORE_API int PCore_LayoutDocument(HANDLE hDoc, int viewport_w, int viewport_h);

typedef struct PCoreLayoutStats {
    unsigned long total_ms;
    unsigned long box_construct_ms;
    unsigned long first_layout_ms;
    unsigned long settling_ms;
    unsigned long finalize_ms;
    int settling_pass;
} PCoreLayoutStats;

/* Read the most recent PCore_LayoutDocument phase timings for this document.
 * `settling_ms` includes overflow detection and the optional second layout;
 * `settling_pass` is 1 only when that second pass ran. Timings are diagnostic
 * GetTickCount deltas and do not alter layout scheduling. */
PCORE_API int PCore_GetLayoutStats(HANDLE hDoc, PCoreLayoutStats *out_stats);

typedef struct PCoreBoxStats {
    unsigned long tree_ms;
    unsigned long backgrounds_ms;
    unsigned long style_ms;
    unsigned long text_ms;
    unsigned long image_ms;
    unsigned long anonymous_ms;
    unsigned long table_normalise_ms;
    unsigned int style_calls;
    unsigned int text_calls;
    unsigned int image_calls;
    unsigned int anonymous_calls;
    unsigned int table_calls;
    unsigned int image_reuses;
    unsigned int image_markup_first;
} PCoreBoxStats;

/* Read non-overlapping box-construction probes from the most recent layout.
 * tree_ms excludes backgrounds_ms. The style/text/image/anonymous/table
 * probes are exclusive work inside tree_ms, so callers may derive tree-other
 * by subtracting them. image_reuses counts document-owned retained handles;
 * image_markup_first counts XML-like bytes dispatched to the SVG service
 * before WM Imaging. This diagnostic API does not alter box construction. */
PCORE_API int PCore_GetBoxStats(HANDLE hDoc, PCoreBoxStats *out_stats);

typedef struct PCoreImageDecodeStats {
    unsigned long svg_total_ms;
    unsigned long svg_setup_ms;
    unsigned long svg_parse_ms;
    unsigned long svg_raster_ms;
    unsigned int svg_creates;
} PCoreImageDecodeStats;

/* Aggregate retained SVG creation timings in this document's image cache.
 * Cached relayouts do not increment svg_creates. Timings come from the
 * creating positron_image.dll object and use GetTickCount resolution. */
PCORE_API int PCore_GetImageDecodeStats(HANDLE hDoc,
        PCoreImageDecodeStats *out_stats);

/* Read back the laid-out content-box (CSS px) of the first element named `tag`.
 * Any of the out pointers may be NULL. Returns 0 on success. */
PCORE_API int PCore_NodeBox(HANDLE hDoc, const char *tag,
                            int *x, int *y, int *w, int *h);

/* Inspect the first laid-out form control named `tag`. kind is 1 for a
 * checkbox and 2 for a radio button. `selected` and `disabled` receive 0/1.
 * This diagnostics API verifies the DOM -> box gadget state carried into
 * NetSurf redraw without exposing the internal form_control structure. */
PCORE_API int PCore_NodeFormControlState(HANDLE hDoc, const char *tag,
                                        int *kind, int *selected,
                                        int *disabled);

/* Inspect a form control in box-tree order. Geometry is in absolute document
 * CSS px; kind is 1 checkbox, 2 radio, 3 single-line text, 4 password,
 * 5 textarea, 6 select, 7 submit, 8 reset, 9 ordinary button and 10 file. */
PCORE_API int PCore_FormControlInfo(HANDLE hDoc, unsigned int index,
                                   int *x, int *y, int *w, int *h,
                                   int *kind, int *selected, int *disabled);

/* Inspect a laid-out form control by its UTF-8 DOM id. The returned geometry
 * and kind use the same document-space coordinates and kind values as
 * PCore_FormControlInfo. Returns 0 for a matching form gadget and non-zero
 * when the id is absent, not laid out, or not a form control. */
PCORE_API int PCore_FormControlInfoById(HANDLE hDoc, const char *element_id,
                                       int *x, int *y, int *w, int *h,
                                       int *kind, int *selected,
                                       int *disabled);

/* Bounded sequential keyboard-focus snapshot. Positive tabindex values come
 * first in ascending order (document order is stable for ties), followed by
 * the zero/default group in document order. Negative or otherwise ineligible
 * targets are omitted. The snapshot includes laid-out, enabled supported form
 * controls, anchors with a non-empty href, the first direct summary of each
 * visible details, and arbitrary laid-out elements carrying a valid
 * non-negative tabindex. File-picker controls remain omitted because their
 * system dialog is a separate host-owned interaction. Form-control kind
 * values are the same 1..10 values returned by PCore_FormControlInfo; link,
 * disclosure and generic tabindex targets use the constants below. Hidden
 * boxes and non-summary descendants of closed disclosure boxes are omitted.
 * The query is bounded by the Core focus snapshot budget and returns 0 for
 * one target and non-zero when the index is absent, the document is not laid
 * out, the budget is exceeded, or output is NULL. */
#define PCORE_FOCUS_TARGET_LINK       11
#define PCORE_FOCUS_TARGET_DISCLOSURE 12
#define PCORE_FOCUS_TARGET_GENERIC    13
#define PCORE_FOCUS_TARGET_CONTENTEDITABLE 14
#define PCORE_FOCUS_FLAG_INCLUDE_FILE 0x01u
/* Return full device-pixel visual border-box geometry (including border and
 * padding, and first-line inline union for BOX_INLINE links) instead of the
 * legacy content-box size. */
#define PCORE_FOCUS_FLAG_VISUAL_BOX   0x02u
typedef struct PCoreFocusTargetInfo {
    int x;
    int y;
    int width;
    int height;
    int kind;
} PCoreFocusTargetInfo;
PCORE_API int PCore_FocusTargetInfo(HANDLE hDoc, unsigned int index,
                                   PCoreFocusTargetInfo *out_info);
/* Bounded sequential keyboard-focus query with explicit inclusion flags.
 * When PCORE_FOCUS_FLAG_INCLUDE_FILE is set, laid-out enabled file-picker
 * controls (kind == 10) participate in the same positive-tabindex/DOM order
 * and pages exceeding the bounded snapshot cap retain the first bounded prefix
 * instead of failing closed. Returns 0 on success and non-zero otherwise. */
PCORE_API int PCore_FocusTargetCountEx(HANDLE hDoc, unsigned int flags,
                                      unsigned int *out_count);
PCORE_API int PCore_FocusTargetInfoEx(HANDLE hDoc, unsigned int index,
                                     unsigned int flags,
                                     PCoreFocusTargetInfo *out_info);
/* Query the same bounded sequential-focus snapshot below one element. The
 * element is resolved by its UTF-8 DOM id; the scoped element itself is
 * included when it is focusable, followed by its descendants in the same
 * positive-tabindex/DOM order as PCore_FocusTargetInfo. This is intended for
 * a host-owned modal focus scope. It does not create native windows or change
 * the document's focus state. Returns 0 for one target and non-zero when the
 * id, layout, index or bounded snapshot is unavailable. */
PCORE_API int PCore_FocusTargetInfoWithin(HANDLE hDoc,
        const char *ancestor_id, unsigned int index,
        PCoreFocusTargetInfo *out_info);
/* Resolve the first laid-out element carrying the boolean `autofocus`
 * attribute. The document-order walk is bounded by the same Core focus
 * budget and uses the same eligibility rules as PCore_FocusTargetInfo().
 * `out_info` receives document-space geometry and kind. When a target has a
 * non-empty UTF-8 id, it is copied to `element_id`; a NULL/zero-capacity
 * buffer is a size probe and `out_bytes` receives the id length. Returns 0
 * when a target was found, 1 when the document is unavailable or has no
 * eligible target, and 2 when the supplied id buffer is too small. The
 * query never changes Core focus or layout state. */
PCORE_API int PCore_AutofocusTargetInfo(HANDLE hDoc,
        PCoreFocusTargetInfo *out_info, char *element_id, int id_capacity,
        int *out_bytes);

/* Resolve a file gadget at a document-space point. `file_index` is the
 * file-only index accepted by PCore_FileInputInfo/SetPath. A disabled gadget
 * still consumes the point. Returns 1 for a file gadget and 0 otherwise. */
PCORE_API int PCore_FileInputAt(HANDLE hDoc, int x, int y,
                               unsigned int *file_index, int *disabled);

typedef struct PCoreFileInputInfo {
    int x;
    int y;
    int width;
    int height;
    int disabled;
    int value_bytes;
    int path_bytes;
} PCoreFileInputInfo;

/* Read one file input in file-only box-tree order. `value` is the UTF-8
 * display filename and `path` is the retained UTF-8 local path. Returns 0 on
 * success. Probe calls may pass NULL buffers; sizes exclude the terminating
 * NUL. */
PCORE_API int PCore_FileInputInfo(HANDLE hDoc, unsigned int file_index,
                                 PCoreFileInputInfo *out_info,
                                 char *value, int value_capacity,
                                 char *path, int path_capacity);

/* Store a selected file. The display value and raw local path are kept
 * separately, following NetSurf's file-gadget model. Both strings are UTF-8.
 * Returns 0 on success. */
PCORE_API int PCore_FileInputSetPath(HANDLE hDoc, unsigned int file_index,
                                    const char *value, const char *path);

typedef struct PCoreTextInputInfo {
    int x;
    int y;
    int width;
    int height;
    int password;
    int read_only;
    int disabled;
    int max_length;
    int value_bytes;
} PCoreTextInputInfo;

/* Enumerate text/password/textarea controls independently of other form
 * controls. Geometry is the border box in absolute document CSS px. `value`
 * receives UTF-8 and is always NUL-terminated when cap > 0. max_length is -1
 * when the element has no limit. This is the platform bridge used by a WM
 * embedder to place native EDIT children over NetSurf's retained box. */
PCORE_API int PCore_TextInputInfo(HANDLE hDoc, unsigned int index,
                                 PCoreTextInputInfo *out_info,
                                 char *value, int cap);

/* Query whether an enumerated text control is a multiline textarea without
 * changing the next94 PCoreTextInputInfo structure layout. */
PCORE_API int PCore_TextInputIsMultiline(HANDLE hDoc, unsigned int index,
                                        int *multiline);

/* Query whether an enumerated text control should display a native border.
 * Returns *has_border=0 when author CSS explicitly suppressed borders (e.g.
 * border:none / border:0) and all four computed border widths are zero. */
PCORE_API int PCore_TextInputHasBorder(HANDLE hDoc, unsigned int index,
                                      int *has_border);

/* Replace one text control's live UTF-8 value and synchronise it to libdom.
 * Textarea CRLF/CR is normalised to LF. Returns 0 on success, 1 for a
 * missing/non-text control, 2 when the control is disabled/read-only, and 3
 * for invalid UTF-8 or maxlength excess. The DOM value survives later
 * style/layout passes. */
PCORE_API int PCore_TextInputSetValue(HANDLE hDoc, unsigned int index,
                                     const char *value);

typedef struct PCoreSelectInfo {
    int x;
    int y;
    int width;
    int height;
    int disabled;
    int multiple;
    int option_count;
    int selected_count;
    int selected_index;
} PCoreSelectInfo;

/* Enumerate select controls independently of other form controls. Geometry
 * is the border box in absolute document CSS px. selected_index is -1 when
 * no option is selected or when a multiple select has more than one
 * selection. */
PCORE_API int PCore_SelectInfo(HANDLE hDoc, unsigned int index,
                              PCoreSelectInfo *out_info);

/* Inspect one option. Label and value are UTF-8 and NUL-terminated whenever
 * the corresponding capacity is greater than zero. */
PCORE_API int PCore_SelectOptionInfo(HANDLE hDoc, unsigned int select_index,
                                    unsigned int option_index,
                                    char *label, int label_cap,
                                    char *value, int value_cap,
                                    int *selected, int *disabled,
                                    int *label_bytes, int *value_bytes);

/* Set one option's selected state and synchronise it to libdom. A single
 * select automatically clears its other options. Returns 0 on success,
 * 1 for a missing select/option, and 2 for a disabled select/option. */
PCORE_API int PCore_SelectSetOptionSelected(HANDLE hDoc,
                                            unsigned int select_index,
                                            unsigned int option_index,
                                            int selected);

/* Inspect one table cell's used border after collapsed-border conflict
 * resolution. Cells and sides are in document order; side uses CSS order
 * 0=top, 1=right, 2=bottom, 3=left. `style` receives the libcss border-style
 * value, `argb` is 0xAARRGGBB and `width` is CSS px. This is a read-only
 * diagnostics API and does not alter layout or redraw. */
PCORE_API int PCore_TableCellBorder(HANDLE hDoc, unsigned int cell_index,
                                   int side, int *style,
                                   unsigned long *argb, int *width);

typedef struct PCoreTableCellGeometry {
    int cell_x;
    int cell_y;
    int cell_width;
    int cell_height;
    int first_text_x;
    int first_text_y;
    int first_text_width;
    int first_text_height;
} PCoreTableCellGeometry;

/* Inspect table-cell and first visible text geometry in absolute page CSS px.
 * This additive diagnostics API is used to verify vertical alignment without
 * exposing NetSurf's internal box tree. */
PCORE_API int PCore_TableCellGeometry(HANDLE hDoc, unsigned int cell_index,
                                     PCoreTableCellGeometry *out_geometry);

/* Read the table-cell vertical alignment carried by the final box style.
 * kind is 1 top, 2 middle, 3 bottom, and 0 for baseline/other. */
PCORE_API int PCore_TableCellVerticalAlign(HANDLE hDoc,
                                          unsigned int cell_index,
                                          int *kind);

typedef struct PCoreTableRowGeometry {
    int row_x;
    int row_y;
    int row_width;
    int row_height;
} PCoreTableRowGeometry;

/* Inspect a table row in document order after layout. This diagnostics API
 * verifies table-height distribution without exposing internal box pointers. */
PCORE_API int PCore_TableRowGeometry(HANDLE hDoc, unsigned int row_index,
                                    PCoreTableRowGeometry *out_geometry);

/* Read a final row box's specified height. kind is 0 auto, 1 percentage,
 * and 2 another specified length; percentage value 25 means 25%. */
PCORE_API int PCore_TableRowSpecifiedHeight(HANDLE hDoc,
                                           unsigned int row_index,
                                           int *kind, int *value);

/* Read back a laid-out list marker by document order. `text` receives the
 * marker's UTF-8 bytes and is always NUL-terminated when cap > 0. The
 * geometry is in absolute page CSS px. Returns non-zero when the marker does
 * not exist or layout has not run. This is a diagnostics/inspection API. */
PCORE_API int PCore_ListMarker(HANDLE hDoc, unsigned int index,
                              char *text, int cap,
                              int *x, int *y, int *w, int *h);

typedef struct PCoreListItemGeometry {
    int item_x;
    int item_y;
    int item_width;
    int item_height;
    int marker_x;
    int marker_y;
    int marker_width;
    int marker_height;
    int first_text_x;
    int first_text_y;
    int wrapped_text_x;
    int wrapped_text_y;
} PCoreListItemGeometry;

/* Inspect list-item flow geometry. Wrapped text coordinates are -1 when the
 * item has no second text line. This additive API is intended for layout
 * diagnostics and does not expose internal NetSurf boxes. */
PCORE_API int PCore_ListItemGeometry(HANDLE hDoc, unsigned int index,
                                    PCoreListItemGeometry *out_geometry);

/* --- Painting (engine layer 4, milestone C) ------------------------- */

/* Paint the laid-out document into a GDI device context through NetSurf's
 * html_redraw and the Positron GDI plotter. Must be called after
 * PCore_StyleDocument + PCore_LayoutDocument. scroll_x/scroll_y are device
 * pixel document offsets and shift the page beneath the viewport. The
 * application owns the window and message loop and calls this from WM_PAINT. */
PCORE_API void PCore_PaintDocument(HANDLE hDoc, HDC hdc,
                                   int scroll_x, int scroll_y);

/* Modal paint result values. */
#define PCORE_MODAL_PAINT_NONE          0
#define PCORE_MODAL_PAINT_APPLIED       1
#define PCORE_MODAL_PAINT_BACKDROP_ONLY 2

/* Paint the document and, when dialog_id is non-empty, compose the bounded
 * modal presentation in the same device context. The normal document is
 * painted first; an opaque WM6-safe backdrop then covers the visible
 * viewport, and the open <dialog> addressed by dialog_id is redrawn above
 * it. dialog_id is borrowed UTF-8 and must be shorter than
 * PCORE_MODAL_DIALOG_ID_MAX. A NULL or empty id performs an ordinary paint
 * and returns PCORE_MODAL_PAINT_NONE. An unknown, closed, unlaid-out or
 * id-less dialog still paints the backdrop and returns
 * PCORE_MODAL_PAINT_BACKDROP_ONLY, allowing a host with stale Browser state
 * to fail closed without exposing the page behind a modal. Returns -1 for an
 * invalid document/HDC or other paint setup failure. */
#define PCORE_MODAL_DIALOG_ID_MAX 128
PCORE_API int PCore_PaintDocumentWithModal(HANDLE hDoc, HDC hdc,
                                   int scroll_x, int scroll_y,
                                   const char *dialog_id);

/* Total laid-out document height in device px (the value is from the most
 * recent PCore_LayoutDocument). Lets the application size a scrollbar. */
PCORE_API int PCore_DocumentHeight(HANDLE hDoc);

/* Total laid-out document width in device px (the value is from the most
 * recent PCore_LayoutDocument). Includes content that overflows the page
 * viewport horizontally, so an application can expose a page-level
 * horizontal scrollbar alongside PCore_DocumentHeight. */
PCORE_API int PCore_DocumentWidth(HANDLE hDoc);

/* Set the rendering viewport: CSS-px width/height (used for vw/vh units and
 * the initial containing block) and the device DPI. Call before styling /
 * layout; defaults are 800x600 @ 96 dpi. The app should pass the real screen
 * size + DPI so styling and layout adapt to the device. A zero/negative
 * argument leaves that field unchanged. */
PCORE_API void PCore_SetViewport(int css_width, int css_height, int dpi);

/* Set a device-backed viewport. `device_width`/`device_height` are physical
 * pixels supplied by the host window and `dpi` is the device DPI. The core
 * derives the CSS viewport (device * 96 / dpi) for media queries and vw/vh,
 * then the next PCore_LayoutDocument uses the original device extent for
 * NetSurf layout and GDI painting. This is the correct entry point for a
 * resizable WM window; PCore_SetViewport remains the explicit CSS-pixel API
 * for engine tests and callers that already own the conversion. */
PCORE_API void PCore_SetDeviceViewport(int device_width, int device_height,
                                       int dpi);

/* --- Links / navigation (engine layer 4, inline milestone) ---------- */

/* Hit-test a document-space point (device px, i.e. client coordinate + the
 * current scroll offset) against laid-out links. This includes an <area>
 * inside a mapped <img> when its bounded default/rect/circle/poly region
 * covers the point; mapped areas take precedence over an enclosing <a>.
 * If a link covers the point, writes its (UTF-8, NUL-terminated, possibly
 * truncated to `cap`) href into `out_href` and returns 1; otherwise returns 0
 * and leaves `out_href` untouched. Must be called after
 * PCore_LayoutDocument. Lets the application turn a tap into a navigation. */
PCORE_API int PCore_LinkAt(HANDLE hDoc, int x, int y,
                           char *out_href, int cap);

/* Hit-test a laid-out link and copy its href, target and rel attributes into
 * caller-owned UTF-8 buffers. Anchors and linked <area> map regions are
 * supported; href is required and must be non-empty, while target/rel are
 * optional HTML attributes returned as empty strings when absent. All three
 * buffers must be non-NULL and have positive capacities; the function fails
 * closed when any value does not fit. The returned metadata is a synchronous
 * snapshot for the host's click transaction and does not transfer DOM
 * ownership. */
PCORE_API int PCore_LinkAtEx(HANDLE hDoc, int x, int y,
                             char *out_href, int href_cap,
                             char *out_target, int target_cap,
                             char *out_rel, int rel_cap);

/* Resolve a laid-out <a href> or linked <area> element by its UTF-8 DOM id.
 * Anchor geometry is its laid-out box; area geometry is the bounded rendered
 * map region in document CSS px. The href is copied into the caller's UTF-8
 * buffer. Returns 0 for a matching link with a non-empty href; returns
 * non-zero when the id is missing, not a supported link, not laid out, not a
 * linked/usable map area, or the output buffer is too small. This narrow
 * lookup is used by browser-owned HTMLElement.click() navigation and does not
 * expose the internal box tree. */
PCORE_API int PCore_LinkInfoById(HANDLE hDoc, const char *element_id,
                                 int *x, int *y, int *w, int *h,
                                 char *out_href, int cap);

/* Resolve a laid-out <a href> or linked <area> element by id and return its
 * bounded link metadata. Geometry and href follow PCore_LinkInfoById();
 * target and rel are raw UTF-8 attribute values, empty when absent. This
 * additive query is intended for browser-owned anchor/area activation and
 * leaves URL resolution, window policy and network side effects to the host. */
PCORE_API int PCore_LinkInfoByIdEx(HANDLE hDoc, const char *element_id,
                                   int *x, int *y, int *w, int *h,
                                   char *out_href, int href_cap,
                                   char *out_target, int target_cap,
                                   char *out_rel, int rel_cap);

/* Resolve a same-document fragment target by its literal UTF-8 DOM id.
 * Geometry is returned in document CSS px after layout, including when the
 * layout uses PCore_SetDeviceViewport. Conversion uses that document's last
 * successful layout DPI, not a later global viewport setting. The host must
 * convert once to device px for physical scrolling/painting/hit testing.
 * Output pointers are optional and remain unchanged on failure. The leading '#'
 * is not part of fragment_id.  Returns 0 for a matching, laid-out element
 * and non-zero when the id is empty/missing, the document is not laid out,
 * or the target has no usable box.  This narrow bridge intentionally leaves
 * percent-decoding, <a name> aliases and scrolling policy to the host. */
PCORE_API int PCore_FragmentInfoById(HANDLE hDoc, const char *fragment_id,
                                    int *x, int *y, int *w, int *h);

/* Resolve a same-document fragment target by its decoded UTF-8 token. The
 * lookup first uses the literal DOM id, then falls back to a legacy <a
 * name="..."> anchor when no id target exists. Geometry is returned in
 * document CSS px after layout. The caller owns decoding and scrolling; this
 * additive query never exposes the DOM or box tree and returns non-zero for
 * an empty/missing/unlaid-out/unusable target. */
PCORE_API int PCore_FragmentInfoByToken(HANDLE hDoc,
                                       const char *fragment_token,
                                       int *x, int *y, int *w, int *h);

/* Activate a checkbox/radio at a document-space point. The control consumes
 * the click even when disabled or already-selected. Changed controls are
 * synchronised to libdom so later re-layouts retain their state. A union
 * dirty rectangle is returned in document CSS px; its width/height are zero
 * when no pixels changed. Returns 1 when a form control consumed the point. */
PCORE_API int PCore_FormActivateAt(HANDLE hDoc, int x, int y,
                                  int *dirty_x, int *dirty_y,
                                  int *dirty_w, int *dirty_h);

/* Resolve the first, direct <summary> trigger of a laid-out <details>
 * element. Geometry is returned in document CSS px and open receives the
 * current boolean presence of the parent details' `open` attribute. The
 * summary is addressed by its UTF-8 DOM id; the API does not expose libdom
 * nodes and returns non-zero when the id is absent, not a valid trigger, or
 * the trigger has no laid-out box. */
PCORE_API int PCore_DisclosureInfoById(HANDLE hDoc,
        const char *summary_id, int *x, int *y, int *w, int *h,
        int *open);

/* Resolve a trusted point on the first <summary> trigger of a laid-out
 * <details>. Returns 1 when a trigger was hit, 0 otherwise. `open` receives
 * the parent details state when non-NULL. */
PCORE_API int PCore_DisclosureInfoAt(HANDLE hDoc, int x, int y,
        int *summary_x, int *summary_y, int *summary_w, int *summary_h,
        int *open);

/* Toggle the parent details' open attribute for a summary addressed by id or
 * a document-space point. Returns 1 when the summary consumed the request,
 * 0 when no laid-out summary was resolved, and -1 on a DOM mutation error.
 * The mutation is DOM-only: callers must run PCore_StyleDocument and
 * PCore_LayoutDocument before painting or querying the new box tree. */
PCORE_API int PCore_DisclosureToggleById(HANDLE hDoc,
        const char *summary_id, int *open_after);
PCORE_API int PCore_DisclosureToggleAt(HANDLE hDoc, int x, int y,
        int *open_after);

/* Dynamic CSS selector state supplied by an embedder. Focus, active and hover
 * nodes are document-owned references consumed by the normal libcss selector
 * callbacks during the next PCore_StyleDocument[Ex] pass. SetAt resolves the
 * nearest enabled form control, link or label for focus/active, and the
 * nearest element for hover, at document CSS coordinates. Clear removes the
 * requested state. Return 1 when state changed, 0 when it was already equal/
 * no interactive target existed, and -1 on invalid input. */
#define PCORE_INTERACTION_FOCUS  0x01
#define PCORE_INTERACTION_ACTIVE 0x02
#define PCORE_INTERACTION_HOVER  0x04
PCORE_API int PCore_InteractionSetAt(HANDLE hDoc, int x, int y,
                                    unsigned int state_flags);
PCORE_API int PCore_InteractionClear(HANDLE hDoc,
                                    unsigned int state_flags);

/* Read the non-empty UTF-8 id of the current Core focus node. The returned
 * id is copied into caller-owned storage when capacity is positive and the
 * complete byte count (excluding the NUL) is always written to out_bytes.
 * A NULL/zero-capacity buffer is a size probe. Returns 0 when a focused
 * element with an id was found, 1 when there is no focused/id-addressable
 * element, 2 when a supplied buffer is too small, and 1 for invalid or
 * unavailable DOM state. The node is borrowed from the document and no
 * focus or style state is changed. */
PCORE_API int PCore_InteractionFocusElementId(HANDLE hDoc,
        char *out_id, int id_capacity, int *out_bytes);
/* Read the non-empty UTF-8 id of one current interaction-state node. The
 * state_flags argument must contain exactly one of PCORE_INTERACTION_FOCUS,
 * PCORE_INTERACTION_ACTIVE or PCORE_INTERACTION_HOVER. The copy and return
 * contract matches PCore_InteractionFocusElementId: out_bytes is always the
 * complete byte count, a NULL/zero-capacity buffer is a size probe, 0 means
 * the state has an id-addressable element, 1 means no usable state or invalid
 * input, and 2 means a supplied buffer is too small. This read-only query
 * never changes interaction, DOM, style or layout state. */
PCORE_API int PCore_InteractionStateElementId(HANDLE hDoc,
        unsigned int state_flags, char *out_id, int id_capacity,
        int *out_bytes);
/* Resolve one id-addressable, laid-out focus target using the same bounded
 * eligibility rules as PCore_FocusTargetInfo(). The result includes the
 * document-space geometry and focus-target kind, but does not change focus.
 * Returns 0 when the target is eligible and non-zero for an absent,
 * disabled, hidden, stale or otherwise unsupported target. */
PCORE_API int PCore_FocusTargetInfoById(HANDLE hDoc, const char *element_id,
        PCoreFocusTargetInfo *out_info);
/* Set the Core focus node for one id-addressable target. Returns 1 when the
 * focus node changed, 0 when the target is eligible but already focused or
 * unavailable, and -1 for invalid arguments or a DOM/ownership failure.
 * Native HWND focus, focus events and repaint scheduling remain host-owned. */
PCORE_API int PCore_InteractionFocusById(HANDLE hDoc,
        const char *element_id);
/* Set the Core focus node to the target at `index` in the bounded sequential
 * order defined by PCore_FocusTargetInfoEx(..., flags, ...). Does not require
 * a DOM id. Returns 1 when focus changed, 0 when already focused or absent,
 * and -1 on invalid arguments or DOM error. */
PCORE_API int PCore_InteractionFocusTargetEx(HANDLE hDoc,
        unsigned int index, unsigned int flags);
/* Set the Core focus node to the first eligible laid-out element carrying
 * `autofocus`. This is an explicit host request made after layout; it does
 * not switch native HWND focus, dispatch Browser events, reveal scrolling or
 * restyle the document. Returns 1 when the node changed, 0 when there is no
 * eligible target or it was already focused, and -1 for invalid arguments or
 * a DOM/ownership failure. */
PCORE_API int PCore_InteractionFocusAutofocus(HANDLE hDoc);

/* DOM event bridge. Listener callbacks run synchronously on the dispatching
 * thread and return a bitwise combination of PCORE_EVENT_ACTION_* values.
 * Element ids and event types are UTF-8. The opaque listener handle remains
 * owned by the document until explicitly removed or the document is freed.
 * Phase values intentionally match DOM CAPTURING/AT_TARGET/BUBBLING. */
#define PCORE_EVENT_PHASE_CAPTURING 1u
#define PCORE_EVENT_PHASE_TARGET    2u
#define PCORE_EVENT_PHASE_BUBBLING  3u
#define PCORE_EVENT_ACTION_NONE              0x00u
#define PCORE_EVENT_ACTION_PREVENT_DEFAULT   0x01u
#define PCORE_EVENT_ACTION_STOP_PROPAGATION  0x02u
#define PCORE_EVENT_ACTION_STOP_IMMEDIATE    0x04u
typedef struct PCoreKeyEventData {
    const char *key;
    unsigned int key_code;
    unsigned int char_code;
    int repeat;
    int shift;
    int ctrl;
    int alt;
} PCoreKeyEventData;
typedef struct PCoreKeyEventDataEx {
    unsigned int struct_size;
    const char *key;
    unsigned int key_code;
    unsigned int char_code;
    int repeat;
    int shift;
    int ctrl;
    int alt;
    int is_composing;
} PCoreKeyEventDataEx;
typedef struct PCoreInputEventData {
    const char *input_type;
    const char *data;
} PCoreInputEventData;
/* Size-tagged extension for callers that need composition state without
 * changing the ABI of PCoreInputEventData. Set struct_size to sizeof(*data). */
typedef struct PCoreInputEventDataEx {
    unsigned int struct_size;
    const char *input_type;
    const char *data;
    int is_composing;
} PCoreInputEventDataEx;
typedef struct PCoreEventInfo {
    unsigned int phase;
    int bubbles;
    int cancelable;
    int trusted;
    int default_prevented;
    const char *key;
    unsigned int key_code;
    unsigned int char_code;
    int repeat;
    int shift;
    int ctrl;
    int alt;
    const char *input_type;
    const char *data;
    int is_composing;
    /* UTF-8 IDs are borrowed for the synchronous callback only. They are
     * NULL when the DOM event target has no element id. */
    const char *target_id;
    const char *current_target_id;
} PCoreEventInfo;
typedef unsigned int (*PCoreEventListenerFn)(void *pw,
                                             const PCoreEventInfo *event_info);

/* element_id may be a normal ID, PCORE_DOCUMENT_ELEMENT_TOKEN, or
 * PCORE_DOCUMENT_BODY_TOKEN.  PCORE_DOCUMENT_ELEMENT_TOKEN attaches the
 * listener to the document node for bounded delegated events;
 * PCORE_DOCUMENT_BODY_TOKEN attaches to the document's <body> element.
 * event_info target/current_target IDs remain borrowed and NULL for a
 * document node without an element ID. */
PCORE_API HANDLE PCore_EventListenerAdd(HANDLE hDoc,
                                        const char *element_id,
                                        const char *event_type,
                                        int capture,
                                        PCoreEventListenerFn callback,
                                        void *pw);
PCORE_API int PCore_EventListenerRemove(HANDLE hDoc, HANDLE hListener);

/* Dispatch a trusted generic event either to an element id or to the nearest
 * laid-out element at document coordinates. Coordinate dispatch first checks
 * a linked <area> in a mapped image, so its DOM target and normal map/ancestor
 * bubbling path are preserved; otherwise it uses the nearest laid-out
 * element. Return 1 when dispatched, 0 when no target exists and -1 on
 * invalid input/DOM failure. default_allowed is initialised to 1 and becomes
 * 0 only when a cancelable event was canceled. */
PCORE_API int PCore_EventDispatchToId(HANDLE hDoc, const char *element_id,
                                     const char *event_type, int bubbles,
                                     int cancelable, int *default_allowed);
PCORE_API int PCore_EventDispatchAt(HANDLE hDoc, int x, int y,
                                   const char *event_type, int bubbles,
                                   int cancelable, int *default_allowed);
/* Dispatch a trusted click from a laid-out form-control box rather than from
 * the deepest painted descendant.  This is the additive bridge used by a
 * native WM button when its decorative child has no DOM id.  If target_id is
 * non-empty and the control has no author id, the event adapter exposes that
 * bounded, ephemeral token as event.target.id to the synchronous Browser
 * callback.  It is not inserted into the DOM and is invalid after return.
 * Return values match PCore_EventDispatchAt(). */
PCORE_API int PCore_EventDispatchFormControlEx(HANDLE hDoc,
        unsigned int form_index, const char *target_id,
        const char *event_type, int bubbles, int cancelable,
        int *default_allowed);
/* Dispatch one event to the document's current Core focus node. This is the
 * target-preserving companion to PCore_EventDispatchAt() for host focus
 * transactions whose element has no DOM id. The event is dispatched
 * synchronously through the document's listener table; the API does not
 * change focus, native HWND state, layout or scrolling. Returns 1 when a
 * focused node received the event, 0 when no node is focused, and -1 for an
 * invalid event/document. */
PCORE_API int PCore_EventDispatchFocus(HANDLE hDoc, const char *event_type,
                                      int bubbles, int cancelable,
                                      int *default_allowed);
/* Dispatch a trusted keyboard event with host-provided key metadata. The
 * metadata is valid only during synchronous listener callbacks. */
PCORE_API int PCore_EventDispatchKeyToId(HANDLE hDoc,
                                        const char *element_id,
                                        const char *event_type, int bubbles,
                                        int cancelable,
                                        const PCoreKeyEventData *key_data,
                                        int *default_allowed);
PCORE_API int PCore_EventDispatchKeyAt(HANDLE hDoc, int x, int y,
                                      const char *event_type, int bubbles,
                                      int cancelable,
                                      const PCoreKeyEventData *key_data,
                                      int *default_allowed);
PCORE_API int PCore_EventDispatchKeyExToId(HANDLE hDoc,
                                          const char *element_id,
                                          const char *event_type,
                                          int bubbles, int cancelable,
                                          const PCoreKeyEventDataEx *data,
                                          int *default_allowed);
/* Dispatch a trusted extended keyboard event to the select control at
 * select_index. The index follows PCore_SelectInfo's styled document-order
 * enumeration and resolves directly against the live DOM, so this form stays
 * usable while a script listener has invalidated the retained layout. */
PCORE_API int PCore_EventDispatchKeyExToSelectIndex(HANDLE hDoc,
                                                   unsigned int select_index,
                                                   const char *event_type,
                                                   int bubbles, int cancelable,
                                                   const PCoreKeyEventDataEx *data,
                                                   int *default_allowed);
PCORE_API int PCore_EventDispatchKeyExAt(HANDLE hDoc, int x, int y,
                                        const char *event_type,
                                        int bubbles, int cancelable,
                                        const PCoreKeyEventDataEx *data,
                                        int *default_allowed);
/* Dispatch a trusted extended keyboard event to the document's active Core
 * focus node, falling back to document.body, document.documentElement, or the
 * document node itself.  Preserves standard capture/target/bubble propagation
 * through document-level listeners even when no element has focus or an id.
 * event_type must be "keydown" or "keyup".  Returns 1 when dispatched, 0 when
 * no target exists, and -1 on invalid input/DOM failure. */
PCORE_API int PCore_EventDispatchKeyExToDocument(HANDLE hDoc,
                                                 const char *event_type,
                                                 int bubbles, int cancelable,
                                                 const PCoreKeyEventDataEx *data,
                                                 int *default_allowed);
/* Host-provided pointer or contextmenu metadata valid only during the
 * synchronous event listener callback.  client_x/client_y are viewport CSS
 * pixels; button follows W3C MouseEvent/PointerEvent conventions (0=primary,
 * 1=aux, 2=secondary, -1=no button change during move). */
typedef struct PCorePointerEventData {
    unsigned long struct_size;
    int client_x;
    int client_y;
    int button;
    unsigned int buttons;
    int pointer_id;
    const char *pointer_type;
    int shift;
    int ctrl;
    int alt;
} PCorePointerEventData;
/* Query pointer metadata active during the current synchronous event
 * callback on hDoc.  Caller sets out_data->struct_size = sizeof(*out_data).
 * Returns 1 when active, 0 when the current event has no pointer metadata,
 * and -1 on invalid arguments. */
PCORE_API int PCore_EventGetCurrentPointerData(HANDLE hDoc,
                                               PCorePointerEventData *out_data);
/* Dispatch a trusted pointer or contextmenu event at document coordinates
 * (x, y).  event_type must be one of "pointerdown", "pointermove",
 * "pointerup", "pointercancel", or "contextmenu".  Hits the nearest
 * laid-out element or falls back to body/documentElement/document when
 * off-box.  Returns 1 when dispatched, 0 when no target exists, and -1 on
 * invalid input/DOM failure. */
PCORE_API int PCore_EventDispatchPointerAt(HANDLE hDoc, int x, int y,
                                           const char *event_type,
                                           int bubbles, int cancelable,
                                           const PCorePointerEventData *data,
                                           int *default_allowed);
/* Dispatch a trusted beforeinput-style event with host-provided input
 * metadata. The metadata is valid only during synchronous listener callbacks. */
PCORE_API int PCore_EventDispatchInputToId(HANDLE hDoc,
                                          const char *element_id,
                                          const char *event_type, int bubbles,
                                          int cancelable,
                                          const PCoreInputEventData *input_data,
                                          int *default_allowed);
PCORE_API int PCore_EventDispatchInputAt(HANDLE hDoc, int x, int y,
                                        const char *event_type, int bubbles,
                                        int cancelable,
                                        const PCoreInputEventData *input_data,
                                        int *default_allowed);
/* Extended input dispatch. Old callers keep using the ABI-stable functions
 * above and observe is_composing == 0 in listener callbacks. */
PCORE_API int PCore_EventDispatchInputExToId(HANDLE hDoc,
                                            const char *element_id,
                                            const char *event_type,
                                            int bubbles, int cancelable,
                                            const PCoreInputEventDataEx *data,
                                            int *default_allowed);
PCORE_API int PCore_EventDispatchInputExAt(HANDLE hDoc, int x, int y,
                                          const char *event_type,
                                          int bubbles, int cancelable,
                                          const PCoreInputEventDataEx *data,
                                          int *default_allowed);

/* Resolve a click on an explicit for=id or wrapping <label> to its visible
 * form gadget. The target point and kind use the same document coordinates
 * and kind values as PCore_FormControlInfo. Returns 1 for a resolved label.
 * The embedder performs the target's normal activation/focus action. */
PCORE_API int PCore_LabelTargetAt(HANDLE hDoc, int x, int y,
                                 int *target_x, int *target_y,
                                 int *target_kind);

typedef struct PCoreFormSubmissionInfo {
    int method;
    int action_bytes;
    int body_bytes;
} PCoreFormSubmissionInfo;

#define PCORE_FORM_METHOD_GET        1
#define PCORE_FORM_METHOD_POST       2
#define PCORE_FORM_METHOD_MULTIPART  3
#define PCORE_FORM_METHOD_DIALOG     4

typedef struct PCoreDialogFormSubmissionInfo {
    unsigned long size;
    int dialog_id_bytes;
    int return_value_bytes;
} PCoreDialogFormSubmissionInfo;

/* Constraint-validation result for one form submission target. The first
 * invalid control uses PCore_FormControlInfo kind values and absolute
 * document CSS-px geometry so a platform host can reveal and focus it. */
#define PCORE_VALIDITY_VALUE_MISSING 0x0001u
#define PCORE_VALIDITY_TOO_LONG     0x0002u
#define PCORE_VALIDITY_TOO_SHORT    0x0004u
#define PCORE_VALIDITY_PATTERN_MISMATCH 0x0008u
#define PCORE_VALIDITY_BAD_INPUT    0x0010u
#define PCORE_VALIDITY_RANGE_UNDERFLOW 0x0020u
#define PCORE_VALIDITY_RANGE_OVERFLOW 0x0040u
#define PCORE_VALIDITY_STEP_MISMATCH 0x0080u
#define PCORE_VALIDITY_TYPE_MISMATCH 0x0100u
#define PCORE_VALIDITY_CUSTOM_ERROR 0x0200u
typedef struct PCoreFormValidationInfo {
    int valid;
    int invalid_count;
    int first_control_kind;
    int first_x;
    int first_y;
    int first_width;
    int first_height;
    unsigned int first_flags;
} PCoreFormValidationInfo;

/* Constraint-validation state for one DOM form control addressed by its
 * UTF-8 id. Unlike PCoreFormValidationInfo, this is a control-local query:
 * it does not apply a form's novalidate or submitter formnovalidate bypass.
 * Non-validation candidates (for example disabled, readonly, hidden or
 * button controls) return valid=1, will_validate=0 and flags=0. */
typedef struct PCoreFormControlValidationInfo {
    int valid;
    int will_validate;
    int kind;
    unsigned int flags;
} PCoreFormControlValidationInfo;

/* Query the current constraint state of the element named by element_id.
 * The DOM value/attributes are read directly, so this works before layout as
 * well as after it. Returns 0 for an existing element (including a
 * non-validation candidate) and non-zero when the id is absent or the DOM
 * cannot be inspected. The flags use the PCORE_VALIDITY_* bits above. */
PCORE_API int PCore_FormControlValidationById(HANDLE hDoc,
        const char *element_id, PCoreFormControlValidationInfo *out_info);

/* Query the aggregate constraint state of the form named by form_id. This
 * is a DOM-only check and works before layout as well as after it. Controls
 * use the shared owner rule: a supported control with form="id" belongs to
 * that document form even when it is outside the form subtree; an empty or
 * invalid target has no owner and does not fall back to an ancestor. The
 * form's novalidate attribute is intentionally ignored, matching the query
 * semantics of HTMLFormElement.checkValidity(); controls that do not
 * participate in constraint validation are skipped. The first invalid
 * control kind/flags and invalid_count are reported, but geometry fields are
 * zero because this API does not require a render tree. Returns 0 when the
 * id names a form and the collection was inspected, and non-zero when the id
 * is absent, names another element, or the DOM cannot be inspected. It does
 * not dispatch invalid events, submit the form, or reveal native validation
 * UI. */
PCORE_API int PCore_FormValidationById(HANDLE hDoc, const char *form_id,
        PCoreFormValidationInfo *out_info);

/* Validate the form named by form_id for a script requestSubmit() call. A
 * non-empty submitter_id must name an enabled submit button owned by that
 * form; NULL or an empty string means that no explicit submitter was supplied.
 * The submitter's formnovalidate and the form's novalidate are honored, unlike
 * PCore_FormValidationById, which intentionally reports the raw checkValidity
 * state. This is a DOM-only query and may run before layout; geometry is zero.
 * Returns 0 when the form/optional submitter were resolved and validation was
 * inspected, and non-zero for an absent/non-form id, invalid submitter or DOM
 * failure. It does not dispatch events or submit the form. */
PCORE_API int PCore_FormValidationSubmitById(HANDLE hDoc,
        const char *form_id, const char *submitter_id,
        PCoreFormValidationInfo *out_info);

/* Query and report the aggregate constraint state of the form named by
 * form_id. This uses the same DOM-only candidate rules as
 * PCore_FormValidationById, then dispatches a trusted, non-bubbling,
 * cancelable "invalid" event to each invalid control that has a non-empty
 * DOM id. The boolean result is not affected by preventDefault(): the form
 * remains invalid until its controls become valid. No native validation UI,
 * focus/scroll, submission or localized message is produced. Returns 0 when
 * the form was inspected and non-zero for an absent/non-form id or a DOM or
 * allocation failure. Geometry fields remain zero. */
PCORE_API int PCore_FormReportValidityById(HANDLE hDoc, const char *form_id,
        PCoreFormValidationInfo *out_info);

/* Set or clear an application-owned custom validity message on the form
 * control named by element_id. The message is UTF-8 and copied by the DLL;
 * NULL or an empty string clears the custom error. The current control
 * candidates (including text/password, number/range/date/time families,
 * textarea, select, checkbox/radio and file) are supported; hidden and
 * button controls are rejected. This mutates validation state only and does
 * not dispatch an invalid event or repaint a native control. Returns 0 on
 * success and non-zero when the id/control cannot be resolved or allocation
 * fails. */
PCORE_API int PCore_FormSetCustomValidityById(HANDLE hDoc,
        const char *element_id, const char *message);

/* Read the application-owned custom validity message for element_id. The
 * complete UTF-8 byte length is returned even when message is NULL, capacity
 * is zero, or the buffer is too small; a positive capacity always receives a
 * NUL-terminated safe truncation. Returns -1 when the id/control cannot be
 * resolved or the length cannot be represented. */
PCORE_API int PCore_FormGetCustomValidityById(HANDLE hDoc,
        const char *element_id, char *message, unsigned int capacity);

/* Read the current deterministic validation message for element_id. A
 * non-empty application-owned custom validity message takes precedence;
 * otherwise the supported validity flags map to fixed English fallback
 * strings. Valid or non-validation elements return an empty string. The
 * complete UTF-8 byte length is returned even when message is NULL, capacity
 * is zero, or the buffer is too small; a positive capacity always receives a
 * NUL-terminated safe truncation. This is deliberately not localized and
 * does not display native validation UI. Returns -1 when the id cannot be
 * resolved or the message length cannot be represented. */
PCORE_API int PCore_FormGetValidationMessageById(HANDLE hDoc,
        const char *element_id, char *message, unsigned int capacity);

/* Validate the form targeted by an explicit submit control or by Enter in an
 * enumerated single-line text/password control. The current implementation
 * covers required, pattern and length constraints for text/password/textarea/file,
 * plus malformed, minimum/maximum and step constraints for input type=number,
 * and type-mismatch constraints for input type=email (including multiple lists),
 * plus a conservative scheme/relative/network-path type-mismatch check for
 * input type=url; this is not a complete URL Standard parser,
 * and input type=range applies the default 0..100 range and midpoint value
 * when min/max/value are absent; the midpoint is exposed through the text
 * control bridge as well as successful-control submission;
 * input type=date uses a bounded YYYY-MM-DD calendar parser for type/min/max/
 * step checks; a valid value supplies the step base when min is absent. This
 * is not a native date picker or the complete date-time specification.
 * input type=time uses bounded HH:MM/seconds/fraction syntax for type/min/max/
 * step checks; a valid value supplies the step base when min is absent. This
 * is not a native time picker or the complete time specification.
 * input type=month uses bounded YYYY-MM syntax for type/min/max/step checks;
 * a valid value supplies the step base when min is absent.
 * input type=week uses bounded ISO YYYY-Www syntax for type/min/max/step checks;
 * a valid value supplies the step base when min is absent.
 * input type=datetime-local composes the bounded date/time parsers for
 * type/min/max/step checks; a valid value supplies the step base when min is
 * absent; no picker is owned by this DLL.
 * input type=color uses bounded #RRGGBB syntax for type checks; no picker is
 * owned by this DLL.
 * application-owned custom validity on text/password/textarea controls, plus checkbox,
 * radio groups and select controls, including disabled/read-only
 * and no-validate bypasses. Unsupported or malformed constraint attributes
 * are ignored conservatively; pattern support is the documented ASCII subset
 * in pcore_pattern.c.
 * Returns 1 when a target form was checked and 0 when no qualifying target
 * exists or the DOM could not be inspected. */
PCORE_API int PCore_FormValidationAt(HANDLE hDoc, int x, int y,
                                    PCoreFormValidationInfo *out_info);
PCORE_API int PCore_FormValidationForTextInput(HANDLE hDoc,
                                    unsigned int text_index,
                                    PCoreFormValidationInfo *out_info);

/* Set or clear an application-owned custom validity message on an EDIT or
 * password control selected by text-input order. The message is UTF-8 and is
 * copied by the DLL; NULL or an empty string clears the custom error. Returns
 * 0 on success and -1 when the document/control cannot be resolved or memory
 * allocation fails. */
PCORE_API int PCore_FormSetCustomValidityForTextInput(HANDLE hDoc,
                                    unsigned int text_index,
                                    const char *message);

/* Set or clear an application-owned custom validity message on a textarea
 * selected by the same text-control order used by PCore_TextInputSetValue.
 * The message is UTF-8 and copied by the DLL; NULL or an empty string clears
 * the custom error. Returns 0 on success and -1 when the document/control
 * cannot be resolved or memory allocation fails. */
PCORE_API int PCore_FormSetCustomValidityForTextarea(HANDLE hDoc,
                                    unsigned int textarea_index,
                                    const char *message);

/* Read an application-owned custom validity message from an EDIT or
 * password control. The UTF-8 message is copied into message when capacity
 * is positive and NUL-terminated; truncation leaves room for the terminator.
 * Returns the complete message byte length (excluding NUL), or -1 when the
 * document/control cannot be resolved or the length cannot be represented. */
PCORE_API int PCore_FormGetCustomValidityForTextInput(HANDLE hDoc,
                                    unsigned int text_index,
                                    char *message, unsigned int capacity);

/* Read an application-owned custom validity message from a textarea using
 * the same indexing as PCore_FormSetCustomValidityForTextarea. The UTF-8
 * message is copied and truncated safely as above; the return value is the
 * complete message byte length, or -1 on resolution/length failure. */
PCORE_API int PCore_FormGetCustomValidityForTextarea(HANDLE hDoc,
                                    unsigned int textarea_index,
                                    char *message, unsigned int capacity);

/* Resolve the successful-control submission for a submit button at a
 * document-space point. URL-encoded GET/POST submissions copy their action
 * and body into the supplied UTF-8 buffers; a multipart/form-data POST is
 * reported as status 3 so the caller can obtain its opaque snapshot through
 * PCore_MultipartSubmissionAt. The selected form and controls use the shared
 * owner rule: form="id" can associate controls outside the form subtree,
 * while an empty or invalid target contributes no control. method uses the
 * PCORE_FORM_METHOD_* constants. action/body are NUL-terminated when their
 * capacities are positive.
 *
 * Return values:
 *   0: no button at the point
 *   1: submission is complete
 *   2: a disabled/reset/ordinary button consumed the point
 *   3: form selects multipart/file submission; use
 *      PCore_MultipartSubmissionAt
 *   4: DOM/allocation/output-buffer failure
 *   5: constraint validation blocked submission
 *   6: effective method is dialog; use PCore_FormDialogSubmissionAt
 *
 * The successful-control policy follows NetSurf form.c: disabled or unnamed
 * controls and unchecked checkbox/radio inputs are skipped, selected options
 * produce one pair each, and only the activated submit button is included. */
PCORE_API int PCore_FormSubmissionAt(HANDLE hDoc, int x, int y,
                                    PCoreFormSubmissionInfo *out_info,
                                    char *action, int action_capacity,
                                    char *body, int body_capacity);

/* Build a submission for the form owning one enumerated single-line text or
 * password control, as when that native EDIT receives Enter. NetSurf's policy
 * is followed: the first enabled submit control is successful when no button
 * was explicitly clicked. A textarea never triggers implicit submission.
 * Return values and output-buffer rules match PCore_FormSubmissionAt; status 3
 * selects multipart/file submission and pairs with
 * PCore_MultipartSubmissionForTextInput. */
PCORE_API int PCore_FormSubmissionForTextInput(HANDLE hDoc,
                                    unsigned int text_index,
                                    PCoreFormSubmissionInfo *out_info,
                                    char *action, int action_capacity,
                                    char *body, int body_capacity);

/* Resolve the submission for a form addressed by form_id, as used by script
 * requestSubmit(). URL-encoded forms copy action/body to the supplied UTF-8
 * buffers; multipart forms return status 3 and must be captured with
 * PCore_MultipartSubmissionById. NULL or an empty submitter_id omits a submit
 * button; otherwise the id must name an enabled submit button owned by the
 * form. The return values and output-buffer rules match
 * PCore_FormSubmissionAt. A zero result means the form or optional submitter
 * could not be resolved. This is a Core default-action primitive: it does not
 * dispatch submit events or start navigation, and the embedder owns those
 * steps. */
PCORE_API int PCore_FormSubmissionById(HANDLE hDoc, const char *form_id,
                                     const char *submitter_id,
                                     PCoreFormSubmissionInfo *out_info,
                                     char *action, int action_capacity,
                                     char *body, int body_capacity);

/* Build the direct HTMLFormElement.submit() default action for form_id. This
 * intentionally skips constraint validation, submitter selection and submit
 * event dispatch; no submit button is included in the successful-control set.
 * The return values and output-buffer rules match PCore_FormSubmissionAt; a
 * status 3 result selects multipart/file submission and pairs with
 * PCore_MultipartSubmissionNoValidationById. A zero result means that the
 * form cannot be resolved or the DOM/output data cannot be built. The caller
 * owns navigation and any surrounding event or lifecycle policy. */
PCORE_API int PCore_FormSubmissionNoValidationById(HANDLE hDoc,
                                     const char *form_id,
                                     PCoreFormSubmissionInfo *out_info,
                                     char *action, int action_capacity,
                                     char *body, int body_capacity);

/* Resolve the default action of a method="dialog" form submission without
 * exposing DOM nodes. The explicit form addresses a laid-out submit button
 * by document-space point; the implicit form uses the first enabled submit
 * button owned by one enumerated single-line text/password control. A
 * successful result returns the nearest ancestor dialog's non-empty UTF-8 id
 * and the submitter's optional value. Both byte counts exclude NUL and are
 * reported on a size probe; capacities must include the complete string and
 * terminator. The form is constraint-validated before any result is exposed.
 *
 * Return values:
 *   0: no matching submit target, or its effective method is not dialog
 *   1: dialog id and return value are complete
 *   2: method=dialog consumed submission, but no addressable ancestor dialog
 *   4: DOM/output-buffer failure
 *   5: constraint validation blocked submission
 *
 * This query does not dispatch submit/close events or mutate `open`; the
 * Browser session owns that lifecycle after the host accepts the submit
 * event. A dialog without an id is deliberately unaddressable by the current
 * bounded Browser DOM bridge and therefore returns 2 without navigation. */
PCORE_API int PCore_FormDialogSubmissionAt(HANDLE hDoc, int x, int y,
                                    PCoreDialogFormSubmissionInfo *out_info,
                                    char *dialog_id, int dialog_id_capacity,
                                    char *return_value,
                                    int return_value_capacity);
PCORE_API int PCore_FormDialogSubmissionForTextInput(HANDLE hDoc,
                                    unsigned int text_index,
                                    PCoreDialogFormSubmissionInfo *out_info,
                                    char *dialog_id, int dialog_id_capacity,
                                    char *return_value,
                                    int return_value_capacity);
/* Resolve a method="dialog" submission by form/submitter id. The optional
 * submitter rule and return values match PCore_FormDialogSubmissionAt; this
 * query only returns the dialog id/value and never dispatches events or
 * mutates the dialog's open state. A zero result means no form/submitter or a
 * non-dialog method. */
PCORE_API int PCore_FormDialogSubmissionById(HANDLE hDoc,
                                     const char *form_id,
                                     const char *submitter_id,
                                     PCoreDialogFormSubmissionInfo *out_info,
                                     char *dialog_id, int dialog_id_capacity,
                                     char *return_value,
                                     int return_value_capacity);

/* Resolve the direct HTMLFormElement.submit() default action for a
 * method="dialog" form. Constraint validation, submitter selection and submit
 * event dispatch are skipped; the returned value is therefore empty because
 * no submit button is activated. The query never mutates the dialog or
 * dispatches events. */
PCORE_API int PCore_FormDialogSubmissionNoValidationById(HANDLE hDoc,
                                     const char *form_id,
                                     PCoreDialogFormSubmissionInfo *out_info,
                                     char *dialog_id, int dialog_id_capacity,
                                     char *return_value,
                                     int return_value_capacity);

typedef struct PCoreMultipartSubmissionInfo {
    int action_bytes;
    unsigned int part_count;
} PCoreMultipartSubmissionInfo;

typedef struct PCoreMultipartPartInfo {
    int kind;
    int name_bytes;
    int value_bytes;
    int path_bytes;
} PCoreMultipartPartInfo;

/* Multipart wire encoding is product-owned, while the embedder owns file
 * I/O. The read callback must return a newly allocated byte buffer for one
 * file path; free_file releases that buffer after the encoder has copied it.
 * Both callbacks run synchronously and are never retained by the DLL. */
typedef int (*PCoreMultipartFileReadFn)(void *pw, const char *path,
                                        char **out_data, int *out_len);
typedef void (*PCoreMultipartFileFreeFn)(void *pw, char *data);
typedef struct PCoreMultipartEncodeInfo {
    int body_bytes;
    int content_type_bytes;
} PCoreMultipartEncodeInfo;

#define PCORE_MULTIPART_BODY_MAX_BYTES (1 * 1024 * 1024)
#define PCORE_MULTIPART_PART_MAX       64u

/* Capture the successful-control set of a multipart/form-data POST without
 * exposing NetSurf's fetch_multipart_data ABI. kind is 1 for a normal value
 * and 2 for a file; file `value` is the submitted filename while `path` is
 * the local file to read. The snapshot owns copied strings and remains valid
 * until PCore_FreeMultipartSubmission.
 *
 * The At variant accepts an enabled submit button. The ForTextInput variant
 * performs NetSurf's first-submit implicit selection for a single-line native
 * EDIT. NULL means no qualifying multipart form or an allocation/DOM error. */
PCORE_API HANDLE PCore_MultipartSubmissionAt(HANDLE hDoc, int x, int y);
PCORE_API HANDLE PCore_MultipartSubmissionForTextInput(HANDLE hDoc,
                                                       unsigned int text_index);
/* Capture a multipart submission by form/submitter id. The optional
 * submitter rule matches PCore_FormSubmissionById. The returned opaque handle
 * is owned by the caller until PCore_FreeMultipartSubmission; no event or
 * navigation is performed. */
PCORE_API HANDLE PCore_MultipartSubmissionById(HANDLE hDoc,
                                               const char *form_id,
                                               const char *submitter_id);
/* Capture a direct HTMLFormElement.submit() multipart action. Constraint
 * validation and submitter selection are skipped, so no submit button part is
 * emitted. The caller owns the returned snapshot until
 * PCore_FreeMultipartSubmission. */
PCORE_API HANDLE PCore_MultipartSubmissionNoValidationById(HANDLE hDoc,
                                               const char *form_id);
PCORE_API int PCore_MultipartSubmissionInfo(HANDLE hSubmission,
                                    PCoreMultipartSubmissionInfo *out_info,
                                    char *action, int action_capacity);
PCORE_API int PCore_MultipartPartInfo(HANDLE hSubmission,
                                    unsigned int part_index,
                                    PCoreMultipartPartInfo *out_info,
                                    char *name, int name_capacity,
                                    char *value, int value_capacity,
                                    char *path, int path_capacity);
/* Encode a captured multipart submission into one bounded binary body and a
 * complete `Content-Type: multipart/form-data; boundary=...` header. A NULL
 * output buffer or zero capacity performs a size probe; out_info is filled on
 * both a probe and a successful copy. body_capacity is a byte capacity and
 * content_type_capacity includes the terminating NUL. Return 1 when both
 * outputs were copied, 2 when a probe or supplied capacity is insufficient,
 * and 0 for invalid input, callback failure, overflow or allocation failure.
 * No output is partially written when the return value is 2. File parts
 * require both callbacks; empty file paths do not invoke them. The body is
 * capped by PCORE_MULTIPART_BODY_MAX_BYTES. */
PCORE_API int PCore_MultipartSubmissionEncode(HANDLE hSubmission,
        PCoreMultipartFileReadFn read_file,
        PCoreMultipartFileFreeFn free_file, void *pw,
        PCoreMultipartEncodeInfo *out_info,
        void *body, int body_capacity,
        char *content_type, int content_type_capacity);
PCORE_API void PCore_FreeMultipartSubmission(HANDLE hSubmission);

/* Capture the detached successful-control snapshot used by the browser
 * FormData(form[, submitter]) bridge. Unlike the multipart submission APIs
 * above this query does not inspect method/enctype, perform constraint
 * validation, dispatch events or navigate. An optional non-empty submitter id
 * must name an enabled submit control owned by the form; it is included in
 * document order. Controls use the shared ancestor/explicit form="id" owner
 * rule. The returned handle is opaque and caller-owned until
 * PCore_FreeFormData. File entries have kind 2 and expose their submitted
 * filename as value; PCore_FormDataEntryInfo does not return the local picker
 * path, while PCore_FormDataEncode may borrow it for the synchronous file
 * callback. */
typedef struct PCoreFormDataInfo {
    unsigned int entry_count;
} PCoreFormDataInfo;

typedef struct PCoreFormDataEntryInfo {
    int kind;
    int name_bytes;
    int value_bytes;
} PCoreFormDataEntryInfo;

PCORE_API HANDLE PCore_FormDataById(HANDLE hDoc, const char *form_id);
PCORE_API HANDLE PCore_FormDataByIdEx(HANDLE hDoc, const char *form_id,
        const char *submitter_id);
PCORE_API int PCore_FormDataInfo(HANDLE hFormData,
        PCoreFormDataInfo *out_info);
PCORE_API int PCore_FormDataEntryInfo(HANDLE hFormData,
        unsigned int entry_index, PCoreFormDataEntryInfo *out_info,
        char *name, int name_capacity,
        char *value, int value_capacity);
/* Encode a FormData(form[, submitter]) snapshot as a bounded binary
 * multipart/form-data body. This is independent of the source form's
 * method/enctype and is intended for applications that construct a
 * FormData request themselves. The snapshot must still be alive; ownership
 * and return values match PCore_MultipartSubmissionEncode(). File entries
 * require both synchronous callbacks, and the callback receives Core's
 * private picker path only for the duration of the call. Core does not
 * perform file I/O, retain callbacks or send a request. */
PCORE_API int PCore_FormDataEncode(HANDLE hFormData,
        PCoreMultipartFileReadFn read_file,
        PCoreMultipartFileFreeFn free_file, void *pw,
        PCoreMultipartEncodeInfo *out_info,
        void *body, int body_capacity,
        char *content_type, int content_type_capacity);
PCORE_API void PCore_FreeFormData(HANDLE hFormData);

/* Perform the state portion of the default action for a reset button at a
 * document-space point. The reset button's form owner uses the same
 * ancestor/explicit form="id" rule as validation and submission. Initial
 * values/checks/selections saved by libdom are
 * restored in the DOM; the embedder dispatches any cancelable reset event
 * before calling this state-only helper. The embedder must re-layout afterward
 * so NetSurf gadgets and native controls are rebuilt from that state. Returns
 * 0 when no reset button was hit, 1 on reset, 2 when a disabled/unowned reset
 * consumed the point, and 3 on a DOM failure. */
PCORE_API int PCore_FormResetAt(HANDLE hDoc, int x, int y);

/* Perform the state portion of the default reset action for the form named
 * by form_id. The same ancestor/explicit form="id" owner rule used by the
 * other form APIs is applied across the whole document, so controls outside
 * the form subtree are restored in document order as well. This is a
 * state-only primitive: an embedder that exposes a script or UI reset action
 * must dispatch its cancelable reset event before calling this function and
 * must re-layout afterward. Returns 0 when the form was found and every
 * owned control was restored; returns non-zero for an absent/non-form id or a
 * DOM/allocation failure. */
PCORE_API int PCore_FormResetById(HANDLE hDoc, const char *form_id);

/* Forward pointer input to a nested CSS overflow scrollbar. Coordinates use
 * the same document-space convention as PCore_LinkAt. DOWN performs arrow or
 * page steps, MOVE drags a scrollbar thumb, and UP ends the drag. Returns 1
 * when an overflow scrollbar consumed the event. */
#define PCORE_POINTER_DOWN 1
#define PCORE_POINTER_MOVE 2
#define PCORE_POINTER_UP   3
PCORE_API int PCore_OverflowPointer(HANDLE hDoc, int action, int x, int y);

/* Return the document-space viewport that must be repainted after the most
 * recent overflow-scrollbar pointer event. This includes the scrolled content
 * and its retained scrollbar, but excludes unrelated page content. */
PCORE_API int PCore_OverflowDirtyRect(HANDLE hDoc,
        int *x, int *y, int *w, int *h);
/* Return the id and current CSS-pixel offsets of the element whose retained
 * overflow scrollbar most recently consumed PCore_OverflowPointer(). The
 * id is copied using the usual probe/truncation contract (element_bytes
 * excludes the trailing NUL). A return of 2 means that no id-addressable
 * scrollbar target is pending; 1 is invalid input or a document failure. */
PCORE_API int PCore_OverflowScrollSnapshot(HANDLE hDoc, char *element_id,
        int element_capacity, int *element_bytes, int *scroll_x,
        int *scroll_y);

/* --- Bounded HTML5 <audio> / <video> element layout & geometry query -- */

#define PCORE_MEDIA_ELEMENT_VERSION   1U
#define PCORE_MEDIA_ELEMENT_MAX       8U
#define PCORE_MEDIA_KIND_AUDIO        1
#define PCORE_MEDIA_KIND_VIDEO        2
#define PCORE_MEDIA_FLAG_CONTROLS     0x00000001UL
#define PCORE_MEDIA_FLAG_AUTOPLAY     0x00000002UL
#define PCORE_MEDIA_FLAG_LOOP         0x00000004UL
#define PCORE_MEDIA_FLAG_MUTED        0x00000008UL
#define PCORE_MEDIA_FLAG_PRELOAD_NONE 0x00000010UL

typedef struct PCoreMediaElementInfo {
    unsigned int size;
    unsigned int version;
    int kind;              /* PCORE_MEDIA_KIND_AUDIO or _VIDEO */
    unsigned long flags;   /* PCORE_MEDIA_FLAG_* */
    int x;                 /* Document-space px (0 when display:none) */
    int y;
    int w;
    int h;
    char id[128];          /* UTF-8 DOM id attribute, empty if absent */
    char src[2048];        /* Direct src attribute or first child <source src> */
    char mime_type[128];   /* <source type> when selected from <source> */
    char poster[2048];     /* <video poster> attribute */
} PCoreMediaElementInfo;

/* Enumerate up to PCORE_MEDIA_ELEMENT_MAX <audio>/<video> elements in document
 * order. Does not perform decoding, networking, or create native windows. */
PCORE_API unsigned int PCore_MediaElementCount(HANDLE hDoc);
PCORE_API int PCore_MediaElementInfo(HANDLE hDoc, unsigned int index,
        PCoreMediaElementInfo *out_info);
PCORE_API int PCore_MediaElementInfoById(HANDLE hDoc, const char *element_id,
        PCoreMediaElementInfo *out_info);

/* --- NetSurf layout/redraw port (milestone H) ----------------------- */

/* M1 self-test for the GDI-backed NetSurf plotter table: draws a bordered box,
 * a line and a line of text into `hdc` by driving the plotter directly (no
 * layout engine involved). Lets the plotter + colour/pen/font handling be
 * device-verified before redraw.c is ported in. */
PCORE_API void PCore_PlotTest(HDC hdc);

/* M5e self-test: render a built-in page with NetSurf's real layout + redraw
 * into `hdc` over a cw x ch client area - the first page drawn end-to-end by
 * the ported NetSurf engine (rebuilt each call; drive it from WM_PAINT). */
PCORE_API void PCore_NsRenderTest(HDC hdc, int cw, int ch);

/* M3 self-test: build a NetSurf box tree from a small styled document and
 * report box counts by type into `out` (ASCII). Verifies the slim DOM->box
 * builder + talloc shim before layout.c is ported. */
PCORE_API void PCore_BoxTreeTest(char *out, int cap);

/* M4 self-test: build a box tree and run NetSurf's real layout_document on it,
 * reporting root + first-text-box geometry. Verifies the ported layout.c. */
PCORE_API void PCore_LayoutBoxTest(char *out, int cap);

/* M2 self-test for the GDI font-measurement table: measures a known string and
 * computes a word-wrap split point, writing a numeric summary into `out`
 * (ASCII, NUL-terminated, <= cap). Lets the measure/split path be sanity-
 * checked offline before layout.c (which depends on it) is ported. */
PCORE_API void PCore_FontTest(char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_CORE_H */
