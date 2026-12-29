/*
 * css_cache_tests.c - TEST 1393: positron_core cross-document parsed CSS cache
 *
 * Verifies exact-match cross-document reuse across distinct resolver pw
 * pointers, 1-byte CSS diff isolation, URL diff isolation, resolver-output
 * mismatch invalidation, @import fail-closed behavior, single-pass >16-slot
 * LRU eviction safety (deferred borrow destruction), PCore_Shutdown() clear,
 * and cold vs warm timing on a realistic ~100 KiB stylesheet.
 *
 * C89 only.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "positron_core.h"

static char g_t1393_err[320];
static char g_t1393_summary[320];

const char *test1393_css_cache_last_error(void)
{
    return g_t1393_err;
}

const char *test1393_css_cache_summary(void)
{
    return g_t1393_summary;
}

static void t1393_fail(const char *msg)
{
    _snprintf(g_t1393_err, sizeof(g_t1393_err) - 1, "%s", msg ? msg : "fail");
    g_t1393_err[sizeof(g_t1393_err) - 1] = '\0';
}

typedef struct t1393_ctx {
    const char *css_url;
    const char *css_body;
    int css_len;
    const char *import_url;
    const char *import_body;
    int import_len;
    const char *icon_prefix;
    int icon_resolves;
    int fetch_calls;
    char seen_img_url[256];
} t1393_ctx;

static int t1393_resolve(void *pw, const char *base, const char *ref,
        char *out, int cap)
{
    t1393_ctx *c = (t1393_ctx *) pw;
    (void) base;
    if (c == NULL || ref == NULL || out == NULL || cap <= 1) {
        return 1;
    }
    if (strcmp(ref, "icon.png") == 0) {
        c->icon_resolves++;
        _snprintf(out, (size_t) cap - 1, "%sicon.png",
                c->icon_prefix ? c->icon_prefix : "https://cdn-a.test/");
        out[cap - 1] = '\0';
        return 0;
    }
    if (strncmp(ref, "https://", 8) == 0) {
        _snprintf(out, (size_t) cap - 1, "%s", ref);
        out[cap - 1] = '\0';
        return 0;
    }
    _snprintf(out, (size_t) cap - 1, "https://css-cache.test/%s", ref);
    out[cap - 1] = '\0';
    return 0;
}

static int t1393_fetch(void *pw, const char *url, char **out_data, int *out_len)
{
    t1393_ctx *c = (t1393_ctx *) pw;
    const char *src = NULL;
    int len = 0;
    char *copy;

    if (c == NULL || url == NULL || out_data == NULL || out_len == NULL) {
        return 1;
    }
    c->fetch_calls++;
    if (c->css_url != NULL && strcmp(url, c->css_url) == 0) {
        src = c->css_body;
        len = c->css_len;
    } else if (c->import_url != NULL && strcmp(url, c->import_url) == 0) {
        src = c->import_body;
        len = c->import_len;
    } else {
        return 1;
    }
    copy = (char *) malloc((size_t) (len > 0 ? len : 1));
    if (copy == NULL) {
        return 1;
    }
    if (len > 0) {
        memcpy(copy, src, (size_t) len);
    } else {
        copy[0] = '\0';
    }
    *out_data = copy;
    *out_len = len;
    return 0;
}

static void t1393_free(void *pw, char *data)
{
    (void) pw;
    free(data);
}

static int t1393_img_fetch(void *pw, const char *url, char **out_data,
        int *out_len)
{
    t1393_ctx *c = (t1393_ctx *) pw;
    if (c != NULL && url != NULL && c->seen_img_url[0] == '\0') {
        _snprintf(c->seen_img_url, sizeof(c->seen_img_url) - 1, "%s", url);
        c->seen_img_url[sizeof(c->seen_img_url) - 1] = '\0';
    }
    if (out_data != NULL) {
        *out_data = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0;
    }
    return 1;
}

static int t1393_style_one(const char *html, const char *doc_url,
        t1393_ctx *ctx, unsigned long *out_h1, unsigned long *out_p)
{
    HANDLE doc;
    int ok = 0;
    int found = 0;
    int fetched = 0;

    doc = PCore_ParseHTML(html, (unsigned int) strlen(html));
    if (doc == NULL) {
        return 0;
    }
    if (PCore_StyleDocumentEx2(doc, NULL, doc_url, t1393_resolve,
            t1393_fetch, t1393_free, ctx) == 0) {
        ok = 1;
        if (out_h1 != NULL && PCore_NodeComputedColor(doc, "h1", out_h1) != 0) {
            ok = 0;
        }
        if (out_p != NULL && PCore_NodeComputedColor(doc, "p", out_p) != 0) {
            ok = 0;
        }
        if (ok) {
            (void) PCore_FetchImageResources(doc, t1393_img_fetch,
                    t1393_free, ctx, &found, &fetched);
        }
    }
    PCore_FreeDocument(doc);
    return ok;
}

typedef struct t1393_evict_ctx {
    int icon_resolves;
} t1393_evict_ctx;

static int t1393_evict_resolve(void *pw, const char *base, const char *ref,
        char *out, int cap)
{
    t1393_evict_ctx *c = (t1393_evict_ctx *) pw;
    (void) base;
    if (ref == NULL || out == NULL || cap <= 1) {
        return 1;
    }
    if (strcmp(ref, "icon.png") == 0) {
        if (c != NULL) {
            c->icon_resolves++;
        }
        _snprintf(out, (size_t) cap - 1, "https://evict.test/icon.png");
        out[cap - 1] = '\0';
        return 0;
    }
    _snprintf(out, (size_t) cap - 1, "https://evict.test/%s", ref);
    out[cap - 1] = '\0';
    return 0;
}

static int t1393_evict_fetch(void *pw, const char *url, char **out_data,
        int *out_len)
{
    char buf[256];
    char *copy;
    int idx = -1;
    int n;

    (void) pw;
    if (url == NULL || strncmp(url, "https://evict.test/s", 20) != 0) {
        return 1;
    }
    idx = atoi(url + 20);
    if (idx < 0 || idx > 16) {
        return 1;
    }
    if (idx == 0) {
        n = _snprintf(buf, sizeof(buf) - 1,
                "h1{color:#102030;background-image:url(icon.png)}"
                "div{background-image:url(icon.png)}"
                "span{background-image:url(icon.png)}");
    } else if (idx == 16) {
        n = _snprintf(buf, sizeof(buf) - 1,
                "p{color:#405060;background-image:url(icon.png)}"
                "div{background-image:url(icon.png)}"
                "span{background-image:url(icon.png)}");
    } else {
        n = _snprintf(buf, sizeof(buf) - 1,
                ".k%d{color:#%02x1122;background-image:url(icon.png)}"
                "div{background-image:url(icon.png)}"
                "span{background-image:url(icon.png)}", idx, idx + 16);
    }
    buf[sizeof(buf) - 1] = '\0';
    copy = (char *) malloc((size_t) n + 1);
    if (copy == NULL) {
        return 1;
    }
    memcpy(copy, buf, (size_t) n + 1);
    *out_data = copy;
    *out_len = n;
    return 0;
}

static int t1393_run_correctness(void)
{
    static const char HTML_SITE[] =
        "<!doctype html><html><head>"
        "<link rel=\"stylesheet\" href=\"site.css\">"
        "</head><body><h1>Title</h1><p>Body</p></body></html>";
    static const char HTML_SITE_B[] =
        "<!doctype html><html><head>"
        "<link rel=\"stylesheet\" href=\"site-b.css\">"
        "</head><body><h1>Title</h1><p>Body</p></body></html>";
    static const char CSS_A[] =
        "h1{color:#112233;background-image:url(icon.png)}"
        "p{color:#334455;background-image:url(icon.png)}"
        "body{background-image:url(icon.png)}";
    static const char CSS_A_DIFF[] =
        "h1{color:#112234;background-image:url(icon.png)}"
        "p{color:#334455;background-image:url(icon.png)}"
        "body{background-image:url(icon.png)}";
    static const char CSS_IMP_PARENT[] =
        "@import \"child.css\";"
        "h1{color:#778899;background-image:url(icon.png)}"
        "div{background-image:url(icon.png)}"
        "span{background-image:url(icon.png)}";
    static const char CSS_IMP_CHILD[] = "p{color:#445566;}";
    t1393_ctx c1, c2, c3, c4, c5, c6, c7, c8;
    unsigned long h1 = 0, p = 0;

    /* Phase 1: Doc 1 cold MISS (3 url() resolves), Doc 2 warm HIT (1 resolve) */
    memset(&c1, 0, sizeof(c1));
    c1.css_url = "https://css-cache.test/site.css";
    c1.css_body = CSS_A;
    c1.css_len = (int) sizeof(CSS_A) - 1;
    c1.icon_prefix = "https://cdn-a.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p1.html",
            &c1, &h1, &p) ||
            (h1 & 0x00ffffffUL) != 0x00112233UL ||
            c1.icon_resolves != 3 ||
            strcmp(c1.seen_img_url, "https://cdn-a.test/icon.png") != 0) {
        t1393_fail("phase1 doc1 cold miss failed");
        return 0;
    }

    memset(&c2, 0, sizeof(c2));
    c2.css_url = "https://css-cache.test/site.css";
    c2.css_body = CSS_A;
    c2.css_len = (int) sizeof(CSS_A) - 1;
    c2.icon_prefix = "https://cdn-a.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p2.html",
            &c2, &h1, &p) ||
            (h1 & 0x00ffffffUL) != 0x00112233UL ||
            c2.icon_resolves != 1 ||
            strcmp(c2.seen_img_url, "https://cdn-a.test/icon.png") != 0) {
        t1393_fail("phase1 doc2 cross-doc cache hit failed");
        return 0;
    }

    /* Phase 2: 1-byte CSS diff must MISS and apply new color */
    memset(&c3, 0, sizeof(c3));
    c3.css_url = "https://css-cache.test/site.css";
    c3.css_body = CSS_A_DIFF;
    c3.css_len = (int) sizeof(CSS_A_DIFF) - 1;
    c3.icon_prefix = "https://cdn-a.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p3.html",
            &c3, &h1, &p) ||
            (h1 & 0x00ffffffUL) != 0x00112234UL ||
            c3.icon_resolves != 3) {
        t1393_fail("phase2 1-byte CSS diff false hit");
        return 0;
    }

    /* Phase 3: URL diff with identical bytes must MISS */
    memset(&c4, 0, sizeof(c4));
    c4.css_url = "https://css-cache.test/site-b.css";
    c4.css_body = CSS_A;
    c4.css_len = (int) sizeof(CSS_A) - 1;
    c4.icon_prefix = "https://cdn-a.test/";
    if (!t1393_style_one(HTML_SITE_B, "https://css-cache.test/p4.html",
            &c4, &h1, &p) ||
            (h1 & 0x00ffffffUL) != 0x00112233UL ||
            c4.icon_resolves != 3) {
        t1393_fail("phase3 URL diff false hit");
        return 0;
    }

    /* Phase 4: Resolver output diff (redirect/runtime-app) must MISS, then HIT */
    memset(&c5, 0, sizeof(c5));
    c5.css_url = "https://css-cache.test/site.css";
    c5.css_body = CSS_A;
    c5.css_len = (int) sizeof(CSS_A) - 1;
    c5.icon_prefix = "https://cdn-b.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p5.html",
            &c5, &h1, &p) ||
            c5.icon_resolves != 4 ||
            strcmp(c5.seen_img_url, "https://cdn-b.test/icon.png") != 0) {
        t1393_fail("phase4 resolver mismatch invalidation failed");
        return 0;
    }
    memset(&c6, 0, sizeof(c6));
    c6.css_url = "https://css-cache.test/site.css";
    c6.css_body = CSS_A;
    c6.css_len = (int) sizeof(CSS_A) - 1;
    c6.icon_prefix = "https://cdn-b.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p6.html",
            &c6, &h1, &p) ||
            c6.icon_resolves > 2 ||
            strcmp(c6.seen_img_url, "https://cdn-b.test/icon.png") != 0) {
        t1393_fail("phase4 second resolver-b hit failed");
        return 0;
    }

    /* Phase 5: @import stylesheet never globally cached as CSS_OK */
    memset(&c7, 0, sizeof(c7));
    c7.css_url = "https://css-cache.test/site.css";
    c7.css_body = CSS_IMP_PARENT;
    c7.css_len = (int) sizeof(CSS_IMP_PARENT) - 1;
    c7.import_url = "https://css-cache.test/child.css";
    c7.import_body = CSS_IMP_CHILD;
    c7.import_len = (int) sizeof(CSS_IMP_CHILD) - 1;
    c7.icon_prefix = "https://cdn-a.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p7.html",
            &c7, &h1, &p) ||
            (h1 & 0x00ffffffUL) != 0x00778899UL ||
            (p & 0x00ffffffUL) != 0x00445566UL) {
        t1393_fail("phase5 @import doc1 failed");
        return 0;
    }
    memset(&c8, 0, sizeof(c8));
    c8.css_url = "https://css-cache.test/site.css";
    c8.css_body = CSS_IMP_PARENT;
    c8.css_len = (int) sizeof(CSS_IMP_PARENT) - 1;
    c8.import_url = "https://css-cache.test/child.css";
    c8.import_body = CSS_IMP_CHILD;
    c8.import_len = (int) sizeof(CSS_IMP_CHILD) - 1;
    c8.icon_prefix = "https://cdn-a.test/";
    if (!t1393_style_one(HTML_SITE, "https://css-cache.test/p8.html",
            &c8, &h1, &p) ||
            (h1 & 0x00ffffffUL) != 0x00778899UL ||
            (p & 0x00ffffffUL) != 0x00445566UL ||
            c8.icon_resolves != 3) {
        t1393_fail("phase5 @import doc2 fail-closed failed");
        return 0;
    }
    return 1;
}

