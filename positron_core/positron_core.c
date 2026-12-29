/*
 * positron_core.c - implementation of the Positron rendering core DLL.
 *
 * Wraps the ported NetSurf engine behind opaque HANDLEs:
 *   PCore_ParseHTML -> dom_hubbub binding (hubbub -> libdom DOM tree)
 *   PCore_ParseCSS  -> libcss stylesheet parser
 *
 * The four NetSurf static libs are linked into this DLL by the project
 * (positron_hubbub / positron_netsurf / positron_libcss / positron_libdom);
 * the CRT shims the engine needs (bsearch/abort/strdup/strncasecmp/snprintf/
 * time) come from positron_netsurf.lib. Only the PCore_* functions below are
 * exported - every NetSurf symbol stays internal to the DLL.
 *
 * The parse logic here is the same end-to-end sequence proven on real ARM
 * hardware by test_host's TEST 7 / 7b, minus the MessageBox reporting.
 *
 * C89 only.
 */

#include <windows.h>
#include <limits.h>   /* ULONG_MAX */
#include <stdio.h>    /* _snprintf */
#include <stdlib.h>   /* malloc / free */
#include <string.h>    /* strlen */

#include <libcss/libcss.h>
#include <libwapcaplet/libwapcaplet.h>

/* dom_hubbub binding (HTML -> libdom DOM). Included by relative path: the
 * binding header has no clean public name, and its sibling "errors.h"
 * resolves via the header's own directory. Pulls <dom/dom.h> too. */
#include "../netsurf-all-3.11/libdom/bindings/hubbub/parser.h"

#include "positron_core.h"
#include "pcore_internal.h"
#include "pcore_css_values.h"
#include "pcore_css_cache.h"

/* ------------------------------------------------------------------ */
/* DllMain                                                            */
/* ------------------------------------------------------------------ */

static HMODULE g_core_module = NULL;
static int g_core_init_refs = 0;