static int t1393_run_eviction_and_shutdown(void)
{
    char html[2048];
    int pos = 0;
    int i;
    HANDLE doc;
    t1393_evict_ctx ev;
    unsigned long h1 = 0;
    unsigned long p = 0;
    static const char HTML_S0[] =
        "<!doctype html><html><head><link rel=\"stylesheet\" href=\"s0.css\">"
        "</head><body><h1>A</h1></body></html>";
    static const char HTML_S16[] =
        "<!doctype html><html><head><link rel=\"stylesheet\" href=\"s16.css\">"
        "</head><body><p>B</p></body></html>";

    /* Phase 6: Single-pass 17-sheet eviction (exercises borrow_refs > 0) */
    pos += _snprintf(html + pos, sizeof(html) - (size_t) pos - 1,
            "<!doctype html><html><head>");
    for (i = 0; i <= 16; i++) {
        pos += _snprintf(html + pos, sizeof(html) - (size_t) pos - 1,
                "<link rel=\"stylesheet\" href=\"s%d.css\">", i);
    }
    pos += _snprintf(html + pos, sizeof(html) - (size_t) pos - 1,
            "</head><body><h1>A</h1><p>B</p></body></html>");
    html[sizeof(html) - 1] = '\0';

    memset(&ev, 0, sizeof(ev));
    doc = PCore_ParseHTML(html, (unsigned int) strlen(html));
    if (doc == NULL) {
        t1393_fail("phase6 parse 17-sheet html failed");
        return 0;
    }
    if (PCore_StyleDocumentEx2(doc, NULL, "https://evict.test/all.html",
            t1393_evict_resolve, t1393_evict_fetch, t1393_free, &ev) != 0 ||
            PCore_NodeComputedColor(doc, "h1", &h1) != 0 ||
            PCore_NodeComputedColor(doc, "p", &p) != 0 ||
            (h1 & 0x00ffffffUL) != 0x00102030UL ||
            (p & 0x00ffffffUL) != 0x00405060UL) {
        PCore_FreeDocument(doc);
        t1393_fail("phase6 17-sheet style/colors failed");
        return 0;
    }
    PCore_FreeDocument(doc);

    /* s0.css was LRU-evicted by s16.css -> MISS (3 resolves) */
    memset(&ev, 0, sizeof(ev));
    doc = PCore_ParseHTML(HTML_S0, (unsigned int) sizeof(HTML_S0) - 1);
    if (doc == NULL ||
            PCore_StyleDocumentEx2(doc, NULL, "https://evict.test/c0.html",
            t1393_evict_resolve, t1393_evict_fetch, t1393_free, &ev) != 0 ||
            ev.icon_resolves != 3) {
        if (doc != NULL) PCore_FreeDocument(doc);
        t1393_fail("phase6 s0.css expected LRU eviction miss");
        return 0;
    }
    PCore_FreeDocument(doc);

    /* s16.css is still cached -> HIT (1 resolve) */
    memset(&ev, 0, sizeof(ev));
    doc = PCore_ParseHTML(HTML_S16, (unsigned int) sizeof(HTML_S16) - 1);
    if (doc == NULL ||
            PCore_StyleDocumentEx2(doc, NULL, "https://evict.test/c16.html",
            t1393_evict_resolve, t1393_evict_fetch, t1393_free, &ev) != 0 ||
            ev.icon_resolves != 1) {
        if (doc != NULL) PCore_FreeDocument(doc);
        t1393_fail("phase6 s16.css expected resident cache hit");
        return 0;
    }
    PCore_FreeDocument(doc);

    /* Phase 7a: PCore_TrimCaches() clears global CSS cache without shutdown */
    PCore_TrimCaches();
    memset(&ev, 0, sizeof(ev));
    doc = PCore_ParseHTML(HTML_S16, (unsigned int) sizeof(HTML_S16) - 1);
    if (doc == NULL ||
            PCore_StyleDocumentEx2(doc, NULL, "https://evict.test/c16t.html",
            t1393_evict_resolve, t1393_evict_fetch, t1393_free, &ev) != 0 ||
            ev.icon_resolves != 3) {
        if (doc != NULL) PCore_FreeDocument(doc);
        t1393_fail("phase7a s16.css expected miss after PCore_TrimCaches");
        return 0;
    }
    PCore_FreeDocument(doc);

    /* Phase 7b: PCore_Shutdown() + PCore_Init() clears global CSS cache */
    PCore_Shutdown();
    if (PCore_Init() != 0) {
        t1393_fail("phase7 PCore_Init after PCore_Shutdown failed");
        return 0;
    }
    memset(&ev, 0, sizeof(ev));
    doc = PCore_ParseHTML(HTML_S16, (unsigned int) sizeof(HTML_S16) - 1);
    if (doc == NULL ||
            PCore_StyleDocumentEx2(doc, NULL, "https://evict.test/c16b.html",
            t1393_evict_resolve, t1393_evict_fetch, t1393_free, &ev) != 0 ||
            ev.icon_resolves != 3) {
        if (doc != NULL) PCore_FreeDocument(doc);
        t1393_fail("phase7 s16.css expected miss after PCore_Shutdown");
        return 0;
    }
    PCore_FreeDocument(doc);
    return 1;
}

static int t1393_run_large_timing(unsigned long *out_cold_ms,
        unsigned long *out_warm5_ms, int *out_css_bytes)
{
    static const char HTML_BIG[] =
        "<!doctype html><html><head>"
        "<link rel=\"stylesheet\" href=\"big.css\">"
        "</head><body><h1>Big</h1><p class=\"cls-1599\">Tail</p></body></html>";
    char *big_css;
    size_t cap = 115000;
    size_t pos = 0;
    int i;
    DWORD t0, t1;
    unsigned long h1 = 0;
    t1393_ctx ctx;

    big_css = (char *) malloc(cap);
    if (big_css == NULL) {
        t1393_fail("phase8 malloc big_css failed");
        return 0;
    }
    pos += (size_t) _snprintf(big_css + pos, cap - pos - 1,
            ":root{--brand:#2266aa;}"
            "body{background-image:url(icon.png)}"
            "div{background-image:url(icon.png)}"
            "span{background-image:url(icon.png)}");
    for (i = 0; i < 1600 && pos + 80 < cap; i++) {
        pos += (size_t) _snprintf(big_css + pos, cap - pos - 1,
                ".cls-%04d{margin:4px 8px;padding:2px 6px;color:var(--brand);}\n",
                i);
    }
    pos += (size_t) _snprintf(big_css + pos, cap - pos - 1,
            "h1{color:var(--brand);}\n");
    big_css[pos] = '\0';

    memset(&ctx, 0, sizeof(ctx));
    ctx.css_url = "https://css-cache.test/big.css";
    ctx.css_body = big_css;
    ctx.css_len = (int) pos;
    ctx.icon_prefix = "https://cdn-a.test/";
    t0 = GetTickCount();
    if (!t1393_style_one(HTML_BIG, "https://css-cache.test/big0.html",
            &ctx, &h1, NULL) ||
            (h1 & 0x00ffffffUL) != 0x002266aaUL ||
            ctx.icon_resolves != 3) {
        free(big_css);
        t1393_fail("phase8 cold ~100KiB CSS failed");
        return 0;
    }
    t1 = GetTickCount();
    *out_cold_ms = (unsigned long) (t1 - t0);

    t0 = GetTickCount();
    for (i = 0; i < 5; i++) {
        char doc_url[64];
        _snprintf(doc_url, sizeof(doc_url) - 1,
                "https://css-cache.test/big%d.html", i + 1);
        doc_url[sizeof(doc_url) - 1] = '\0';
        memset(&ctx, 0, sizeof(ctx));
        ctx.css_url = "https://css-cache.test/big.css";
        ctx.css_body = big_css;
        ctx.css_len = (int) pos;
        ctx.icon_prefix = "https://cdn-a.test/";
        if (!t1393_style_one(HTML_BIG, doc_url, &ctx, &h1, NULL) ||
                (h1 & 0x00ffffffUL) != 0x002266aaUL ||
                ctx.icon_resolves != 1) {
            free(big_css);
            t1393_fail("phase8 warm ~100KiB CSS hit failed");
            return 0;
        }
    }
    t1 = GetTickCount();
    *out_warm5_ms = (unsigned long) (t1 - t0);
    *out_css_bytes = (int) pos;
    free(big_css);
    return 1;
}