BOOL WINAPI DllMain(HANDLE hModule, DWORD reason, LPVOID lpReserved)
{
    (void) lpReserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_core_module = (HMODULE) hModule;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

PCORE_API int PCore_Init(void)
{
    int rc;

    rc = pcore_font_initialize(g_core_module);
    if (rc == 0) {
        g_core_init_refs++;
    }
    return rc;
}

PCORE_API void PCore_Shutdown(void)
{
    if (g_core_init_refs <= 0) {
        return;
    }
    g_core_init_refs--;
    if (g_core_init_refs == 0) {
        pcore_image_shared_shutdown();
        pcore_select_shutdown();
    }
    pcore_font_shutdown();
}

PCORE_API void PCore_TrimCaches(void)
{
    pcore_css_cache_shutdown();
}

PCORE_API void PCore_FontFallbackStatus(int *symbols_loaded,
        int *emoji_loaded)
{
    pcore_font_status(symbols_loaded, emoji_loaded);
}

PCORE_API int PCore_BundledFontSupports(unsigned long codepoint)
{
    return pcore_font_supports(codepoint);
}

/* ------------------------------------------------------------------ */
/* HTML -> DOM                                                         */
/* ------------------------------------------------------------------ */

/* Swallow libdom/hubbub diagnostics (no stdout on WinCE anyway). */
static void pcore_dom_msg(uint32_t severity, void *ctx, const char *msg, ...)
{
    (void) severity;
    (void) ctx;
    (void) msg;
}

PCORE_API HANDLE PCore_ParseHTML(const char *html, unsigned int len)
{
    dom_hubbub_parser_params params;
    dom_hubbub_parser       *parser = NULL;
    dom_document            *doc = NULL;
    dom_hubbub_error         derr;

    if (html == NULL) {
        return NULL;
    }
    if (len == 0) {
        len = (unsigned int) strlen(html);
    }

    memset(&params, 0, sizeof(params));
    params.enc           = "UTF-8";
    params.fix_enc       = true;
    params.enable_script = false;
    params.script        = NULL;
    params.msg           = pcore_dom_msg;
    params.ctx           = NULL;
    params.daf           = NULL;

    derr = dom_hubbub_parser_create(&params, &parser, &doc);
    if (derr != DOM_HUBBUB_OK || parser == NULL || doc == NULL) {
        if (parser != NULL) {
            dom_hubbub_parser_destroy(parser);
        }
        return NULL;
    }

    derr = dom_hubbub_parser_parse_chunk(parser, (const uint8_t *) html, len);
    if (derr != DOM_HUBBUB_OK) {
        dom_hubbub_parser_destroy(parser);
        dom_node_unref((dom_node *) doc);
        return NULL;
    }

    derr = dom_hubbub_parser_completed(parser);
    if (derr != DOM_HUBBUB_OK) {
        dom_hubbub_parser_destroy(parser);
        dom_node_unref((dom_node *) doc);
        return NULL;
    }

    /* Parser finished; the document is now owned by the caller. */
    dom_hubbub_parser_destroy(parser);
    return (HANDLE) doc;
}

PCORE_API void PCore_FreeDocument(HANDLE hDoc)
{
    if (hDoc == NULL) {
        return;
    }
    dom_node_unref((dom_node *) hDoc);
}

/* ------------------------------------------------------------------ */
/* CSS                                                                 */
/* ------------------------------------------------------------------ */

typedef struct pcore_css_resolve_ctx {
    PCoreResolveUrlFn resolve;
    void *pw;
    pcore_css_resolve_recorder *recorder;
} pcore_css_resolve_ctx;

int pcore_css_resolve_one(PCoreResolveUrlFn resolve, void *pw,
        const char *base, const char *rel, char *out, size_t out_cap)
{
    size_t rel_len;

    if (rel == NULL || out == NULL || out_cap == 0) {
        return 1;
    }
    rel_len = strlen(rel);
    if (resolve != NULL && base != NULL && rel_len < out_cap) {
        out[0] = '\0';
        if (resolve(pw, base, rel, out, (int) out_cap) == 0 &&
                out[0] != '\0') {
            return 0;
        }
    }
    if (rel_len >= out_cap) {
        return 1;
    }
    memcpy(out, rel, rel_len + 1);
    return 0;
}

static css_error pcore_css_resolve(void *pw, const char *base,
                                   lwc_string *rel, lwc_string **abs)
{
    pcore_css_resolve_ctx *ctx;
    size_t rel_len;
    char reference[2048];
    char resolved[2048];

    ctx = (pcore_css_resolve_ctx *) pw;
    if (ctx != NULL) {
        rel_len = lwc_string_length(rel);
        if (rel_len < sizeof(reference)) {
            memcpy(reference, lwc_string_data(rel), rel_len);
            reference[rel_len] = '\0';
            if (ctx->recorder != NULL && strlen(reference) != rel_len) {
                ctx->recorder->overflow = 1;
            }
            if (ctx->resolve != NULL && base != NULL) {
                resolved[0] = '\0';
                if (ctx->resolve(ctx->pw, base, reference, resolved,
                        (int) sizeof(resolved)) == 0 && resolved[0] != '\0' &&
                        lwc_intern_string(resolved, strlen(resolved), abs) ==
                                lwc_error_ok) {
                    if (ctx->recorder != NULL) {
                        pcore_css_resolve_recorder_add(ctx->recorder,
                                reference, rel_len, resolved,
                                strlen(resolved));
                    }
                    return CSS_OK;
                }
            }
            if (ctx->recorder != NULL) {
                pcore_css_resolve_recorder_add(ctx->recorder,
                        reference, rel_len, reference, rel_len);
            }
        }
    }
    *abs = lwc_string_ref(rel);
    return CSS_OK;
}

static int pcore_css_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

/* libcss 3.11 predates Media Queries level 4 range syntax. Convert width/height
 * comparisons using px/rem/em (including fractional values) into classic
 * min-/max- queries while leaving other ranges untouched. */
static int pcore_css_dim_word(const char *css, unsigned int len,
        unsigned int pos, int *out_is_height)
{
    if (pos + 5U <= len &&
            (css[pos] == 'w' || css[pos] == 'W') &&
            (css[pos + 1U] == 'i' || css[pos + 1U] == 'I') &&
            (css[pos + 2U] == 'd' || css[pos + 2U] == 'D') &&
            (css[pos + 3U] == 't' || css[pos + 3U] == 'T') &&
            (css[pos + 4U] == 'h' || css[pos + 4U] == 'H')) {
        *out_is_height = 0;
        return 5;
    }
    if (pos + 6U <= len &&
            (css[pos] == 'h' || css[pos] == 'H') &&
            (css[pos + 1U] == 'e' || css[pos + 1U] == 'E') &&
            (css[pos + 2U] == 'i' || css[pos + 2U] == 'I') &&
            (css[pos + 3U] == 'g' || css[pos + 3U] == 'G') &&
            (css[pos + 4U] == 'h' || css[pos + 4U] == 'H') &&
            (css[pos + 5U] == 't' || css[pos + 5U] == 'T')) {
        *out_is_height = 1;
        return 6;
    }
    return 0;
}

static int pcore_css_range_len(const char *css, unsigned int len,
        unsigned int *pos, double *out_val, int *out_has_dot,
        char *out_unit, unsigned int *out_unit_len)
{
    unsigned int p = *pos;
    double val = 0.0;
    double scale = 0.1;
    int digits = 0;
    int has_dot = 0;
    unsigned int ulen = 0;

    while (p < len && css[p] >= '0' && css[p] <= '9') {
        val = val * 10.0 + (double) (css[p] - '0');
        p++;
        digits = 1;
    }
    if (p < len && css[p] == '.') {
        has_dot = 1;
        p++;
        while (p < len && css[p] >= '0' && css[p] <= '9') {
            val += (double) (css[p] - '0') * scale;
            scale *= 0.1;
            p++;
            digits = 1;
        }
    }
    if (!digits || val > 1000000.0) {
        return 0;
    }
    if (p + 3U <= len &&
            (css[p] == 'r' || css[p] == 'R') &&
            (css[p + 1U] == 'e' || css[p + 1U] == 'E') &&
            (css[p + 2U] == 'm' || css[p + 2U] == 'M')) {
        memcpy(out_unit, "rem", 4);
        ulen = 3U;
        p += 3U;
    } else if (p + 2U <= len &&
            (css[p] == 'p' || css[p] == 'P') &&
            (css[p + 1U] == 'x' || css[p + 1U] == 'X')) {
        memcpy(out_unit, "px", 3);
        ulen = 2U;
        p += 2U;
    } else if (p + 2U <= len &&
            (css[p] == 'e' || css[p] == 'E') &&
            (css[p + 1U] == 'm' || css[p + 1U] == 'M')) {
        memcpy(out_unit, "em", 3);
        ulen = 2U;
        p += 2U;
    } else {
        return 0;
    }
    *pos = p;
    *out_val = val;
    *out_has_dot = has_dot;
    *out_unit_len = ulen;
    return 1;
}

static char *pcore_css_compat_ranges(const char *css, unsigned int len,
                                     unsigned int *out_len)
{
    char *out = NULL;
    unsigned int i = 0;
    unsigned int o = 0;
    unsigned int span = 0;
    int quote = 0;
    int comment = 0;

    if (len > 0x7fffffffU / 2U) {
        return NULL;
    }
    for (i = 0; i < len && css[i] != '<' && css[i] != '>'; i++) { }
    if (i == len) {
        return NULL;
    }
    i = 0;

    while (i < len) {
        if (comment) {
            if (css[i] == '*' && i + 1 < len && css[i + 1] == '/') {
                i++;
                comment = 0;
            }
            i++;
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < len) {
                i++;
            } else if (css[i] == quote) {
                quote = 0;
            }
            i++;
            continue;
        }
        if (css[i] == '/' && i + 1 < len && css[i + 1] == '*') {
            i += 2U;
            comment = 1;
            continue;
        }
        if (css[i] == '\'' || css[i] == '"') {
            quote = css[i];
            i++;
            continue;
        }
        if (css[i] == '(') {
            unsigned int p = i + 1U;
            int is_height = 0;
            int dim_len;
            int matched = 0;
            int is_min = 0;
            int inclusive = 0;
            double value = 0.0;
            int has_dot = 0;
            char unit[8];
            unsigned int unit_len = 0;

            while (p < len && pcore_css_space(css[p])) { p++; }
            dim_len = pcore_css_dim_word(css, len, p, &is_height);
            if (dim_len > 0) {
                p += (unsigned int) dim_len;
                while (p < len && pcore_css_space(css[p])) { p++; }
                if (p < len && (css[p] == '<' || css[p] == '>')) {
                    is_min = (css[p] == '>');
                    p++;
                    if (p < len && css[p] == '=') {
                        inclusive = 1;
                        p++;
                    }
                    while (p < len && pcore_css_space(css[p])) { p++; }
                    if (pcore_css_range_len(css, len, &p, &value, &has_dot,
                            unit, &unit_len)) {
                        while (p < len && pcore_css_space(css[p])) { p++; }
                        if (p < len && css[p] == ')') {
                            matched = 1;
                        }
                    }
                }
            } else if (pcore_css_range_len(css, len, &p, &value, &has_dot,
                    unit, &unit_len)) {
                while (p < len && pcore_css_space(css[p])) { p++; }
                if (p < len && (css[p] == '<' || css[p] == '>')) {
                    /* Reversed: (480px <= width) => (min-width: 480px) */
                    is_min = (css[p] == '<');
                    p++;
                    if (p < len && css[p] == '=') {
                        inclusive = 1;
                        p++;
                    }
                    while (p < len && pcore_css_space(css[p])) { p++; }
                    dim_len = pcore_css_dim_word(css, len, p, &is_height);
                    if (dim_len > 0) {
                        p += (unsigned int) dim_len;
                        while (p < len && pcore_css_space(css[p])) { p++; }
                        if (p < len && css[p] == ')') {
                            matched = 1;
                        }
                    }
                }
            }
            if (matched) {
                char buf[64];
                double adj = value;
                int n;
                if (!inclusive) {
                    double eps = (unit_len == 2U && unit[0] == 'p' &&
                            !has_dot) ? 1.0 : 0.01;
                    adj = is_min ? (value + eps) : (value - eps);
                    if (adj < 0.0) {
                        adj = 0.0;
                    }
                }
                if (!has_dot && (inclusive || (unit_len == 2U &&
                        unit[0] == 'p'))) {
                    n = _snprintf(buf, sizeof(buf) - 1, "(%s-%s:%lu%s)",
                            is_min ? "min" : "max",
                            is_height ? "height" : "width",
                            (unsigned long) (adj + 0.5), unit);
                } else {
                    n = _snprintf(buf, sizeof(buf) - 1, "(%s-%s:%.2f%s)",
                            is_min ? "min" : "max",
                            is_height ? "height" : "width",
                            adj, unit);
                }
                if (n > 0 && n < (int) sizeof(buf)) {
                    if (out == NULL) {
                        out = (char *) malloc((size_t) len * 2U + 64U);
                        if (out == NULL) { return NULL; }
                    }
                    memcpy(out + o, css + span, i - span);
                    o += i - span;
                    memcpy(out + o, buf, (size_t) n);
                    o += (unsigned int) n;
                    i = p + 1U;
                    span = i;
                    continue;
                }
            }
        }
        i++;
    }
    if (out == NULL) { return NULL; }
    memcpy(out + o, css + span, len - span);
    o += len - span;
    out[o] = '\0';
    *out_len = o;
    return out;
}