static int t1393_run_heavy_vars(void)
{
    static const char HTML[] =
        "<!doctype html><html><head><link rel='stylesheet' href='vars.css'>"
        "</head><body><h1>A</h1><p>B</p><span>C</span><h2>D</h2>"
        "<h3>E</h3><h4>J</h4><h5>K</h5><em>F</em><strong>G</strong><i>H</i>"
        "<div data-batch-a-69='ready'>I</div>"
        "</body></html>";
    static const char *tags[] = {"h1", "p", "span", "h2", "h3", "em",
            "strong", "i", "div", "h4", "h5"};
    static const unsigned long colors[] = {0xff123456UL, 0xff112233UL,
            0xff445566UL, 0xff778899UL, 0xff112233UL, 0xff102030UL,
            0xff203040UL, 0xff445566UL, 0xff010203UL, 0xffabcdefUL,
            0xfffedcbaUL};
    char *css;
    char *changed;
    size_t pos = 0;
    size_t cap = 32768U;
    t1393_ctx ctx;
    HANDLE doc = NULL;
    unsigned long color = 0;
    unsigned long expected;
    int pass;
    int j;
    int ok = 0;

    css = (char *) malloc(cap);
    if (css == NULL) {
        t1393_fail("heavy-vars allocation failed");
        return 0;
    }
    pos += (size_t) _snprintf(css + pos, cap - pos, ":root{");
    for (j = 0; j < 320; j++) {
        pos += (size_t) _snprintf(css + pos, cap - pos,
                "--v%d:#000000;", j);
    }
    pos += (size_t) _snprintf(css + pos, cap - pos,
            "--v319:#123456;--Foo:#112233;--foo:#445566;"
            "--nested:var(--v319);--a:var(--b);--b:var(--a);}"
            "body{background-image:url(icon.png)}"
            "div{background-image:url(icon.png)}"
            "span{background-image:url(icon.png)}"
            "@layer tokens{@supports (color:red){"
            "h1{color:var(--nested)}p{color:var(--Foo)}"
            "span{color:var(--foo)}"
            "h2{--Foo:#778899;--local:#abcdef;color:var(--Foo)}"
            "h3{color:var(--Foo)}em{color:var(--local,#102030)}"
            "h4{--local:#abcdef;color:var(--local)}"
            "h5{--local:#fedcba;color:var(--local)}"
            "strong{color:var(--a,#203040)}"
            "i{color:var(--missing,var(--foo))}"
            "div{color:rgb(1 2 3)}}}");
    /* More distinct names than the pass-local select cache can hold. */
    for (j = 0; j < 70; j++) {
        pos += (size_t) _snprintf(css + pos, cap - pos,
                "[data-batch-a-%d]{color:#ffffff}", j);
    }
    pos += (size_t) _snprintf(css + pos, cap - pos,
            "[data-batch-a-69='ready']{color:rgb(1 2 3)}");
    changed = strstr(css, "--v319:#123456");
    if (changed == NULL || pos >= cap) {
        t1393_fail("heavy-vars fixture construction failed");
        goto cleanup;
    }
    for (pass = 0; pass < 4; pass++) {
        if (pass == 2) { changed[8] = '6'; }
        memset(&ctx, 0, sizeof(ctx));
        ctx.css_url = "https://css-cache.test/vars.css";
        ctx.css_body = css;
        ctx.css_len = (int) pos;
        doc = PCore_ParseHTML(HTML, (unsigned int) sizeof(HTML) - 1U);
        if (doc == NULL || PCore_StyleDocumentEx2(doc, NULL,
                "https://css-cache.test/vars.html", t1393_resolve,
                t1393_fetch, t1393_free, &ctx) != 0 ||
                ctx.icon_resolves != ((pass & 1) ? 1 : 3)) {
            t1393_fail("heavy-vars cold/hit/1-byte-miss selection failed");
            goto cleanup;
        }
        for (j = 0; j < (int) (sizeof(colors) / sizeof(colors[0])); j++) {
            expected = (j == 0 && pass >= 2) ? 0xff623456UL : colors[j];
            if (PCore_NodeComputedColor(doc, tags[j], &color) != 0 ||
                    color != expected) {
                _snprintf(g_t1393_err, sizeof(g_t1393_err) - 1,
                        "heavy-vars pass=%d tag=%s color=%08lx want=%08lx",
                        pass, tags[j], color, expected);
                goto cleanup;
            }
        }
        PCore_FreeDocument(doc);
        doc = NULL;
    }
    ok = 1;
cleanup:
    if (doc != NULL) { PCore_FreeDocument(doc); }
    free(css);
    return ok;
}