/* libcss still has no CSS custom-properties implementation. Keep this
 * compatibility layer deliberately narrower than the specification: collect
 * declarations from top-level, exact :root rules in one stylesheet, then
 * substitute var() uses in that same stylesheet. This covers design-token
 * sheets such as IANA's without pretending to implement element scope or the
 * cross-stylesheet cascade. */
#define PCORE_CSS_VAR_MAX 2048
#define PCORE_CSS_VAR_DEPTH 16
#define PCORE_CSS_LOCAL_VAR_MAX 64
#define PCORE_CSS_DOC_VAR_ARENA_MAX (256U * 1024U)

typedef struct pcore_css_var {
    const char *name;
    unsigned int name_len;
    const char *value;
    unsigned int value_len;
} pcore_css_var;

typedef struct pcore_css_var_backup {
    unsigned int index;
    pcore_css_var prev;
} pcore_css_var_backup;

typedef struct pcore_css_var_ctx {
    pcore_css_var vars[PCORE_CSS_VAR_MAX];
    unsigned char active[PCORE_CSS_VAR_MAX];
    unsigned int count;
    unsigned short *slots;
    int slots_attempted;
} pcore_css_var_ctx;

typedef struct pcore_css_doc_vars {
    pcore_css_var_ctx ctx;
    char *arena;
    unsigned int arena_used;
    unsigned int arena_cap;
    char only_source_url[512];
    int multi_source;
} pcore_css_doc_vars;

typedef struct pcore_css_buffer {
    char *data;
    unsigned int len;
    unsigned int cap;
    unsigned int limit;
} pcore_css_buffer;

static int pcore_css_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_';
}

static unsigned int pcore_css_skip_trivia(const char *css, unsigned int len,
        unsigned int pos)
{
    for (;;) {
        while (pos < len && pcore_css_space(css[pos])) {
            pos++;
        }
        if (pos + 1 < len && css[pos] == '/' && css[pos + 1] == '*') {
            pos += 2;
            while (pos + 1 < len &&
                    !(css[pos] == '*' && css[pos + 1] == '/')) {
                pos++;
            }
            if (pos + 1 >= len) {
                return len;
            }
            pos += 2;
            continue;
        }
        return pos;
    }
}

static int pcore_css_selector_is_root_token(const char *css,
        unsigned int start, unsigned int end)
{
    static const char k_root[] = ":root";
    static const char k_html[] = "html";
    static const char k_host[] = ":host";
    const char *target;
    unsigned int target_len;
    unsigned int p;
    unsigned int i;

    p = pcore_css_skip_trivia(css, end, start);
    if (p >= end) {
        return 0;
    }
    if (p + 5U <= end && css[p] == ':') {
        char c1 = css[p + 1U];
        if (c1 >= 'A' && c1 <= 'Z') { c1 = (char) (c1 + ('a' - 'A')); }
        if (c1 == 'r') {
            target = k_root;
            target_len = 5U;
        } else if (c1 == 'h') {
            target = k_host;
            target_len = 5U;
        } else {
            return 0;
        }
    } else if (p + 4U <= end) {
        target = k_html;
        target_len = 4U;
    } else {
        return 0;
    }
    for (i = 0; i < target_len; i++) {
        char c = css[p + i];
        if (c >= 'A' && c <= 'Z') {
            c = (char) (c + ('a' - 'A'));
        }
        if (c != target[i]) {
            return 0;
        }
    }
    p = pcore_css_skip_trivia(css, end, p + target_len);
    return p == end;
}

static int pcore_css_root_prelude(const char *css, unsigned int start,
        unsigned int end)
{
    unsigned int item_start = start;
    unsigned int i = start;
    unsigned int paren = 0;
    int quote = 0;
    int comment = 0;

    /* Match standalone :root, html, or :host, including comma-separated lists
     * such as ":root, :host" or "html, body", while ignoring qualified dark or
     * theme selectors such as "html.dark" or ".b_drk html". */
    while (i < end) {
        if (comment) {
            if (css[i] == '*' && i + 1U < end && css[i + 1U] == '/') {
                i += 2U;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1U < end) {
                i += 2U;
            } else {
                if (css[i] == quote) {
                    quote = 0;
                }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1U < end && css[i + 1U] == '*') {
            comment = 1;
            i += 2U;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '(') {
            paren++;
            i++;
        } else if (css[i] == ')' && paren > 0) {
            paren--;
            i++;
        } else if (css[i] == ',' && paren == 0) {
            if (pcore_css_selector_is_root_token(css, item_start, i)) {
                return 1;
            }
            item_start = ++i;
        } else {
            i++;
        }
    }
    return pcore_css_selector_is_root_token(css, item_start, end);
}

static unsigned int pcore_css_block_end(const char *css, unsigned int len,
        unsigned int open)
{
    unsigned int i = open + 1;
    unsigned int depth = 1;
    int quote = 0;
    int comment = 0;

    while (i < len) {
        if (comment) {
            if (css[i] == '*' && i + 1 < len && css[i + 1] == '/') {
                i += 2;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < len) {
                i += 2;
            } else {
                if (css[i] == quote) {
                    quote = 0;
                }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < len && css[i + 1] == '*') {
            comment = 1;
            i += 2;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '{') {
            depth++;
            i++;
        } else if (css[i] == '}') {
            depth--;
            if (depth == 0) {
                return i;
            }
            i++;
        } else {
            i++;
        }
    }
    return len;
}

static unsigned int pcore_css_var_hash(const char *name, unsigned int len)
{
    unsigned int h = 2166136261U;
    unsigned int i;
    for (i = 0; i < len; i++) {
        h = (h ^ (unsigned char) name[i]) * 16777619U;
    }
    return h;
}

static void pcore_css_var_slot_add(pcore_css_var_ctx *ctx, unsigned int index)
{
    unsigned int slot;
    if (ctx->slots == NULL) { return; }
    slot = pcore_css_var_hash(ctx->vars[index].name,
            ctx->vars[index].name_len) & 4095U;
    while (ctx->slots[slot] != 0xFFFFU) {
        slot = (slot + 1U) & 4095U;
    }
    ctx->slots[slot] = (unsigned short) index;
}

static void pcore_css_var_reindex(pcore_css_var_ctx *ctx)
{
    unsigned int i;
    if (!ctx->slots_attempted) {
        ctx->slots_attempted = 1;
        ctx->slots = (unsigned short *) malloc(4096U * sizeof(unsigned short));
    }
    if (ctx->slots == NULL) { return; }
    memset(ctx->slots, 0xFF, 4096U * sizeof(unsigned short));
    for (i = 0; i < ctx->count; i++) {
        pcore_css_var_slot_add(ctx, i);
    }
}

static int pcore_css_var_index(pcore_css_var_ctx *ctx,
        const char *name, unsigned int len)
{
    unsigned int i;
    unsigned int slot;
    if (!ctx->slots_attempted) { pcore_css_var_reindex(ctx); }
    if (ctx->slots != NULL) {
        slot = pcore_css_var_hash(name, len) & 4095U;
        while (ctx->slots[slot] != 0xFFFFU) {
            i = ctx->slots[slot];
            if (ctx->vars[i].name_len == len &&
                    memcmp(ctx->vars[i].name, name, len) == 0) {
                return (int) i;
            }
            slot = (slot + 1U) & 4095U;
        }
        return -1;
    }
    /* An unavailable optional index never changes variable semantics. */
    for (i = 0; i < ctx->count; i++) {
        if (ctx->vars[i].name_len == len &&
                memcmp(ctx->vars[i].name, name, len) == 0) {
            return (int) i;
        }
    }
    return -1;
}

static void pcore_css_add_root_decl(pcore_css_var_ctx *ctx,
        const char *css, unsigned int start, unsigned int end)
{
    unsigned int p;
    unsigned int colon;
    unsigned int name_end;
    unsigned int value_start;
    unsigned int value_end;
    int existing;

    p = pcore_css_skip_trivia(css, end, start);
    if (p + 3 > end || css[p] != '-' || css[p + 1] != '-') {
        return;
    }
    colon = p + 2;
    while (colon < end && pcore_css_name_char(css[colon])) {
        colon++;
    }
    name_end = colon;
    while (colon < end && pcore_css_space(css[colon])) {
        colon++;
    }
    if (name_end == p + 2 || colon >= end || css[colon] != ':') {
        return;
    }
    value_start = colon + 1;
    while (value_start < end && pcore_css_space(css[value_start])) {
        value_start++;
    }
    value_end = end;
    while (value_end > value_start && pcore_css_space(css[value_end - 1])) {
        value_end--;
    }
    /* Strip trailing !important from custom property value (cascade flag). */
    if (value_end - value_start >= 10U) {
        unsigned int imp = value_end - 9U;
        if ((css[imp] == 'i' || css[imp] == 'I') &&
                (css[imp + 1] == 'm' || css[imp + 1] == 'M') &&
                (css[imp + 2] == 'p' || css[imp + 2] == 'P') &&
                (css[imp + 3] == 'o' || css[imp + 3] == 'O') &&
                (css[imp + 4] == 'r' || css[imp + 4] == 'R') &&
                (css[imp + 5] == 't' || css[imp + 5] == 'T') &&
                (css[imp + 6] == 'a' || css[imp + 6] == 'A') &&
                (css[imp + 7] == 'n' || css[imp + 7] == 'N') &&
                (css[imp + 8] == 't' || css[imp + 8] == 'T')) {
            unsigned int bang = imp;
            while (bang > value_start && pcore_css_space(css[bang - 1])) {
                bang--;
            }
            if (bang > value_start && css[bang - 1] == '!') {
                value_end = bang - 1;
                while (value_end > value_start &&
                        pcore_css_space(css[value_end - 1])) {
                    value_end--;
                }
            }
        }
    }
    if (value_start == value_end) {
        return;
    }

    existing = pcore_css_var_index(ctx, css + p, name_end - p);
    if (existing >= 0) {
        ctx->vars[existing].value = css + value_start;
        ctx->vars[existing].value_len = value_end - value_start;
        return;
    }
    if (ctx->count < PCORE_CSS_VAR_MAX) {
        pcore_css_var *var = &ctx->vars[ctx->count++];
        var->name = css + p;
        var->name_len = name_end - p;
        var->value = css + value_start;
        var->value_len = value_end - value_start;
        pcore_css_var_slot_add(ctx, ctx->count - 1U);
    }
}

static void pcore_css_collect_root_block(pcore_css_var_ctx *ctx,
        const char *css, unsigned int start, unsigned int end)
{
    unsigned int decl = start;
    unsigned int i = start;
    unsigned int paren = 0;
    int quote = 0;
    int comment = 0;

    while (i < end) {
        if (comment) {
            if (css[i] == '*' && i + 1 < end && css[i + 1] == '/') {
                i += 2;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < end) {
                i += 2;
            } else {
                if (css[i] == quote) {
                    quote = 0;
                }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < end && css[i + 1] == '*') {
            comment = 1;
            i += 2;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '(') {
            paren++;
            i++;
        } else if (css[i] == ')' && paren != 0) {
            paren--;
            i++;
        } else if (css[i] == ';' && paren == 0) {
            pcore_css_add_root_decl(ctx, css, decl, i);
            decl = ++i;
        } else {
            i++;
        }
    }
    pcore_css_add_root_decl(ctx, css, decl, end);
}

static int pcore_css_at_rule_match(const char *css, unsigned int start,
        unsigned int end, const char *word, unsigned int word_len,
        unsigned int *out_after)
{
    unsigned int p = pcore_css_skip_trivia(css, end, start);
    unsigned int k;

    if (p + 1U + word_len > end || css[p] != '@') {
        return 0;
    }
    p++;
    for (k = 0; k < word_len; k++) {
        char c = css[p + k];
        if (c >= 'A' && c <= 'Z') {
            c = (char) (c + ('a' - 'A'));
        }
        if (c != word[k]) {
            return 0;
        }
    }
    p += word_len;
    if (p < end && pcore_css_name_char(css[p])) {
        return 0;
    }
    *out_after = p;
    return 1;
}

static void pcore_css_collect_root_vars_depth(pcore_css_var_ctx *ctx,
        const char *css, unsigned int len, unsigned int depth)
{
    unsigned int segment = 0;
    unsigned int i = 0;
    int quote = 0;
    int comment = 0;

    if (depth >= 4U) {
        return;
    }
    while (i < len) {
        if (comment) {
            if (css[i] == '*' && i + 1 < len && css[i + 1] == '/') {
                i += 2;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < len) {
                i += 2;
            } else {
                if (css[i] == quote) {
                    quote = 0;
                }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < len && css[i + 1] == '*') {
            comment = 1;
            i += 2;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == ';') {
            segment = ++i;
        } else if (css[i] == '{') {
            unsigned int close = pcore_css_block_end(css, len, i);
            unsigned int after_at = 0;
            if (close >= len) {
                return;
            }
            if (pcore_css_root_prelude(css, segment, i)) {
                pcore_css_collect_root_block(ctx, css, i + 1, close);
            } else if (pcore_css_at_rule_match(css, segment, i, "layer", 5U,
                    &after_at)) {
                pcore_css_collect_root_vars_depth(ctx, css + i + 1,
                        close - (i + 1), depth + 1U);
            } else if (pcore_css_at_rule_match(css, segment, i, "supports", 8U,
                    &after_at) &&
                    pcore_css_supports_condition_is_supported(css, after_at,
                            i)) {
                pcore_css_collect_root_vars_depth(ctx, css + i + 1,
                        close - (i + 1), depth + 1U);
            }
            i = close + 1;
            segment = i;
        } else {
            i++;
        }
    }
}

static void pcore_css_collect_root_vars(pcore_css_var_ctx *ctx,
        const char *css, unsigned int len)
{
    pcore_css_collect_root_vars_depth(ctx, css, len, 0);
}

static int pcore_css_buffer_append(pcore_css_buffer *out, const char *data,
        unsigned int len)
{
    unsigned int need;
    unsigned int cap;
    char *grown;

    if (len > out->limit - out->len) {
        return 0;
    }
    need = out->len + len + 1;
    if (need > out->cap) {
        cap = out->cap;
        while (cap < need) {
            unsigned int next = cap + cap / 2U + 64U;
            if (next <= cap || next > out->limit + 1U) {
                cap = out->limit + 1U;
                break;
            }
            cap = next;
        }
        if (cap < need) {
            return 0;
        }
        grown = (char *) realloc(out->data, cap);
        if (grown == NULL) {
            return 0;
        }
        out->data = grown;
        out->cap = cap;
    }
    if (len != 0) {
        memcpy(out->data + out->len, data, len);
        out->len += len;
    }
    out->data[out->len] = '\0';
    return 1;
}

static int pcore_css_expand_segment(pcore_css_var_ctx *ctx,
        const char *css, unsigned int len, pcore_css_buffer *out,
        unsigned int depth, int strict);

static int pcore_css_expand_variable(pcore_css_var_ctx *ctx, int index,
        pcore_css_buffer *out, unsigned int depth)
{
    int ok;

    if (index < 0 || (unsigned int) index >= ctx->count ||
            depth >= PCORE_CSS_VAR_DEPTH || ctx->active[index]) {
        return 0;
    }
    ctx->active[index] = 1;
    ok = pcore_css_expand_segment(ctx, ctx->vars[index].value,
            ctx->vars[index].value_len, out, depth + 1, 1);
    ctx->active[index] = 0;
    return ok;
}

static int pcore_css_var_word(const char *css, unsigned int len,
        unsigned int pos, unsigned int *open)
{
    unsigned int p;
    char c0;
    char c1;
    char c2;

    if (pos + 3 > len ||
            (pos != 0 && pcore_css_name_char(css[pos - 1]))) {
        return 0;
    }
    c0 = css[pos];
    c1 = css[pos + 1];
    c2 = css[pos + 2];
    if (c0 >= 'A' && c0 <= 'Z') { c0 = (char) (c0 + 32); }
    if (c1 >= 'A' && c1 <= 'Z') { c1 = (char) (c1 + 32); }
    if (c2 >= 'A' && c2 <= 'Z') { c2 = (char) (c2 + 32); }
    if (c0 != 'v' || c1 != 'a' || c2 != 'r') {
        return 0;
    }
    p = pos + 3;
    while (p < len && pcore_css_space(css[p])) {
        p++;
    }
    if (p >= len || css[p] != '(') {
        return 0;
    }
    *open = p;
    return 1;
}

static int pcore_css_var_bounds(const char *css, unsigned int len,
        unsigned int open, unsigned int *comma, unsigned int *close)
{
    unsigned int i = open + 1;
    unsigned int depth = 1;
    int quote = 0;
    int comment = 0;

    *comma = len;
    while (i < len) {
        if (comment) {
            if (css[i] == '*' && i + 1 < len && css[i + 1] == '/') {
                i += 2;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < len) {
                i += 2;
            } else {
                if (css[i] == quote) {
                    quote = 0;
                }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < len && css[i + 1] == '*') {
            comment = 1;
            i += 2;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '(') {
            depth++;
            i++;
        } else if (css[i] == ')') {
            depth--;
            if (depth == 0) {
                *close = i;
                return 1;
            }
            i++;
        } else {
            if (css[i] == ',' && depth == 1 && *comma == len) {
                *comma = i;
            }
            i++;
        }
    }
    return 0;
}

static int pcore_css_leaf_block_has_local_vars(const char *css,
        unsigned int start, unsigned int end)
{
    unsigned int i = start;
    int quote = 0;
    int comment = 0;
    int has_def = 0;
    int has_use = 0;

    while (i < end) {
        if (comment) {
            if (css[i] == '*' && i + 1 < end && css[i + 1] == '/') {
                i += 2;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < end) {
                i += 2;
            } else {
                if (css[i] == quote) { quote = 0; }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < end && css[i + 1] == '*') {
            comment = 1;
            i += 2;
            continue;
        }
        if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
            continue;
        }
        if (css[i] == '{') {
            return 0; /* nested rule group, not a leaf declaration block */
        }
        if (!has_def && css[i] == '-' && i + 2 < end && css[i + 1] == '-' &&
                pcore_css_name_char(css[i + 2])) {
            has_def = 1;
        }
        if (!has_use && (css[i] == 'v' || css[i] == 'V') && i + 3 < end &&
                (css[i + 1] == 'a' || css[i + 1] == 'A') &&
                (css[i + 2] == 'r' || css[i + 2] == 'R') &&
                css[i + 3] == '(') {
            has_use = 1;
        }
        i++;
    }
    return has_def && has_use;
}

static void pcore_css_add_local_decl(pcore_css_var_ctx *ctx,
        unsigned int saved_count, pcore_css_var_backup *backups,
        unsigned int *backup_count, const char *css,
        unsigned int start, unsigned int end)
{
    unsigned int p;
    unsigned int colon;
    unsigned int name_end;
    unsigned int value_start;
    unsigned int value_end;
    unsigned int i;
    int existing;

    p = pcore_css_skip_trivia(css, end, start);
    if (p + 3 > end || css[p] != '-' || css[p + 1] != '-') {
        return;
    }
    colon = p + 2;
    while (colon < end && pcore_css_name_char(css[colon])) {
        colon++;
    }
    name_end = colon;
    while (colon < end && pcore_css_space(css[colon])) {
        colon++;
    }
    if (name_end == p + 2 || colon >= end || css[colon] != ':') {
        return;
    }
    value_start = colon + 1;
    while (value_start < end && pcore_css_space(css[value_start])) {
        value_start++;
    }
    value_end = end;
    while (value_end > value_start && pcore_css_space(css[value_end - 1])) {
        value_end--;
    }
    if (value_start == value_end) {
        return;
    }
    existing = pcore_css_var_index(ctx, css + p, name_end - p);
    if (existing >= 0) {
        i = (unsigned int) existing;
        if (i < saved_count) {
            unsigned int b;
            int already = 0;
            for (b = 0; b < *backup_count; b++) {
                if (backups[b].index == i) {
                    already = 1;
                    break;
                }
            }
            if (!already) {
                if (*backup_count >= PCORE_CSS_LOCAL_VAR_MAX) {
                    return;
                }
                backups[*backup_count].index = i;
                backups[*backup_count].prev = ctx->vars[i];
                (*backup_count)++;
            }
        }
        ctx->vars[i].value = css + value_start;
        ctx->vars[i].value_len = value_end - value_start;
        return;
    }
    if (ctx->count < PCORE_CSS_VAR_MAX &&
            ctx->count - saved_count < PCORE_CSS_LOCAL_VAR_MAX) {
        pcore_css_var *var = &ctx->vars[ctx->count++];
        var->name = css + p;
        var->name_len = name_end - p;
        var->value = css + value_start;
        var->value_len = value_end - value_start;
        pcore_css_var_slot_add(ctx, ctx->count - 1U);
    }
}

static void pcore_css_push_local_block(pcore_css_var_ctx *ctx,
        unsigned int saved_count, pcore_css_var_backup *backups,
        unsigned int *backup_count, const char *css,
        unsigned int start, unsigned int end)
{
    unsigned int decl = start;
    unsigned int i = start;
    unsigned int paren = 0;
    int quote = 0;
    int comment = 0;

    while (i < end) {
        if (comment) {
            if (css[i] == '*' && i + 1 < end && css[i + 1] == '/') {
                i += 2;
                comment = 0;
            } else {
                i++;
            }
            continue;
        }
        if (quote != 0) {
            if (css[i] == '\\' && i + 1 < end) {
                i += 2;
            } else {
                if (css[i] == quote) { quote = 0; }
                i++;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < end && css[i + 1] == '*') {
            comment = 1;
            i += 2;
        } else if (css[i] == '\'' || css[i] == '"') {
            quote = css[i++];
        } else if (css[i] == '(') {
            paren++;
            i++;
        } else if (css[i] == ')' && paren != 0) {
            paren--;
            i++;
        } else if (css[i] == ';' && paren == 0) {
            pcore_css_add_local_decl(ctx, saved_count, backups, backup_count,
                    css, decl, i);
            decl = ++i;
        } else {
            i++;
        }
    }
    pcore_css_add_local_decl(ctx, saved_count, backups, backup_count,
            css, decl, end);
}

static int pcore_css_expand_segment(pcore_css_var_ctx *ctx,
        const char *css, unsigned int len, pcore_css_buffer *out,
        unsigned int depth, int strict)
{
    unsigned int i = 0;
    int quote = 0;
    int comment = 0;

    if (depth >= PCORE_CSS_VAR_DEPTH) {
        return 0;
    }
    while (i < len) {
        if (comment) {
            unsigned int start = i;
            while (i < len) {
                if (css[i] == '*' && i + 1 < len && css[i + 1] == '/') {
                    i += 2;
                    comment = 0;
                    break;
                }
                i++;
            }
            if (!pcore_css_buffer_append(out, css + start, i - start)) {
                return 0;
            }
            continue;
        }
        if (quote != 0) {
            unsigned int start = i;
            while (i < len) {
                if (css[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else {
                    if (css[i] == quote) {
                        quote = 0;
                        i++;
                        break;
                    }
                    i++;
                }
            }
            if (!pcore_css_buffer_append(out, css + start, i - start)) {
                return 0;
            }
            continue;
        }
        if (css[i] == '/' && i + 1 < len && css[i + 1] == '*') {
            comment = 1;
            continue;
        }
        if (css[i] == '\'' || css[i] == '"') {
            quote = css[i];
            if (!pcore_css_buffer_append(out, css + i, 1)) {
                return 0;
            }
            i++;
            continue;
        }
        if (depth == 0 && !strict && css[i] == '{') {
            unsigned int close = pcore_css_block_end(css, len, i);
            if (close < len &&
                    pcore_css_leaf_block_has_local_vars(css, i + 1, close)) {
                pcore_css_var_backup backups[PCORE_CSS_LOCAL_VAR_MAX];
                unsigned int backup_count = 0;
                unsigned int saved_count = ctx->count;
                int ok_block;
                unsigned int b;

                if (!pcore_css_buffer_append(out, "{", 1)) {
                    return 0;
                }
                pcore_css_push_local_block(ctx, saved_count, backups,
                        &backup_count, css, i + 1, close);
                ok_block = pcore_css_expand_segment(ctx, css + i + 1,
                        close - (i + 1), out, 1, 0);
                for (b = backup_count; b > 0; b--) {
                    ctx->vars[backups[b - 1].index] = backups[b - 1].prev;
                }
                ctx->count = saved_count;
                pcore_css_var_reindex(ctx);
                if (!ok_block || !pcore_css_buffer_append(out, "}", 1)) {
                    return 0;
                }
                i = close + 1;
                continue;
            }
        }
        {
            unsigned int open;
            if (pcore_css_var_word(css, len, i, &open)) {
                unsigned int comma;
                unsigned int close;
                unsigned int name_start;
                unsigned int name_end;
                unsigned int save;
                int index;
                int ok = 0;

                if (!pcore_css_var_bounds(css, len, open, &comma, &close)) {
                    if (strict) {
                        return 0;
                    }
                } else {
                    name_start = open + 1;
                    name_end = (comma < len) ? comma : close;
                    while (name_start < name_end &&
                            pcore_css_space(css[name_start])) {
                        name_start++;
                    }
                    while (name_end > name_start &&
                            pcore_css_space(css[name_end - 1])) {
                        name_end--;
                    }
                    index = pcore_css_var_index(ctx, css + name_start,
                            name_end - name_start);
                    save = out->len;
                    if (index >= 0) {
                        ok = pcore_css_expand_variable(ctx, index, out,
                                depth);
                    }
                    if (!ok && comma < len) {
                        unsigned int fallback_start = comma + 1;
                        unsigned int fallback_end = close;
                        out->len = save;
                        out->data[out->len] = '\0';
                        while (fallback_start < fallback_end &&
                                pcore_css_space(css[fallback_start])) {
                            fallback_start++;
                        }
                        while (fallback_end > fallback_start &&
                                pcore_css_space(css[fallback_end - 1])) {
                            fallback_end--;
                        }
                        ok = pcore_css_expand_segment(ctx,
                                css + fallback_start,
                                fallback_end - fallback_start, out,
                                depth + 1, 1);
                    }
                    if (ok) {
                        i = close + 1;
                        continue;
                    }
                    out->len = save;
                    out->data[out->len] = '\0';
                    if (strict) {
                        return 0;
                    }
                    if (!pcore_css_buffer_append(out, css + i,
                            close - i + 1)) {
                        return 0;
                    }
                    i = close + 1;
                    continue;
                }
            }
        }
        if (!pcore_css_buffer_append(out, css + i, 1)) {
            return 0;
        }
        i++;
    }
    return 1;
}

int pcore_css_has_var_call(const char *css, unsigned int len)
{
    unsigned int i;

    if (css == NULL || len < 4U) {
        return 0;
    }
    for (i = 0; i + 3U < len; i++) {
        char c0 = css[i];
        if ((c0 == 'v' || c0 == 'V') &&
                (css[i + 1U] == 'a' || css[i + 1U] == 'A') &&
                (css[i + 2U] == 'r' || css[i + 2U] == 'R') &&
                css[i + 3U] == '(') {
            return 1;
        }
    }
    return 0;
}

static const char *pcore_css_doc_vars_intern(pcore_css_doc_vars *dv,
        const char *src, unsigned int len)
{
    char *dst;

    if (dv == NULL || src == NULL || len == 0 ||
            len > PCORE_CSS_DOC_VAR_ARENA_MAX ||
            dv->arena_used > PCORE_CSS_DOC_VAR_ARENA_MAX - len) {
        return NULL;
    }
    if (dv->arena_used + len > dv->arena_cap) {
        unsigned int next_cap = dv->arena_cap ? dv->arena_cap * 2U : 4096U;
        char *grown;
        while (next_cap < dv->arena_used + len) {
            next_cap *= 2U;
        }
        if (next_cap > PCORE_CSS_DOC_VAR_ARENA_MAX) {
            next_cap = PCORE_CSS_DOC_VAR_ARENA_MAX;
        }
        if (next_cap < dv->arena_used + len) {
            return NULL;
        }
        grown = (char *) realloc(dv->arena, next_cap);
        if (grown == NULL) {
            return NULL;
        }
        if (dv->arena != NULL && grown != dv->arena) {
            unsigned int k;
            ptrdiff_t delta = grown - dv->arena;
            for (k = 0; k < dv->ctx.count; k++) {
                dv->ctx.vars[k].name += delta;
                dv->ctx.vars[k].value += delta;
            }
        }
        dv->arena = grown;
        dv->arena_cap = next_cap;
    }
    dst = dv->arena + dv->arena_used;
    memcpy(dst, src, len);
    dv->arena_used += len;
    return dst;
}

pcore_css_doc_vars *pcore_css_doc_vars_create(void)
{
    return (pcore_css_doc_vars *) calloc(1, sizeof(pcore_css_doc_vars));
}

void pcore_css_doc_vars_destroy(pcore_css_doc_vars *dv)
{
    if (dv == NULL) {
        return;
    }
    free(dv->arena);
    free(dv->ctx.slots);
    free(dv);
}

unsigned int pcore_css_doc_vars_count(const pcore_css_doc_vars *dv)
{
    return dv != NULL ? dv->ctx.count : 0U;
}

int pcore_css_doc_vars_has_other_source(const pcore_css_doc_vars *dv,
        const char *url)
{
    if (dv == NULL || dv->ctx.count == 0U) {
        return 0;
    }
    if (dv->multi_source) {
        return 1;
    }
    if (url != NULL && url[0] != '\0' &&
            strcmp(dv->only_source_url, url) == 0) {
        return 0;
    }
    return 1;
}

void pcore_css_doc_vars_collect(pcore_css_doc_vars *dv,
        const char *css, unsigned int len, const char *source_url)
{
    pcore_css_var_ctx *tmp;
    unsigned int i;

    if (dv == NULL || css == NULL || len < 6U) {
        return;
    }
    if (len >= 3U && (unsigned char) css[0] == 0xEFU &&
            (unsigned char) css[1] == 0xBBU &&
            (unsigned char) css[2] == 0xBFU) {
        css += 3U;
        len -= 3U;
        if (len < 6U) {
            return;
        }
    }
    tmp = (pcore_css_var_ctx *) calloc(1, sizeof(*tmp));
    if (tmp == NULL) {
        return;
    }
    pcore_css_collect_root_vars(tmp, css, len);
    if (tmp->count > 0U) {
        if (source_url == NULL || source_url[0] == '\0' ||
                strlen(source_url) >= sizeof(dv->only_source_url)) {
            dv->multi_source = 1;
        } else if (!dv->multi_source) {
            if (dv->only_source_url[0] == '\0') {
                strcpy(dv->only_source_url, source_url);
            } else if (strcmp(dv->only_source_url, source_url) != 0) {
                dv->multi_source = 1;
            }
        }
    }
    for (i = 0; i < tmp->count; i++) {
        const pcore_css_var *src = &tmp->vars[i];
        int existing = pcore_css_var_index(&dv->ctx, src->name, src->name_len);
        const char *val_copy = pcore_css_doc_vars_intern(dv, src->value,
                src->value_len);
        if (val_copy == NULL) {
            continue;
        }
        if (existing >= 0) {
            dv->ctx.vars[existing].value = val_copy;
            dv->ctx.vars[existing].value_len = src->value_len;
        } else if (dv->ctx.count < PCORE_CSS_VAR_MAX) {
            unsigned int value_offset = (unsigned int) (val_copy - dv->arena);
            const char *name_copy = pcore_css_doc_vars_intern(dv, src->name,
                    src->name_len);
            if (name_copy != NULL) {
                pcore_css_var *dst = &dv->ctx.vars[dv->ctx.count++];
                dst->name = name_copy;
                dst->name_len = src->name_len;
                dst->value = dv->arena + value_offset;
                dst->value_len = src->value_len;
                pcore_css_var_slot_add(&dv->ctx, dv->ctx.count - 1U);
            }
        }
    }
    free(tmp->slots);
    free(tmp);
}

/* Collect --* custom properties declared on element inline style="..."
 * attributes without overwriting stylesheet :root definitions. */
void pcore_css_doc_vars_collect_inline(pcore_css_doc_vars *dv,
        const char *style, unsigned int len)
{
    char wrapped[1040];
    pcore_css_var_ctx *tmp;
    unsigned int i;
    int has_dashes = 0;

    if (dv == NULL || style == NULL || len < 5U || len > 1024U) {
        return;
    }
    for (i = 0; i + 1U < len; i++) {
        if (style[i] == '-' && style[i + 1U] == '-') {
            has_dashes = 1;
            break;
        }
    }
    if (!has_dashes) {
        return;
    }
    memcpy(wrapped, ":root{", 6U);
    memcpy(wrapped + 6U, style, len);
    wrapped[6U + len] = '}';
    wrapped[7U + len] = '\0';
    tmp = (pcore_css_var_ctx *) calloc(1, sizeof(*tmp));
    if (tmp == NULL) {
        return;
    }
    pcore_css_collect_root_vars(tmp, wrapped, 7U + len);
    for (i = 0; i < tmp->count; i++) {
        const pcore_css_var *src = &tmp->vars[i];
        int existing = pcore_css_var_index(&dv->ctx, src->name, src->name_len);
        if (existing < 0 && dv->ctx.count < PCORE_CSS_VAR_MAX) {
            const char *val_copy = pcore_css_doc_vars_intern(dv, src->value,
                    src->value_len);
            unsigned int value_offset = val_copy != NULL ?
                    (unsigned int) (val_copy - dv->arena) : 0U;
            const char *name_copy = (val_copy != NULL) ?
                    pcore_css_doc_vars_intern(dv, src->name, src->name_len) :
                    NULL;
            if (name_copy != NULL && val_copy != NULL) {
                pcore_css_var *dst = &dv->ctx.vars[dv->ctx.count++];
                dst->name = name_copy;
                dst->name_len = src->name_len;
                dst->value = dv->arena + value_offset;
                dst->value_len = src->value_len;
                dv->multi_source = 1;
                pcore_css_var_slot_add(&dv->ctx, dv->ctx.count - 1U);
            }
        }
    }
    free(tmp->slots);
    free(tmp);
}

static char *pcore_css_compat_root_vars(const char *css, unsigned int len,
        const pcore_css_doc_vars *doc_vars, int inline_style,
        unsigned int *out_len)
{
    pcore_css_var_ctx *ctx;
    pcore_css_buffer out;
    unsigned long limit;
    unsigned int i;

    if (!pcore_css_has_var_call(css, len)) {
        return NULL;
    }
    ctx = (pcore_css_var_ctx *) calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        return NULL;
    }
    if (doc_vars != NULL && doc_vars->ctx.count > 0) {
        for (i = 0; i < doc_vars->ctx.count && ctx->count < PCORE_CSS_VAR_MAX;
                i++) {
            ctx->vars[ctx->count++] = doc_vars->ctx.vars[i];
        }
    }
    if (!inline_style) {
        pcore_css_collect_root_vars(ctx, css, len);
    } else {
        pcore_css_collect_root_block(ctx, css, 0, len);
    }
    limit = (unsigned long) len * 8UL + 4096UL;
    if (limit > 0x7ffffffeUL) {
        free(ctx->slots);
        free(ctx);
        return NULL;
    }
    out.cap = len + 64U;
    if (out.cap < len || out.cap > (unsigned int) limit + 1U) {
        out.cap = (unsigned int) limit + 1U;
    }
    out.data = (char *) malloc(out.cap);
    if (out.data == NULL) {
        free(ctx->slots);
        free(ctx);
        return NULL;
    }
    out.len = 0;
    out.limit = (unsigned int) limit;
    out.data[0] = '\0';
    if (!pcore_css_expand_segment(ctx, css, len, &out, 0, 0)) {
        free(out.data);
        free(ctx->slots);
        free(ctx);
        return NULL;
    }
    free(ctx->slots);
    free(ctx);
    *out_len = out.len;
    return out.data;
}

static css_stylesheet *pcore_parse_css_mode(const char *css, unsigned int len,
        const char *url, PCoreResolveUrlFn resolve, void *resolve_pw,
        bool inline_style, pcore_css_resolve_recorder *recorder,
        const pcore_css_doc_vars *doc_vars, css_error *out_done)
{
    css_stylesheet_params params;
    css_stylesheet       *sheet = NULL;
    css_error             err;
    pcore_css_resolve_ctx resolve_ctx;
    char                 *compat_css;
    char                 *struct_css;
    char                 *vars_css;
    char                 *values_css;
    const char           *parse_css;
    unsigned int          parse_len;

    if (css == NULL) {
        return NULL;
    }
    if (out_done != NULL) {
        *out_done = CSS_INVALID;
    }
    if (len == 0) {
        len = (unsigned int) strlen(css);
    }
    if (len >= 3U && (unsigned char) css[0] == 0xEFU &&
            (unsigned char) css[1] == 0xBBU &&
            (unsigned char) css[2] == 0xBFU) {
        css += 3U;
        len -= 3U;
    }
    parse_css = css;
    parse_len = len;
    compat_css = NULL;
    struct_css = NULL;
    vars_css = NULL;
    if (!inline_style) {
        compat_css = pcore_css_compat_ranges(css, len, &parse_len);
        if (compat_css != NULL) {
            parse_css = compat_css;
        }
        struct_css = pcore_css_compat_structure(parse_css, parse_len,
                &parse_len);
        if (struct_css != NULL) {
            parse_css = struct_css;
            free(compat_css);
            compat_css = NULL;
        }
    }
    vars_css = pcore_css_compat_root_vars(parse_css, parse_len, doc_vars,
            inline_style ? 1 : 0, &parse_len);
    if (vars_css != NULL) {
        parse_css = vars_css;
        free(struct_css);
        struct_css = NULL;
        free(compat_css);
        compat_css = NULL;
    }
    values_css = pcore_css_compat_values(parse_css, parse_len, &parse_len);
    if (values_css != NULL) {
        parse_css = values_css;
        free(vars_css);
        vars_css = NULL;
        free(struct_css);
        struct_css = NULL;
        free(compat_css);
        compat_css = NULL;
    }

    resolve_ctx.resolve = resolve;
    resolve_ctx.pw = resolve_pw;
    resolve_ctx.recorder = recorder;
    memset(&params, 0, sizeof(params));
    params.params_version = CSS_STYLESHEET_PARAMS_VERSION_1;
    params.level          = CSS_LEVEL_DEFAULT;
    params.charset        = "UTF-8";
    params.url            = (url != NULL) ? url : "http://positron.local/";
    params.inline_style   = inline_style;
    params.resolve        = pcore_css_resolve;
    params.resolve_pw     = &resolve_ctx;

    err = css_stylesheet_create(&params, &sheet);
    if (err != CSS_OK || sheet == NULL) {
        free(values_css);
        free(vars_css);
        free(struct_css);
        free(compat_css);
        return NULL;
    }

    /* Streaming append: CSS_NEEDDATA is the normal "ok, more welcome". */
    err = css_stylesheet_append_data(sheet, (const uint8_t *) parse_css,
            parse_len);
    free(values_css);
    free(vars_css);
    free(struct_css);
    free(compat_css);
    if (err != CSS_OK && err != CSS_NEEDDATA) {
        css_stylesheet_destroy(sheet);
        return NULL;
    }

    err = css_stylesheet_data_done(sheet);
    if (err != CSS_OK && err != CSS_IMPORTS_PENDING) {
        css_stylesheet_destroy(sheet);
        return NULL;
    }
    if (out_done != NULL) {
        *out_done = err;
    }

    return sheet;
}

css_stylesheet *pcore_parse_css_recorded_vars(const char *css,
        unsigned int len, const char *url, PCoreResolveUrlFn resolve,
        void *resolve_pw, pcore_css_resolve_recorder *recorder,
        const pcore_css_doc_vars *doc_vars, css_error *out_done)
{
    return pcore_parse_css_mode(css, len, url, resolve, resolve_pw, false,
            recorder, doc_vars, out_done);
}

css_stylesheet *pcore_parse_css_recorded(const char *css, unsigned int len,
        const char *url, PCoreResolveUrlFn resolve, void *resolve_pw,
        pcore_css_resolve_recorder *recorder, css_error *out_done)
{
    return pcore_parse_css_mode(css, len, url, resolve, resolve_pw, false,
            recorder, NULL, out_done);
}

css_stylesheet *pcore_parse_css_internal(const char *css, unsigned int len,
        const char *url, PCoreResolveUrlFn resolve, void *resolve_pw,
        css_error *out_done)
{
    return pcore_parse_css_mode(css, len, url, resolve, resolve_pw, false,
            NULL, NULL, out_done);
}

css_stylesheet *pcore_parse_inline_css_vars(const char *css,
        unsigned int len, const char *url, PCoreResolveUrlFn resolve,
        void *resolve_pw, const pcore_css_doc_vars *doc_vars,
        css_error *out_done)
{
    return pcore_parse_css_mode(css, len, url, resolve, resolve_pw, true,
            NULL, doc_vars, out_done);
}

css_stylesheet *pcore_parse_inline_css_internal(const char *css,
        unsigned int len, const char *url, PCoreResolveUrlFn resolve,
        void *resolve_pw, css_error *out_done)
{
    return pcore_parse_css_mode(css, len, url, resolve, resolve_pw, true,
            NULL, NULL, out_done);
}

PCORE_API HANDLE PCore_ParseCSS(const char *css, unsigned int len,
                                const char *url)
{
    css_stylesheet *sheet;
    css_error done;

    sheet = pcore_parse_css_internal(css, len, url, NULL, NULL, &done);
    if (sheet == NULL) {
        return NULL;
    }
    if (done != CSS_OK) {
        css_stylesheet_destroy(sheet);
        return NULL;
    }

    return (HANDLE) sheet;
}

PCORE_API void PCore_FreeStylesheet(HANDLE hSheet)
{
    if (hSheet == NULL) {
        return;
    }
    css_stylesheet_destroy((css_stylesheet *) hSheet);
}