static int t1393_run_inline_transaction(void)
{
    static const char repeated[] =
        "color:var(--ink);background-image:url(icon.png);broken:???";
    char *html;
    size_t pos;
    HANDLE doc = NULL;
    t1393_ctx ctx;
    unsigned long color;
    int i;
    int pass;
    int ok = 0;

    html = (char *) malloc(65536U);
    if (html == NULL) {
        t1393_fail("inline transaction fixture allocation failed");
        return 0;
    }
    pos = (size_t) _snprintf(html, 65536U,
            "<!doctype html><html><head><style>:root{--ink:#123456}"
            "p:before{content:'before';color:inherit}"
            "p:after{content:'after';color:inherit}</style></head><body>"
            "<h1 id='changed' style='%s'>first</h1>", repeated);
    for (i = 0; i < 200; i++) {
        pos += (size_t) _snprintf(html + pos, 65536U - pos,
                "<p style='%s'>repeat</p>", repeated);
    }
    /* 150 distinct keys, each repeated: 127 cache, 23 fall back twice. */
    for (i = 0; i < 150; i++) {
        pos += (size_t) _snprintf(html + pos, 65536U - pos,
                "<div style='color:#334455;width:%dpx;"
                "background-image:url(icon.png)'>a</div>"
                "<div style='color:#334455;width:%dpx;"
                "background-image:url(icon.png)'>b</div>", i + 1, i + 1);
    }
    pos += (size_t) _snprintf(html + pos, 65536U - pos,
            "<h2 style='%s'>last</h2><i style='nonsense:???'>invalid</i>"
            "<i style='nonsense:???'>invalid</i></body></html>", repeated);
    doc = PCore_ParseHTML(html, (unsigned int) pos);
    if (doc == NULL) { goto cleanup; }
    for (pass = 0; pass < 3; pass++) {
        memset(&ctx, 0, sizeof(ctx));
        ctx.icon_prefix = pass == 2 ? "https://cdn-b.test/" : "https://cdn-a.test/";
        if (pass == 1 && PCore_NodeSetAttributeById(doc, "changed", "style",
                "color:#abcdef") != 0) { goto cleanup; }
        if (pass == 2 && PCore_NodeSetAttributeById(doc, "changed", "style",
                repeated) != 0) { goto cleanup; }
        if (PCore_StyleDocumentEx2(doc, NULL, "https://css-cache.test/inline.html",
                t1393_resolve, NULL, NULL, &ctx) != 0 ||
                ctx.icon_resolves != (pass == 1 ? 175 : 174) ||
                PCore_NodeComputedColor(doc, "h1", &color) != 0 ||
                color != (pass == 1 ? 0xffabcdefUL : 0xff123456UL) ||
                PCore_NodeComputedColor(doc, "p", &color) != 0 ||
                color != 0xff123456UL ||
                PCore_NodeComputedColor(doc, "h2", &color) != 0 ||
                color != 0xff123456UL ||
                PCore_NodeComputedColor(doc, "div", &color) != 0 ||
                color != 0xff334455UL || PCore_LayoutDocument(doc, 240, 320) != 0) {
            _snprintf(g_t1393_err, sizeof(g_t1393_err) - 1,
                    "inline transaction pass=%d resolves=%d",
                    pass, ctx.icon_resolves);
            goto cleanup;
        }
    }
    ok = 1;
cleanup:
    if (!ok && g_t1393_err[0] == '\0') {
        t1393_fail("inline transaction parse/mutation failed");
    }
    if (doc != NULL) { PCore_FreeDocument(doc); }
    free(html);
    return ok;
}

BOOL test1393_css_cache_contract(void)
{
    unsigned long cold_ms = 0;
    unsigned long warm5_ms = 0;
    int css_bytes = 0;

    g_t1393_err[0] = '\0';
    g_t1393_summary[0] = '\0';

    if (!t1393_run_correctness()) {
        return FALSE;
    }
    if (!t1393_run_eviction_and_shutdown()) {
        return FALSE;
    }
    if (!t1393_run_heavy_vars()) {
        return FALSE;
    }
    if (!t1393_run_inline_transaction()) {
        return FALSE;
    }
    if (!t1393_run_large_timing(&cold_ms, &warm5_ms, &css_bytes)) {
        return FALSE;
    }
    _snprintf(g_t1393_summary, sizeof(g_t1393_summary) - 1,
            "Cross-doc CSS cache OK (exact hit/1B diff/URL diff/resolver diff/"
            "@import/17-sheet eviction/shutdown/320-vars/inline-pass; %dB CSS cold=%lums 5x_warm=%lums)",
            css_bytes, cold_ms, warm5_ms);
    g_t1393_summary[sizeof(g_t1393_summary) - 1] = '\0';
    return TRUE;
}
