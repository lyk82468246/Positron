/* Public Core consumer fixtures: no private layout/font implementation. */
#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "positron_core.h"
#include "positron_http.h"
#include "positron_browser.h"
#include "positron_image.h"

static char g_wrap_error[256];
static const char g_wrap_url[] =
        "https://www.iana.org/help/example-domains";
static const char g_wrap_query[] =
        "https://www.iana.org/help/example-domains?query="
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char g_wrap_title[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
static const char g_wrap_unicode[] =
        "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80"
        "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80"
        "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80"
        "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80"
        "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80"
        "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80";
static const char g_wrap_english[] =
        "Small words fit on ordinary lines without being cut in half.";

static int wrap_relation(HANDLE doc, unsigned int relation,
        unsigned int index, int *number)
{
    return PCore_NodeRelationById(doc, "text", relation, index,
            NULL, 0, NULL, number) == 0;
}

static int wrap_case(const char *text, const char *rule,
        int expected_wrap, int shrink_to_fit, int dpi,
        int *height_out, int *width_out)
{
    HANDLE doc;
    HANDLE sheet;
    HDC screen;
    HDC dc;
    HBITMAP bitmap;
    HBITMAP old;
    char html[2048];
    char css[1024];
    char actual[512];
    char href[128];
    int bytes;
    int pass;
    int count;
    int i;
    int width;
    int height;
    int container_height;
    int container_width;
    int ok;
    static const int widths[] = { 128, 224, 128 };

    doc = sheet = NULL;
    screen = dc = NULL;
    bitmap = old = NULL;
    ok = 0;
    pass = -1;
    count = container_height = container_width = -1;
    width = 0;
    _snprintf(html, sizeof(html) - 1,
            "<!doctype html><html><body><div id='container'>"
            "<a id='text' href='%s'>%s</a></div></body></html>",
            g_wrap_url, text);
    _snprintf(css, sizeof(css) - 1,
            "html,body{margin:0;padding:0;background:white}"
            "body{font:16px sans-serif;line-height:24px}"
            "#container{margin:0;padding:0;%s%s}"
            "a{color:black;text-decoration:none}",
            shrink_to_fit ? "display:inline-block;" : "", rule);
    doc = PCore_ParseHTML(html, (int) strlen(html));
    sheet = PCore_ParseCSS(css, (int) strlen(css),
            "https://positron.local/text-wrap.css");
    if (doc == NULL || sheet == NULL) { goto cleanup; }
    screen = GetDC(NULL);
    dc = screen != NULL ? CreateCompatibleDC(screen) : NULL;
    bitmap = screen != NULL ? CreateCompatibleBitmap(screen,
            MulDiv(256, dpi, 96), MulDiv(256, dpi, 96)) : NULL;
    if (dc == NULL || bitmap == NULL) { goto cleanup; }
    old = (HBITMAP) SelectObject(dc, bitmap);
    for (pass = 0; pass < 3; pass++) {
        RECT rect;
        width = MulDiv(widths[pass], dpi, 96);
        height = MulDiv(256, dpi, 96);
        PCore_SetDeviceViewport(width, height, dpi);
        if (PCore_StyleDocument(doc, sheet) != 0 ||
                PCore_LayoutDocument(doc, width, height) != 0 ||
                PCore_NodeTextContentById(doc, "text", actual,
                sizeof(actual), &bytes) != 0 || strcmp(actual, text) != 0 ||
                !wrap_relation(doc, PCORE_NODE_RELATION_LAYOUT_FRAGMENT_COUNT,
                0, &count) || count <= 0 ||
                PCore_FragmentInfoById(doc, "container", NULL, NULL,
                &container_width, &container_height) != 0) {
            goto cleanup;
        }
        if (expected_wrap == 1 && (PCore_DocumentWidth(doc) > width ||
                container_height <= 24 || count < 2)) { goto cleanup; }
        /* NetSurf can place empty inline decoration lines around an
         * overflowing anchor. Assert one text fragment and overflow, not
         * a fabricated 24px total height for that legacy path. */
        if (expected_wrap == 0 && (count != 1 ||
                PCore_DocumentWidth(doc) <= width)) { goto cleanup; }
        SetRect(&rect, 0, 0, width, height);
        FillRect(dc, &rect, (HBRUSH) GetStockObject(WHITE_BRUSH));
        PCore_PaintDocument(doc, dc, 0, 0);
        for (i = 0; i < count; i++) {
            int x;
            int y;
            int w;
            int h;
            int px;
            int py;
            int hit;
            int ink;
            if (!wrap_relation(doc, PCORE_NODE_RELATION_LAYOUT_FRAGMENT_X_AT,
                    i, &x) || !wrap_relation(doc,
                    PCORE_NODE_RELATION_LAYOUT_FRAGMENT_Y_AT, i, &y) ||
                    !wrap_relation(doc,
                    PCORE_NODE_RELATION_LAYOUT_FRAGMENT_WIDTH_AT, i, &w) ||
                    !wrap_relation(doc,
                    PCORE_NODE_RELATION_LAYOUT_FRAGMENT_HEIGHT_AT, i, &h)) {
                goto cleanup;
            }
            if (w == 0 || h == 0) { continue; }
            if (expected_wrap == 1 &&
                    (x < 0 || x + w > widths[pass] || w <= 0)) {
                goto cleanup;
            }
            px = MulDiv(x + w / 2, dpi, 96);
            py = MulDiv(y + h / 2, dpi, 96);
            hit = PCore_LinkAt(doc, px, py, href, sizeof(href));
            if (hit != 1 || strcmp(href, g_wrap_url) != 0) { goto cleanup; }
            /* Every visible text fragment must actually paint ink inside its
             * projected rectangle. No golden font-specific glyph widths. */
            ink = 0;
            if (y + h < 256 && x + w <= widths[pass]) {
                for (py = MulDiv(y, dpi, 96);
                        py < MulDiv(y + h, dpi, 96) && !ink; py++) {
                    for (px = MulDiv(x, dpi, 96);
                            px < MulDiv(x + w, dpi, 96); px++) {
                        COLORREF pixel;
                        pixel = GetPixel(dc, px, py);
                        if (pixel != CLR_INVALID && pixel != RGB(255,255,255)) {
                            ink = 1;
                            break;
                        }
                    }
                }
                if (!ink) { goto cleanup; }
            }
        }
        if (pass == 0) {
            *height_out = container_height;
            *width_out = container_width;
        } else if (pass == 2 && (*height_out != container_height ||
                *width_out != container_width)) {
            goto cleanup; /* narrow -> wide -> narrow must be reproducible */
        }
    }
    ok = 1;
cleanup:
    if (!ok) {
        _snprintf(g_wrap_error, sizeof(g_wrap_error) - 1,
                "dpi=%d pass=%d exp=%d shrink=%d page=%d view=%d "
                "box=%dx%d count=%d text=%u rule=%s", dpi, pass,
                expected_wrap, shrink_to_fit,
                doc != NULL ? PCore_DocumentWidth(doc) : -1, width,
                container_width, container_height, count,
                (unsigned int) strlen(text), rule);
    }
    if (old != NULL) { SelectObject(dc, old); }
    if (bitmap != NULL) { DeleteObject(bitmap); }
    if (dc != NULL) { DeleteDC(dc); }
    if (screen != NULL) { ReleaseDC(NULL, screen); }
    if (doc != NULL) { PCore_FreeDocument(doc); }
    if (sheet != NULL) { PCore_FreeStylesheet(sheet); }
    PCore_SetViewport(320, 240, 96);
    return ok;
}

static int wrap_cluster_case(const char *text, int dpi)
{
    HANDLE doc;
    HANDLE sheet;
    char html[512];
    char actual[256];
    int bytes;
    int count;
    int ok;
    static const char css[] =
            "html,body{margin:0;padding:0}"
            "body{font:16px sans-serif;line-height:24px;overflow-wrap:break-word}";
    _snprintf(html, sizeof(html) - 1,
            "<html><body><a id='text' href='#x'>%s</a></body></html>", text);
    PCore_SetDeviceViewport(MulDiv(8, dpi, 96), MulDiv(256, dpi, 96), dpi);
    doc = PCore_ParseHTML(html, (int) strlen(html));
    sheet = PCore_ParseCSS(css, sizeof(css) - 1,
            "https://positron.local/clusters.css");
    ok = doc != NULL && sheet != NULL &&
            PCore_StyleDocument(doc, sheet) == 0 &&
            PCore_LayoutDocument(doc, MulDiv(8, dpi, 96),
            MulDiv(256, dpi, 96)) == 0 &&
            wrap_relation(doc, PCORE_NODE_RELATION_LAYOUT_FRAGMENT_COUNT,
            0, &count) && count == 3 &&
            PCore_NodeTextContentById(doc, "text", actual, sizeof(actual),
            &bytes) == 0 && strcmp(actual, text) == 0;
    if (doc != NULL) { PCore_FreeDocument(doc); }
    if (sheet != NULL) { PCore_FreeStylesheet(sheet); }
    PCore_SetViewport(320, 240, 96);
    if (!ok) {
        _snprintf(g_wrap_error, sizeof(g_wrap_error) - 1,
                "tiny viewport scalar/cluster progress failed dpi=%d", dpi);
    }
    return ok;
}

BOOL test1345_core_text_wrap_contract(void)
{
    static const int dpis[] = { 96, 128, 192 };
    static const char *rules[] = {
        "overflow-wrap:break-word;", "word-wrap:break-word;",
        "overflow-wrap:normal;word-wrap:break-word;",
        "word-wrap:normal;overflow-wrap:BREAK-WORD;",
        "overflow-wrap:break-word!important;word-wrap:normal;",
        "overflow-wrap:break-word;white-space:pre-wrap;",
        "overflow-wrap:break-word;white-space:pre-line;"
    };
    int dpi;
    int index;
    int h;
    int w;
    int h_other;
    int w_other;
    g_wrap_error[0] = '\0';
    for (dpi = 0; dpi < 3; dpi++) {
        if (!wrap_case(g_wrap_url, "", 0, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_url, "overflow-wrap:anywhere;", 0, 0,
                dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_url, "overflow-wrap:break-word;word-wrap:normal;",
                0, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_url, "overflow-wrap:break-word;white-space:nowrap;",
                0, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_url, "overflow-wrap:break-word;white-space:pre;",
                0, 0, dpis[dpi], &h, &w)) { return FALSE; }
        for (index = 0; index < sizeof(rules) / sizeof(rules[0]); index++) {
            if (!wrap_case(g_wrap_url, rules[index], 1, 0,
                    dpis[dpi], &h, &w)) { return FALSE; }
        }
        if (!wrap_case(g_wrap_query, rules[0], 1, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_title, rules[0], 1, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_unicode, rules[0], 1, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_english, "", -1, 0, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_english, rules[0], -1, 0, dpis[dpi],
                &h_other, &w_other)) { return FALSE; }
        if (h != h_other || w != w_other) {
            strcpy(g_wrap_error, "ordinary space wrapping changed");
            return FALSE;
        }
        /* break-word must not reduce min-content/shrink-to-fit width. */
        if (!wrap_case(g_wrap_url, "", 0, 1, dpis[dpi], &h, &w) ||
                !wrap_case(g_wrap_url, rules[0], 0, 1, dpis[dpi],
                &h_other, &w_other)) { return FALSE; }
        if (w != w_other || h != h_other) {
            strcpy(g_wrap_error, "break-word changed intrinsic width");
            return FALSE;
        }
        if (!wrap_cluster_case("A\xcc\x81" "A\xcc\x81" "A\xcc\x81",
                dpis[dpi]) ||
                !wrap_cluster_case("\xf0\xa0\x80\x80\xf0\xa0\x80\x80"
                "\xf0\xa0\x80\x80", dpis[dpi]) ||
                !wrap_cluster_case("\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9"
                "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9"
                "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9", dpis[dpi]) ||
                !wrap_cluster_case("\xf0\x9f\x87\xba\xf0\x9f\x87\xb8"
                "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8"
                "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8", dpis[dpi])) {
            return FALSE;
        }
    }
    return TRUE;
}

const char *test1345_core_text_wrap_last_error(void)
{
    g_wrap_error[sizeof(g_wrap_error) - 1] = '\0';
    return g_wrap_error;
}

static char g_compat1396_error[256];

static int compat1396_rect(HANDLE doc, const char *id,
        int *x, int *y, int *w, int *h)
{
    int rx = 0, ry = 0, rw = 0, rh = 0;
    if (PCore_NodeRelationById(doc, id, PCORE_NODE_RELATION_LAYOUT_RECT_X, 0, NULL, 0, NULL, &rx) != 0 ||
            PCore_NodeRelationById(doc, id, PCORE_NODE_RELATION_LAYOUT_RECT_Y, 0, NULL, 0, NULL, &ry) != 0 ||
            PCore_NodeRelationById(doc, id, PCORE_NODE_RELATION_LAYOUT_RECT_WIDTH, 0, NULL, 0, NULL, &rw) != 0 ||
            PCore_NodeRelationById(doc, id, PCORE_NODE_RELATION_LAYOUT_RECT_HEIGHT, 0, NULL, 0, NULL, &rh) != 0) {
        return 0;
    }
    if (x) { *x = rx; }
    if (y) { *y = ry; }
    if (w) { *w = rw; }
    if (h) { *h = rh; }
    return 1;
}

static int compat1396_big_css_fetch(void *pw, const char *url,
        char **out_data, int *out_len)
{
    int *calls = (int *) pw;
    size_t cap = 310000;
    char *buf;
    size_t pos = 0;

    if (url == NULL || strcmp(url, "big300k.css") != 0) {
        return 1;
    }
    buf = (char *) malloc(cap);
    if (buf == NULL) {
        return 1;
    }
    while (pos + 64 < 300000) {
        memcpy(buf + pos, "/* pad pad pad pad pad pad pad pad pad pad pad pad pad pad */\n", 62);
        pos += 62;
    }
    pos += (size_t) _snprintf(buf + pos, cap - pos - 1,
            "#big_ok{inline-size:77px;block-size:14px;}\n");
    buf[pos] = '\0';
    if (calls != NULL) { (*calls)++; }
    *out_data = buf;
    *out_len = (int) pos;
    return 0;
}

static void compat1396_big_css_free(void *pw, char *data)
{
    (void) pw;
    free(data);
}

static int compat1396_fetch_r6(void *pw, const char *url,
        char **out_data, int *out_len)
{
    int *calls = (int *) pw;
    static const char k_bom_css[] =
        "\xef\xbb\xbf:root{--r6-w:66px;}#bom_box{width:var(--r6-w);height:12px;}";
    char *copy;

    if (calls != NULL) {
        (*calls)++;
    }
    if (url != NULL && strstr(url, "bom.css") != NULL) {
        copy = (char *) malloc(sizeof(k_bom_css) - 1);
        if (copy == NULL) {
            return 1;
        }
        memcpy(copy, k_bom_css, sizeof(k_bom_css) - 1);
        *out_data = copy;
        *out_len = (int) (sizeof(k_bom_css) - 1);
        return 0;
    }
    copy = (char *) malloc(8);
    if (copy == NULL) {
        return 1;
    }
    memcpy(copy, "var x=1;", 8);
    *out_data = copy;
    *out_len = 8;
    return 0;
}

static void compat1396_free_r6(void *pw, char *data)
{
    (void) pw;
    free(data);
}

static const unsigned char g_compat1396_webp_vp8l_red[38] = {
    0x52, 0x49, 0x46, 0x46, 0x1e, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50,
    0x56, 0x50, 0x38, 0x4c, 0x11, 0x00, 0x00, 0x00, 0x2f, 0x03, 0xc0, 0x00,
    0x00, 0x07, 0x50, 0x94, 0x72, 0xd7, 0xa3, 0xff, 0x81, 0x88, 0xe8, 0x7f,
    0x00, 0x00
};

static const unsigned char g_compat1396_webp_vp8_blue[72] = {
    0x52, 0x49, 0x46, 0x46, 0x40, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50,
    0x56, 0x50, 0x38, 0x20, 0x34, 0x00, 0x00, 0x00, 0xd0, 0x01, 0x00, 0x9d,
    0x01, 0x2a, 0x04, 0x00, 0x04, 0x00, 0x00, 0xc0, 0x12, 0x25, 0xa0, 0x02,
    0x74, 0xba, 0x01, 0xf8, 0x00, 0x03, 0xb0, 0x00, 0xfe, 0xf9, 0xe7, 0x03,
    0xff, 0xb5, 0x2c, 0xfd, 0xa9, 0x67, 0xed, 0x4b, 0x3f, 0xed, 0x4b, 0x3f,
    0xfb, 0xa7, 0xaf, 0x69, 0xeb, 0xda, 0x7a, 0xfe, 0x4a, 0x00, 0x00, 0x00
};

static void compat1396_webp_free(void *pw, char *data)
{
    (void) pw;
    free(data);
}

static int compat1396_webp_fetch(void *pw, const char *url,
        char **out_data, int *out_len)
{
    const unsigned char *src = NULL;
    int slen = 0;
    char *copy;
    (void) pw;

    if (url == NULL || out_data == NULL || out_len == NULL) {
        return 1;
    }
    *out_data = NULL;
    *out_len = 0;
    if (strcmp(url, "http://test.local/pic.webp") == 0 ||
            strcmp(url, "http://test.local/lazy1.webp") == 0) {
        src = g_compat1396_webp_vp8l_red;
        slen = (int) sizeof(g_compat1396_webp_vp8l_red);
    } else if (strcmp(url, "http://test.local/lazy2.webp") == 0) {
        src = g_compat1396_webp_vp8_blue;
        slen = (int) sizeof(g_compat1396_webp_vp8_blue);
    } else if (strcmp(url, "http://test.local/rect8x2.bmp") == 0) {
        /* 16x4 (4:1) 24-bit uncompressed BMP: left half red, right half blue. */
        static const unsigned char k_bmp_hdr[54] = {
            'B', 'M', 246, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,
            40, 0, 0, 0, 16, 0, 0, 0, 4, 0, 0, 0, 1, 0, 24, 0,
            0, 0, 0, 0, 192, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0
        };
        int row, col;
        unsigned char *p;
        copy = (char *) malloc(246);
        if (copy == NULL) {
            return 1;
        }
        memcpy(copy, k_bmp_hdr, 54);
        p = (unsigned char *) copy + 54;
        for (row = 0; row < 4; row++) {
            for (col = 0; col < 16; col++) {
                if (col < 8) {
                    *p++ = 0x10; *p++ = 0x10; *p++ = 0xee; /* red */
                } else {
                    *p++ = 0xee; *p++ = 0x10; *p++ = 0x10; /* blue */
                }
            }
        }
        *out_data = copy;
        *out_len = 246;
        return 0;
    } else {
        return 1;
    }
    copy = (char *) malloc((size_t) slen);
    if (copy == NULL) {
        return 1;
    }
    memcpy(copy, src, (size_t) slen);
    *out_data = copy;
    *out_len = slen;
    return 0;
}

BOOL test1396_web_layout_compat(void)
{
    HANDLE doc = NULL;
    HANDLE doc2 = NULL;
    HANDLE doc3 = NULL;
    HANDLE doc4 = NULL;
    HANDLE doc5 = NULL;
    HANDLE doc6 = NULL;
    HANDLE doc7 = NULL;
    HANDLE doc8 = NULL;
    HANDLE doc9 = NULL;
    HANDLE doc10 = NULL;
    HANDLE doc11 = NULL;
    HANDLE doc12 = NULL;
    HANDLE doc13 = NULL;
    HANDLE doc14 = NULL;
    HANDLE doc15 = NULL;
    HANDLE doc16 = NULL;
    HDC screen = NULL;
    HDC dc = NULL;
    HBITMAP bmp = NULL;
    HBITMAP old = NULL;
    COLORREF px;
    int x1, y1, w1, h1;
    int x2, y2, w2, h2;
    int ok = 0;

    static const char k_html[] =
        "<!doctype html><html><head><style>"
        "html{background:light-dark(#eeeeee,#222222);}"
        "body{margin:0;font-family:sans-serif;font-size:14px;}"
        "#hdr{display:flow-root;background:#f0f2f4;}"
        "#f1,#f2{float:left;width:80px;height:20px;}"
        "@media (width >= 300px){#mq{height:42px;}}"
        "</style></head><body>"
        "<div id='hdr'><div id='f1'>A</div><div id='f2'>B</div></div>"
        "<div id='mq'>MQ</div>"
        "<center><table id='tbl' width='85%' bgcolor='#f6f6ef' cellpadding='4' cellspacing='0'>"
        "<tr><td id='c1' bgcolor='#ff6600'>Header</td></tr>"
        "<tr><td id='c2'><a href='#v'><div id='arrow' style='width:10px;height:10px;background:#828282;'></div></a></td></tr>"
        "</table></center>"
        "<div id='single'>Line one</div>"
        "<div id='brbox'>Line one<br>Line two</div>"
        "<div id='apos1' style='width:190px'>repurpose an old system that can&#x27;t run the latest</div>"
        "<div id='apos2' style='width:190px'>repurpose an old system that can't run the latest</div>"
        "<ul><li id='li1'><a id='a1' href='#1'>\n        "
        "Trump vetoes new Epstein files bill, setting up override vote Thursday\n    "
        "</a></li></ul>"
        "</body></html>";

    g_compat1396_error[0] = '\0';

    /* 1. Unified mobile UA check */
    if (strstr(PHTTP_DEFAULT_USER_AGENT, "Mozilla/5.0") == NULL ||
            strstr(PHTTP_DEFAULT_USER_AGENT, "Windows CE") == NULL ||
            strstr(PHTTP_DEFAULT_USER_AGENT, "Mobile") == NULL ||
            strstr(PHTTP_DEFAULT_USER_AGENT, "Positron/") == NULL ||
            strstr(PHTTP_DEFAULT_USER_AGENT, "Mobile Safari/") == NULL) {
        strcpy(g_compat1396_error, "PHTTP_DEFAULT_USER_AGENT missing required tokens");
        return FALSE;
    }

    doc = PCore_ParseHTML(k_html, (unsigned int) strlen(k_html));
    if (doc == NULL) {
        strcpy(g_compat1396_error, "PCore_ParseHTML failed");
        goto done;
    }
    PCore_SetDeviceViewport(480, 640, 96);
    if (PCore_StyleDocument(doc, NULL) != 0 ||
            PCore_LayoutDocument(doc, 480, 640) != 0) {
        strcpy(g_compat1396_error, "style/layout failed");
        goto done;
    }

    /* 2. Floats + display:flow-root BFC */
    if (!compat1396_rect(doc, "f1", &x1, &y1, &w1, &h1) ||
            !compat1396_rect(doc, "f2", &x2, &y2, &w2, &h2)) {
        strcpy(g_compat1396_error, "float rects unavailable");
        goto done;
    }
    if (x2 < x1 + 78 || y2 != y1) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "floats not horizontal: f1=%d,%d f2=%d,%d", x1, y1, x2, y2);
        goto done;
    }
    if (!compat1396_rect(doc, "hdr", &x1, &y1, &w1, &h1) || h1 < 20) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "flow-root did not contain floats: h=%d", h1);
        goto done;
    }

    /* 3. Media Queries Level 4 (width >= 300px) */
    if (!compat1396_rect(doc, "mq", &x1, &y1, &w1, &h1) || h1 != 42) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "media range (width >= 300px) failed: h=%d", h1);
        goto done;
    }

    /* 4. <center><table> rows + block inside inline <a><div> */
    if (!compat1396_rect(doc, "c1", &x1, &y1, &w1, &h1) ||
            !compat1396_rect(doc, "c2", &x2, &y2, &w2, &h2) ||
            y2 <= y1) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "center/table collapsed: c1.y=%d c2.y=%d", y1, y2);
        goto done;
    }
    if (!compat1396_rect(doc, "arrow", &x1, &y1, &w1, &h1) ||
            w1 != 10 || h1 != 10) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "block-in-inline arrow lost dimensions: %dx%d", w1, h1);
        goto done;
    }

    /* 5. <br> produces a line break */
    if (!compat1396_rect(doc, "single", &x1, &y1, &w1, &h1) ||
            !compat1396_rect(doc, "brbox", &x2, &y2, &w2, &h2) ||
            h2 <= h1) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "<br> did not break line: single.h=%d br.h=%d", h1, h2);
        goto done;
    }

    /* 6. Entity text merge (&#x27; matches literal ') */
    if (!compat1396_rect(doc, "apos1", &x1, &y1, &w1, &h1) ||
            !compat1396_rect(doc, "apos2", &x2, &y2, &w2, &h2) ||
            h1 != h2) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "entity apostrophe wrap mismatch: h1=%d h2=%d", h1, h2);
        goto done;
    }

    /* 7. List item leading whitespace + font_split: no phantom blank line */
    if (!compat1396_rect(doc, "li1", &x1, &y1, &w1, &h1) ||
            !compat1396_rect(doc, "a1", &x2, &y2, &w2, &h2) ||
            y2 > y1 + 4) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "list item phantom blank line: li.y=%d a.y=%d", y1, y2);
        goto done;
    }

    /* 8. Pixel check: light-dark(#eeeeee,#222222) and bgcolor='#ff6600'
     * Use a 32-bit DIB section instead of CreateCompatibleBitmap(480,640) so
     * QVGA (240x320) WM6 devices do not fail allocating an oversize DDB. */
    screen = GetDC(NULL);
    dc = CreateCompatibleDC(screen);
    if (dc != NULL) {
        BITMAPINFO bmi;
        void *bits = NULL;
        memset(&bmi, 0, sizeof(bmi));
        bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
        bmi.bmiHeader.biWidth = 480;
        bmi.bmiHeader.biHeight = -640;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    }
    if (screen == NULL || dc == NULL || bmp == NULL) {
        strcpy(g_compat1396_error, "GDI surface creation failed");
        goto done;
    }
    old = (HBITMAP) SelectObject(dc, bmp);
    PCore_PaintDocument(doc, dc, 0, 0);
    px = GetPixel(dc, 2, 600);
    if (GetRValue(px) < 0xe0 || GetRValue(px) > 0xf4 ||
            GetGValue(px) < 0xe0 || GetGValue(px) > 0xf4 ||
            GetBValue(px) < 0xe0 || GetBValue(px) > 0xf4) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "light-dark(#eee,#222) bg pixel mismatch: 0x%06lx",
                (unsigned long) px);
        goto done;
    }
    if (!compat1396_rect(doc, "c1", &x1, &y1, &w1, &h1)) {
        strcpy(g_compat1396_error, "c1 rect unavailable for pixel check");
        goto done;
    }
    px = GetPixel(dc, x1 + 2, y1 + 2);
    if (GetRValue(px) < 0xf0 || GetGValue(px) < 0x55 || GetGValue(px) > 0x78 ||
            GetBValue(px) > 0x10) {
        _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                "table bgcolor='#ff6600' pixel mismatch: 0x%06lx",
                (unsigned long) px);
        goto done;
    }

    /* 9. Round 2 real-site invariants:
     *    - visibility:hidden / opacity:0 native control zero geometry
     *    - 0x0 submit button + empty value="" submit button zero text bleed
     *    - calc(1rem + 4px) == 20px + mask-image transparent background override
     *    - html,body{height:100%} + body{overflow-y:scroll} viewport propagation
     *    - broken <img> without alt does not dump raw src URL into width */
    {
        static const char k_html2[] =
            "<!doctype html><html><head><style>"
            "html,body{height:100%;margin:0;background:#eeeeee;}"
            "body{overflow-y:scroll;font-family:sans-serif;font-size:14px;}"
            ".icon--menu{mask-image:url(https://example.invalid/menu.svg);}"
            ".icon{display:inline-block;width:calc(1rem + 4px);height:calc(1rem + 4px);background-color:#54595d;}"
            "#ta_hid{visibility:hidden;width:120px;height:40px;}"
            "#ta_vis{width:120px;height:40px;}"
            "#cb_hid{opacity:0;width:24px;height:24px;}"
            "#sub_zero{position:absolute;left:10px;top:60px;width:0;height:0;padding:0;border:0;}"
            "#sub_empty{position:absolute;left:10px;top:90px;width:44px;height:20px;padding:0;border:0;background:#eeeeee;color:#000000;}"
            "#tall{height:1200px;width:100px;}"
            "</style></head><body>"
            "<span id='ico' class='icon icon--menu'></span>"
            "<textarea id='ta_hid'></textarea>"
            "<textarea id='ta_vis'></textarea>"
            "<input id='cb_hid' type='checkbox'>"
            "<input id='sub_zero' type='submit'>"
            "<input id='sub_empty' type='submit' value=''>"
            "<img src='//example.invalid/very/long/unbreakable/url/that/should/never/blow/up/layout/width/0123456789abcdef0123456789abcdef0123456789abcdef.png'>"
            "<div id='tall'></div>"
            "</body></html>";
        PCoreTextInputInfo ti;
        int f_kind = 0;
        int f_sel = 0;
        int f_dis = 0;
        int doc_h;
        int doc_w;
        int sx;
        int sy;

        PCore_FreeDocument(doc); doc = NULL;
        doc2 = PCore_ParseHTML(k_html2, (unsigned int) strlen(k_html2));
        if (doc2 == NULL) {
            strcpy(g_compat1396_error, "doc2 PCore_ParseHTML failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc2, NULL) != 0 ||
                PCore_LayoutDocument(doc2, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc2 style/layout failed");
            goto done;
        }
        if (!compat1396_rect(doc2, "ico", &x1, &y1, &w1, &h1) ||
                w1 != 20 || h1 != 20) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "calc(1rem + 4px) icon size mismatch: %dx%d", w1, h1);
            goto done;
        }
        memset(&ti, 0, sizeof(ti));
        if (PCore_TextInputInfo(doc2, 0U, &ti, NULL, 0) != 0 ||
                ti.width != 0 || ti.height != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "visibility:hidden textarea not zero-sized: %dx%d",
                    ti.width, ti.height);
            goto done;
        }
        memset(&ti, 0, sizeof(ti));
        if (PCore_TextInputInfo(doc2, 1U, &ti, NULL, 0) != 0 ||
                ti.width <= 0 || ti.height <= 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "visible textarea lost size: %dx%d", ti.width, ti.height);
            goto done;
        }
        if (PCore_TextInputInfo(doc2, 2U, &ti, NULL, 0) == 0) {
            strcpy(g_compat1396_error, "unexpected third text input");
            goto done;
        }
        if (PCore_FormControlInfoById(doc2, "cb_hid", &x2, &y2, &w2, &h2,
                &f_kind, &f_sel, &f_dis) != 0 || w2 != 0 || h2 != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "opacity:0 checkbox not zero-sized: %dx%d", w2, h2);
            goto done;
        }
        doc_h = PCore_DocumentHeight(doc2);
        doc_w = PCore_DocumentWidth(doc2);
        if (doc_h < 1200) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "body overflow-y:scroll trapped doc height: %d", doc_h);
            goto done;
        }
        if (doc_w > 480) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "broken img without alt blew out doc width: %d", doc_w);
            goto done;
        }
        PCore_PaintDocument(doc2, dc, 0, 0);
        /* mask-image icon must not paint solid #54595d fallback block */
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetRValue(px) < 0xe0 || GetGValue(px) < 0xe0 || GetBValue(px) < 0xe0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "mask-image icon still painted solid bg: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        /* 0x0 submit button and empty-value submit button must paint no dark text */
        for (sy = 60; sy < 110; sy += 2) {
            for (sx = 10; sx < 65; sx += 2) {
                px = GetPixel(dc, sx, sy);
                if (GetRValue(px) < 0xe0 || GetGValue(px) < 0xe0 ||
                        GetBValue(px) < 0xe0) {
                    _snprintf(g_compat1396_error,
                            sizeof(g_compat1396_error) - 1,
                            "hidden/empty submit bled dark pixel at (%d,%d): 0x%06lx",
                            sx, sy, (unsigned long) px);
                    goto done;
                }
            }
        }
    }

    /* 10. Round 3 real-site invariants:
     *     - document-wide cross-stylesheet html custom properties + inline var()
     *     - CSS Color 4 space-separated rgb()/hsl()/alpha
     *     - min()/max()/clamp() and nested calc(max(...) + ...)
     *     - Flexbox gap, justify-content (space-between/center), align-content
     *     - BOX_FLEX margin-collapse isolation with negative-margin sibling */
    {
        static const char k_html3[] =
            "<!doctype html><html><head><style>"
            "body{margin:0;background:#eeeeee;font-family:sans-serif;font-size:14px;}"
            "#c_rgb{width:20px;height:20px;background:var(--link-rgb);}"
            "#c_hsl{width:20px;height:20px;background:var(--hsl-green);}"
            "#c_rgba{width:20px;height:20px;background:rgb(255 0 0 / 50%);}"
            "#m_min{width:min(30px, 1rem);height:10px;}"
            "#m_max{width:max(1rem, 10px);height:10px;}"
            "#m_clamp{width:clamp(10px, 2rem, 24px);height:10px;}"
            "#m_calc{width:calc(max(1rem, 10px) + 4px);height:10px;}"
            "#fgap{display:flex;width:200px;gap:var(--gap-sz);}"
            "#fg1,#fg2,#fjb1,#fjb2,#fjc1{width:40px;height:10px;}"
            "#fjb{display:flex;width:200px;justify-content:space-between;}"
            "#fjc{display:flex;width:200px;justify-content:center;}"
            "#fac{display:flex;flex-wrap:wrap;width:100px;height:80px;align-content:center;}"
            "#fac1,#fac2{width:80px;height:20px;}"
            "#fpar{padding:16px;background:#ffffff;}"
            "#fhdr{display:flex;height:30px;margin-bottom:8px;}"
            "#nsib{margin-top:-38px;padding-top:38px;height:20px;}"
            "</style></head><body>"
            "<div id='c_rgb'></div><div id='c_hsl'></div><div id='c_rgba'></div>"
            "<div id='inl' style='width:var(--mnf);height:10px;'></div>"
            "<div id='m_min'></div><div id='m_max'></div>"
            "<div id='m_clamp'></div><div id='m_calc'></div>"
            "<div id='fgap'><div id='fg1'></div><div id='fg2'></div></div>"
            "<div id='fjb'><div id='fjb1'></div><div id='fjb2'></div></div>"
            "<div id='fjc'><div id='fjc1'></div></div>"
            "<div id='fac'><div id='fac1'></div><div id='fac2'></div></div>"
            "<div id='fpar'><div id='fhdr'><span>H</span></div>"
            "<div id='nsib'><span>N</span></div></div>"
            "<style>html{--mnf:16px;--link-rgb:rgb(28 89 209);"
            "--gap-sz:10px;--hsl-green:hsl(120 100% 50%);}</style>"
            "</body></html>";
        int px3, py3, pw3, ph3;

        PCore_FreeDocument(doc2); doc2 = NULL;
        doc3 = PCore_ParseHTML(k_html3, (unsigned int) strlen(k_html3));
        if (doc3 == NULL) {
            strcpy(g_compat1396_error, "doc3 PCore_ParseHTML failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc3, NULL) != 0 ||
                PCore_LayoutDocument(doc3, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc3 style/layout failed");
            goto done;
        }
        if (!compat1396_rect(doc3, "inl", &x1, &y1, &w1, &h1) || w1 != 16) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "inline var(--mnf) width mismatch: %d", w1);
            goto done;
        }
        if (!compat1396_rect(doc3, "m_min", &x1, &y1, &w1, &h1) || w1 != 16 ||
                !compat1396_rect(doc3, "m_max", &x1, &y1, &w1, &h1) || w1 != 16 ||
                !compat1396_rect(doc3, "m_clamp", &x1, &y1, &w1, &h1) || w1 != 24 ||
                !compat1396_rect(doc3, "m_calc", &x1, &y1, &w1, &h1) || w1 != 20) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "CSS min/max/clamp/calc mismatch: last_w=%d", w1);
            goto done;
        }
        if (!compat1396_rect(doc3, "fg1", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc3, "fg2", &x2, &y2, &w2, &h2) ||
                x2 != x1 + 50) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "flex gap mismatch: fg1.x=%d fg2.x=%d", x1, x2);
            goto done;
        }
        if (!compat1396_rect(doc3, "fjb1", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc3, "fjb2", &x2, &y2, &w2, &h2) ||
                x1 != 0 || x2 != 160) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "flex justify-content:space-between mismatch: x1=%d x2=%d",
                    x1, x2);
            goto done;
        }
        if (!compat1396_rect(doc3, "fjc1", &x1, &y1, &w1, &h1) || x1 != 80) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "flex justify-content:center mismatch: x1=%d", x1);
            goto done;
        }
        if (!compat1396_rect(doc3, "fac", &px3, &py3, &pw3, &ph3) ||
                !compat1396_rect(doc3, "fac1", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc3, "fac2", &x2, &y2, &w2, &h2) ||
                y1 != py3 + 20 || y2 != py3 + 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "flex align-content:center mismatch: fac.y=%d y1=%d y2=%d",
                    py3, y1, y2);
            goto done;
        }
        if (!compat1396_rect(doc3, "fpar", &px3, &py3, &pw3, &ph3) ||
                !compat1396_rect(doc3, "fhdr", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc3, "nsib", &x2, &y2, &w2, &h2) ||
                y1 != py3 + 16 || y2 > y1 + 4) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "BOX_FLEX margin-collapse regression: par=%d hdr=%d sib=%d",
                    py3, y1, y2);
            goto done;
        }
        PCore_PaintDocument(doc3, dc, 0, 0);
        if (!compat1396_rect(doc3, "c_rgb", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "c_rgb rect unavailable");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetRValue(px) < 20 || GetRValue(px) > 36 ||
                GetGValue(px) < 81 || GetGValue(px) > 97 ||
                GetBValue(px) < 201 || GetBValue(px) > 217) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "Color 4 var(--link-rgb) pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        if (!compat1396_rect(doc3, "c_hsl", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "c_hsl rect unavailable");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetRValue(px) > 10 || GetGValue(px) < 245 || GetBValue(px) > 10) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "Color 4 hsl(120 100%% 50%%) pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        if (!compat1396_rect(doc3, "c_rgba", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "c_rgba rect unavailable");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetRValue(px) < 220 || GetGValue(px) > 160 || GetBValue(px) > 160) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "Color 4 rgb(255 0 0 / 50%%) pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
    }

    /* 11. Round 4 real-site invariants:
     *     - @layer statement strip + block unwrap + :root var collection
     *     - @supports (color:light-dark(...)) unwrap vs @supports not (...) skip
     *     - :is(...) / :where(...) + nested selector flattening
     *     - block-local --var scoping (no leak) + calc(var(--offset)*-1) + fallback
     *     - CSS Logical Properties (inline-size, block-size, padding-inline, inset)
     *     - >256 KiB external CSS retained across PCore_StyleDocument(doc, NULL) */
    {
        static const char k_html4[] =
            "<!doctype html><html><head>"
            "<link rel='stylesheet' href='big300k.css'>"
            "<style>"
            "@layer reset, base;"
            "@layer base{ :root{--lay-bg:#112233;} #lay{width:44px;height:20px;background:var(--lay-bg);} }"
            "@supports (color:light-dark(red,red)){ :root{--sup-c:light-dark(#2277cc,#eeeeee);} #sup_ok{width:30px;height:24px;background:var(--sup-c);} }"
            "@supports not (color:light-dark(tan,tan)){ #sup_ok{height:99px;background:#ff0000;} }"
            ":is(.g1,.g2) .t_is{width:72px;height:12px;}"
            ":where(:is(.g1,.g3) .t_nest){width:88px;height:12px;}"
            ".loc_hide{--offset:20em;position:absolute;top:calc(var(--offset)*-1);width:40px;height:20px;}"
            "#loc_fb{width:var(--does-not-exist, 66px);height:10px;}"
            "#loc_noleak{width:var(--offset, 33px);height:10px;}"
            "#log_box{inline-size:120px;block-size:40px;padding-inline:10px 20px;margin-block:8px 4px;}"
            "#log_abs{position:relative;width:100px;height:60px;}"
            "#log_in{position:absolute;inset:10px 15px;}"
            "body{margin:0;font-size:16px;}"
            "</style></head><body>"
            "<div id='lay'></div><div id='sup_ok'></div>"
            "<div class='g2'><div id='t_is' class='t_is'></div></div>"
            "<div class='g3'><div id='t_nest' class='t_nest'></div></div>"
            "<div id='loc_hide' class='loc_hide'>Skip</div>"
            "<div id='loc_fb'></div><div id='loc_noleak'></div>"
            "<div id='log_box'></div>"
            "<div id='log_abs'><div id='log_in'></div></div>"
            "<div id='big_ok'></div>"
            "</body></html>";
        int fetch_calls = 0;

        PCore_FreeDocument(doc3); doc3 = NULL;
        doc4 = PCore_ParseHTML(k_html4, (unsigned int) strlen(k_html4));
        if (doc4 == NULL) {
            strcpy(g_compat1396_error, "doc4 PCore_ParseHTML failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocumentEx(doc4, NULL, compat1396_big_css_fetch,
                compat1396_big_css_free, &fetch_calls) != 0 ||
                fetch_calls != 1) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc4 initial StyleDocumentEx failed: calls=%d",
                    fetch_calls);
            goto done;
        }
        /* Relayout pass without fetch callback must retain 300 KiB stylesheet. */
        if (PCore_StyleDocument(doc4, NULL) != 0 ||
                PCore_LayoutDocument(doc4, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc4 relayout style/layout failed");
            goto done;
        }
        if (!compat1396_rect(doc4, "big_ok", &x1, &y1, &w1, &h1) ||
                w1 != 77 || h1 != 14) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "300KiB CSS lost on relayout: %dx%d", w1, h1);
            goto done;
        }
        if (!compat1396_rect(doc4, "lay", &x1, &y1, &w1, &h1) || w1 != 44) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "@layer rule width mismatch: %d", w1);
            goto done;
        }
        if (!compat1396_rect(doc4, "sup_ok", &x1, &y1, &w1, &h1) || h1 != 24) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "@supports unwrap/not-skip mismatch: h=%d", h1);
            goto done;
        }
        if (!compat1396_rect(doc4, "t_is", &x1, &y1, &w1, &h1) || w1 != 72 ||
                !compat1396_rect(doc4, "t_nest", &x2, &y2, &w2, &h2) || w2 != 88) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    ":is()/:where() flattening mismatch: w1=%d w2=%d", w1, w2);
            goto done;
        }
        if (!compat1396_rect(doc4, "loc_hide", &x1, &y1, &w1, &h1) ||
                y1 > -200) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "block-local --offset calc(-20em) failed: y=%d", y1);
            goto done;
        }
        if (!compat1396_rect(doc4, "loc_fb", &x1, &y1, &w1, &h1) || w1 != 66 ||
                !compat1396_rect(doc4, "loc_noleak", &x2, &y2, &w2, &h2) ||
                w2 != 33) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "var fallback/no-leak mismatch: fb=%d noleak=%d", w1, w2);
            goto done;
        }
        if (!compat1396_rect(doc4, "log_box", &x1, &y1, &w1, &h1) ||
                w1 != 150 || h1 != 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "logical inline-size/padding-inline mismatch: %dx%d",
                    w1, h1);
            goto done;
        }
        if (!compat1396_rect(doc4, "log_abs", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc4, "log_in", &x2, &y2, &w2, &h2) ||
                x2 != x1 + 15 || y2 != y1 + 10 || w2 != 70 || h2 != 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "logical inset mismatch: abs=(%d,%d) in=(%d,%d %dx%d)",
                    x1, y1, x2, y2, w2, h2);
            goto done;
        }
        PCore_PaintDocument(doc4, dc, 0, 0);
        if (!compat1396_rect(doc4, "lay", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "lay rect unavailable");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetRValue(px) < 10 || GetRValue(px) > 25 ||
                GetGValue(px) < 26 || GetGValue(px) > 42 ||
                GetBValue(px) < 43 || GetBValue(px) > 59) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "@layer :root var bg pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        if (!compat1396_rect(doc4, "sup_ok", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "sup_ok rect unavailable");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetRValue(px) < 24 || GetRValue(px) > 44 ||
                GetGValue(px) < 110 || GetGValue(px) > 128 ||
                GetBValue(px) < 194 || GetBValue(px) > 214) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "@supports light-dark :root var pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
    }

    /* 12. Round 5 real-site invariants:
     *     - Column flex §9.4 cross-size isolation (wide sibling does not blow
     *       out sibling width or push margin:0 auto off-screen)
     *     - Off-screen transform drawer suppression + translateX(0) restore
     *     - -webkit-line-clamp: 2 max-height clamping
     *     - Inline <svg> box geometry, viewBox restoration & currentColor paint */
    {
        static const char k_html5[] =
            "<!doctype html><html><head><style>"
            "body{margin:0;background:#eeeeee;font-family:sans-serif;font-size:16px;}"
            "@keyframes slide_in{from{transform:translateX(-100%);}to{transform:translateX(0);}}"
            "#cflex{display:flex;flex-direction:column;width:200px;}"
            "#cf_center{width:100px;height:10px;margin:0 auto;}"
            "#cf_wide_inner{width:600px;height:10px;}"
            "#drw_closed{position:absolute;left:0;top:0;width:60px;height:60px;"
            "background:#ff0000;transform:translateX(100%);}"
            "#drw_open{position:absolute;left:0;top:70px;width:40px;height:20px;"
            "background:#00aa00;transform:translateX(100%);}"
            "#drw_open.active{transform:translateX(0);}"
            "#clamp2{width:90px;font-size:16px;display:-webkit-box;"
            "-webkit-line-clamp:2;-webkit-box-orient:vertical;overflow:hidden;}"
            "#svg_wrap{margin-top:100px;color:#1155cc;}"
            "</style></head><body>"
            "<div id='cflex'>"
            "<div id='cf_sib'><div id='cf_center'></div></div>"
            "<div id='cf_wide'><div id='cf_wide_inner'></div></div>"
            "</div>"
            "<div id='drw_closed'>Drawer</div>"
            "<div id='drw_open' class='active'></div>"
            "<div id='clamp2'>alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu</div>"
            "<div id='svg_wrap'><svg id='isvg' width='32' height='24' viewBox='0 0 32 24'>"
            "<title>Ignored</title><rect x='0' y='0' width='32' height='24' fill='currentColor'/>"
            "</svg></div>"
            "</body></html>";

        PCore_FreeDocument(doc4); doc4 = NULL;
        doc5 = PCore_ParseHTML(k_html5, (unsigned int) strlen(k_html5));
        if (doc5 == NULL) {
            strcpy(g_compat1396_error, "doc5 PCore_ParseHTML failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc5, NULL) != 0 ||
                PCore_LayoutDocument(doc5, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc5 style/layout failed");
            goto done;
        }
        if (!compat1396_rect(doc5, "cf_sib", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc5, "cf_center", &x2, &y2, &w2, &h2) ||
                w1 != 200 || x2 != 50) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "column flex cross-size leak: sib.w=%d center.x=%d",
                    w1, x2);
            goto done;
        }
        if (!compat1396_rect(doc5, "clamp2", &x1, &y1, &w1, &h1) ||
                h1 <= 0 || h1 > 50) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "-webkit-line-clamp:2 height mismatch: h=%d", h1);
            goto done;
        }
        if (!compat1396_rect(doc5, "isvg", &x1, &y1, &w1, &h1) ||
                w1 != 32 || h1 != 24) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "inline <svg> size mismatch: %dx%d", w1, h1);
            goto done;
        }
        PCore_PaintDocument(doc5, dc, 0, 0);
        /* Closed transform:translateX(100%) drawer must not paint red. */
        px = GetPixel(dc, 20, 20);
        if (GetRValue(px) < 0xe0 || GetGValue(px) < 0xe0 || GetBValue(px) < 0xe0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "off-screen transform drawer bled pixel: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        /* Active translateX(0) drawer must restore visible green. */
        px = GetPixel(dc, 20, 80);
        if (GetRValue(px) > 20 || GetGValue(px) < 150 || GetBValue(px) > 20) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "active translateX(0) drawer not visible: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        /* Inline <svg> rect with currentColor must paint #1155cc blue. */
        px = GetPixel(dc, x1 + 16, y1 + 12);
        if (GetRValue(px) > 35 || GetGValue(px) < 65 || GetGValue(px) > 105 ||
                GetBValue(px) < 185) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "inline <svg> currentColor pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
    }

    /* 13. Round 6 real-site invariants:
     *     - Comma-separated media query lists (<link media="handheld, all">
     *       and @media handheld, screen)
     *     - UTF-8 BOM-prefixed external stylesheet + :root var()
     *     - Flexbox §4 anonymous text flex item inside display:flex CTA button
     *     - ::before { content: ""; clear: both; display: block; } float clear
     *     - PCore_FetchScriptResourcesEx2 skips non-classic script types */
    {
        static const char k_html6[] =
            "<!doctype html><html><head>"
            "<link rel='stylesheet' media='handheld, all' href='http://example.invalid/bom.css'>"
            "<style>"
            "body{margin:0;background:#ffffff;font-family:sans-serif;font-size:16px;}"
            "@media handheld, screen{#mq_list{width:77px;height:10px;}}"
            "#fl_logo{float:left;width:120px;height:60px;}"
            "#fl_menu::before{content:'';clear:both;display:block;}"
            "#fl_menu_inner{height:24px;}"
            "#flex_cta{display:flex;align-items:center;justify-content:center;"
            "width:160px;height:40px;background:#ffff00;color:#000000;}"
            "</style>"
            "<script type='module' src='http://example.invalid/mod.js'></script>"
            "<script type='application/json' src='http://example.invalid/data.json'></script>"
            "<script src='http://example.invalid/classic.js'></script>"
            "<script type='text/javascript; charset=utf-8' src='http://example.invalid/classic2.js'></script>"
            "</head><body>"
            "<div id='bom_box'></div>"
            "<div id='mq_list'></div>"
            "<div id='fl_logo'></div>"
            "<div id='fl_menu'><div id='fl_menu_inner'>Menu</div></div>"
            "<a id='flex_cta' href='#'>Get Started</a>"
            "</body></html>";
        int fetch_calls = 0;
        int script_found = 0;
        int script_fetched = 0;
        int sx;
        int sy;
        int dark_pixels = 0;

        PCore_FreeDocument(doc5); doc5 = NULL;
        doc6 = PCore_ParseHTML(k_html6, (unsigned int) strlen(k_html6));
        if (doc6 == NULL) {
            strcpy(g_compat1396_error, "doc6 PCore_ParseHTML failed");
            goto done;
        }
        if (PCore_FetchScriptResourcesEx2(doc6, "http://example.invalid/",
                NULL, compat1396_fetch_r6, compat1396_free_r6, &fetch_calls,
                &script_found, &script_fetched) != 0 ||
                script_found != 2 || script_fetched != 2 || fetch_calls != 2) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "script type filter mismatch: found=%d fetched=%d calls=%d",
                    script_found, script_fetched, fetch_calls);
            goto done;
        }
        fetch_calls = 0;
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocumentEx2(doc6, NULL, "http://example.invalid/",
                NULL, compat1396_fetch_r6, compat1396_free_r6,
                &fetch_calls) != 0 ||
                PCore_LayoutDocument(doc6, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc6 style/layout failed");
            goto done;
        }
        if (!compat1396_rect(doc6, "bom_box", &x1, &y1, &w1, &h1) ||
                w1 != 66) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "BOM + media='handheld, all' CSS failed: w=%d", w1);
            goto done;
        }
        if (!compat1396_rect(doc6, "mq_list", &x1, &y1, &w1, &h1) ||
                w1 != 77) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "@media handheld, screen failed: w=%d", w1);
            goto done;
        }
        if (!compat1396_rect(doc6, "fl_logo", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc6, "fl_menu_inner", &x2, &y2, &w2, &h2) ||
                y2 < y1 + h1) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "::before clear:both failed: logo=(%d,%d+%d) menu_inner=(%d,%d)",
                    x1, y1, h1, x2, y2);
            goto done;
        }
        if (!compat1396_rect(doc6, "flex_cta", &x1, &y1, &w1, &h1) ||
                w1 != 160 || h1 != 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "flex_cta rect mismatch: %dx%d", w1, h1);
            goto done;
        }
        PCore_PaintDocument(doc6, dc, 0, 0);
        for (sy = y1 + 4; sy < y1 + h1 - 4; sy++) {
            for (sx = x1 + 8; sx < x1 + w1 - 8; sx++) {
                px = GetPixel(dc, sx, sy);
                if (GetRValue(px) < 80 && GetGValue(px) < 80 &&
                        GetBValue(px) < 80) {
                    dark_pixels++;
                }
            }
        }
        if (dark_pixels < 20) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "flex anonymous text item missing dark pixels: %d",
                    dark_pixels);
            goto done;
        }
    }

    /* 14. Round 7 real-site invariants:
     *     - Fractional px/rem & reversed MQ4 range queries
     *     - @property stripping, Color 4 #rgba/#rrggbbaa hex, color-mix()
     *     - opacity:0 subtree suppression (even with visibility:visible child)
     *     - clip-path:inset(50%), clip:rect(0,0,0,0), ambient filter:blur() */
    {
        static const char k_html7[] =
            "<!doctype html><html><head><style>"
            "@property --tw-x{syntax:'*';inherits:false}"
            "body{margin:0;background:#eeeeee;font-family:sans-serif;font-size:16px;}"
            "@media (width<=1011.98px){#mq_frac{width:88px;height:10px;}}"
            "@media (width>=20.5rem){#mq_rem{width:77px;height:10px;}}"
            "@media (300px <= width){#mq_rev{width:66px;height:10px;}}"
            "#hex8{position:absolute;left:10px;top:40px;width:24px;height:24px;background:#417e38ff;}"
            "#cmix{position:absolute;left:40px;top:40px;width:24px;height:24px;background:color-mix(in oklab,#0000ff 50%,#ff0000);}"
            "#op0{position:absolute;left:10px;top:80px;width:30px;height:30px;opacity:0;background:#ff0000;}"
            "#op0_in{width:30px;height:30px;visibility:visible;background:#ff0000;}"
            "#sr1{position:absolute;left:50px;top:80px;width:30px;height:30px;background:#ff0000;clip-path:inset(50%);}"
            "#sr2{position:absolute;left:90px;top:80px;width:30px;height:30px;background:#ff0000;clip:rect(0,0,0,0);}"
            "#glow{position:absolute;left:130px;top:80px;width:30px;height:30px;background:#00ff00;filter:blur(120px);}"
            "</style></head><body>"
            "<div id='mq_frac'></div><div id='mq_rem'></div><div id='mq_rev'></div>"
            "<div id='hex8'></div><div id='cmix'></div>"
            "<div id='op0'><div id='op0_in'></div></div>"
            "<div id='sr1'></div><div id='sr2'></div><div id='glow'></div>"
            "</body></html>";

        PCore_FreeDocument(doc6); doc6 = NULL;
        doc7 = PCore_ParseHTML(k_html7, (unsigned int) strlen(k_html7));
        if (doc7 == NULL) {
            strcpy(g_compat1396_error, "doc7 PCore_ParseHTML failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc7, NULL) != 0 ||
                PCore_LayoutDocument(doc7, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc7 style/layout failed");
            goto done;
        }
        if (!compat1396_rect(doc7, "mq_frac", &x1, &y1, &w1, &h1) || w1 != 88 ||
                !compat1396_rect(doc7, "mq_rem", &x1, &y1, &w1, &h1) || w1 != 77 ||
                !compat1396_rect(doc7, "mq_rev", &x1, &y1, &w1, &h1) || w1 != 66) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "MQ4 fractional/rem/rev range failed: last_w=%d", w1);
            goto done;
        }
        PCore_PaintDocument(doc7, dc, 0, 0);
        /* #417e38ff => RGB(65, 126, 56) */
        px = GetPixel(dc, 20, 50);
        if (GetRValue(px) < 50 || GetRValue(px) > 80 ||
                GetGValue(px) < 110 || GetGValue(px) > 140 ||
                GetBValue(px) < 40 || GetBValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "8-digit hex #417e38ff mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        /* color-mix(in oklab, #0000ff 50%, #ff0000) => ~RGB(128, 0, 128) */
        px = GetPixel(dc, 50, 50);
        if (GetRValue(px) < 110 || GetRValue(px) > 145 ||
                GetGValue(px) > 15 ||
                GetBValue(px) < 110 || GetBValue(px) > 145) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "color-mix() pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        /* opacity:0, clip-path:inset(50%), clip:rect(0,0,0,0), blur(120px) => #eeeeee */
        {
            static const int check_x[4] = { 20, 60, 100, 140 };
            int ci;
            for (ci = 0; ci < 4; ci++) {
                px = GetPixel(dc, check_x[ci], 95);
                if (GetRValue(px) < 0xe0 || GetGValue(px) < 0xe0 ||
                        GetBValue(px) < 0xe0) {
                    _snprintf(g_compat1396_error,
                            sizeof(g_compat1396_error) - 1,
                            "suppressed box %d bled pixel: 0x%06lx",
                            ci, (unsigned long) px);
                    goto done;
                }
            }
        }
    }

    /* 15) Modern web budget checks: >512 CSS vars (2048 cap), >16 KiB / >128-node
     * inline SVG (64 KiB / 512 cap), retained image reuse across relayout after
     * Slot-0 raw byte release, and >1024-byte URL support in Browser (2048 cap). */
    {
        char *buf = (char *) malloc(48 * 1024);
        int pos = 0;
        int vi;
        HANDLE hist = NULL;
        HANDLE tx = NULL;
        char long_url[1600];
        int res_idx = -1;
        unsigned long col8 = 0;

        if (buf == NULL) {
            strcpy(g_compat1396_error, "doc8 alloc failed");
            goto done;
        }
        pos += _snprintf(buf + pos, 48 * 1024 - pos,
                "<!doctype html><html><head><style>:root{");
        for (vi = 0; vi < 900; vi++) {
            pos += _snprintf(buf + pos, 48 * 1024 - pos,
                    "--v%d:#%02x%02x%02x;", vi,
                    (vi == 899) ? 0x12 : (vi & 0xff),
                    (vi == 899) ? 0xab : ((vi * 3) & 0xff),
                    (vi == 899) ? 0x34 : ((vi * 7) & 0xff));
        }
        pos += _snprintf(buf + pos, 48 * 1024 - pos,
                "}#vtarget{color:var(--v899);}"
                "body{margin:0;background:#ffffff;}</style></head><body>"
                "<h1 id='vtarget'>hi</h1>"
                "<svg id='bigsvg' width='64' height='64' viewBox='0 0 64 64'>");
        for (vi = 0; vi < 180; vi++) {
            pos += _snprintf(buf + pos, 48 * 1024 - pos,
                    "<rect id='r%d' x='0' y='0' width='64' height='64' fill='#2255cc' data-pad='0123456789abcdef0123456789abcdef'/>",
                    vi);
        }
        pos += _snprintf(buf + pos, 48 * 1024 - pos, "</svg></body></html>");
        PCore_FreeDocument(doc7); doc7 = NULL;
        doc8 = PCore_ParseHTML(buf, (unsigned int) pos);
        free(buf);
        if (doc8 == NULL) {
            strcpy(g_compat1396_error, "doc8 parse failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc8, NULL) != 0 ||
                PCore_LayoutDocument(doc8, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc8 style/layout failed");
            goto done;
        }
        if (PCore_NodeComputedColor(doc8, "h1", &col8) != 0 ||
                (col8 & 0x00ffffffUL) != 0x0012ab34UL) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "900th CSS var --v899 failed: 0x%08lx", col8);
            goto done;
        }
        if (!compat1396_rect(doc8, "bigsvg", &x1, &y1, &w1, &h1) ||
                w1 < 60 || h1 < 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "large inline SVG (>16KiB/>128 nodes) failed: %dx%d", w1, h1);
            goto done;
        }
        /* Re-layout doc8 a second time to verify retained SVG/image survives
         * after raw Slot-0 bytes are released on first decode. */
        if (PCore_LayoutDocument(doc8, 480, 640) != 0 ||
                !compat1396_rect(doc8, "bigsvg", &x1, &y1, &w1, &h1) ||
                w1 < 60 || h1 < 60) {
            strcpy(g_compat1396_error, "doc8 relayout after image release failed");
            goto done;
        }
        /* Browser URL 2048 alignment (>1024 bytes). */
        strcpy(long_url, "https://cdn.example.test/asset?sig=");
        memset(long_url + 35, 'a', 1400);
        long_url[1435] = '\0';
        hist = PBrowser_HistoryCreate();
        tx = PBrowser_NavigationResourceCreate();
        if (hist == NULL || tx == NULL ||
                PBrowser_HistoryCommitNavigation(hist, long_url,
                        PBROWSER_HISTORY_METHOD_GET,
                        PBROWSER_HISTORY_TARGET_NEW) != PBROWSER_OK ||
                PBrowser_NavigationResourceRegister(tx, long_url,
                        PBROWSER_NAVIGATION_RESOURCE_OPTIONAL,
                        PBROWSER_NAVIGATION_RESOURCE_ROLE_IMAGE,
                        &res_idx) != PBROWSER_OK ||
                res_idx != 0) {
            if (hist != NULL) PBrowser_HistoryDestroy(hist);
            if (tx != NULL) PBrowser_NavigationResourceDestroy(tx);
            strcpy(g_compat1396_error, "Browser >1024-byte URL support failed");
            goto done;
        }
        PBrowser_HistoryDestroy(hist);
        PBrowser_NavigationResourceDestroy(tx);
    }

    /* 16) Round 8: Bounded CSS Grid (fr/minmax/repeat/auto-fill/grid-column/
     * grid-row/gap), background <pos>/<size> shorthand, and SVG <mask> strip
     * + alpha-mask opacity approximation. */
    {
        static const char k_html9[] =
            "<!doctype html><html><head><style>"
            "html,body{margin:0;padding:0;background:#ffffff;}"
            "#hero{display:grid;grid-template-columns:3fr minmax(6.25rem,1fr);"
            "column-gap:16px;row-gap:10px;width:440px;}"
            "#blurb{grid-column:1 / 2;height:80px;background:#006699;}"
            "#actions{grid-column:1 / 3;height:30px;background:#ffcc00;}"
            "#gopher{grid-column:2 / 3;grid-row:1 / 2;height:60px;background:#00ccff;}"
            "#cards{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));"
            "gap:12px 10px;width:320px;margin-top:10px;}"
            "#c1,#c2,#c3,#c4{height:20px;background:#336699;}"
            "#af{display:grid;grid-template-columns:repeat(auto-fill,minmax(120px,1fr));"
            "column-gap:10px;width:380px;margin-top:10px;}"
            "#a1,#a2,#a3{height:20px;background:#228844;}"
            "#bgslash{width:32px;height:32px;background:no-repeat center/2rem #00aa44;}"
            "</style></head><body>"
            "<div id='hero'>"
            "  <div id='blurb'></div>"
            "  <div id='actions'></div>"
            "  <div id='gopher'></div>"
            "</div>"
            "<div id='cards'><div id='c1'></div><div id='c2'></div>"
            "  <div id='c3'></div><div id='c4'></div></div>"
            "<div id='af'><div id='a1'></div><div id='a2'></div><div id='a3'></div></div>"
            "<div id='bgslash'></div>"
            "<div id='maskwrap' style='position:absolute;left:0;top:300px;width:40px;height:40px;'>"
            "  <svg width='40' height='40' viewBox='0 0 40 40' xmlns='http://www.w3.org/2000/svg'>"
            "    <mask id='m1' style='mask-type:luminance'><rect x='0' y='0' width='40' height='40' fill='#ffffff'/></mask>"
            "    <rect x='0' y='0' width='40' height='40' fill='#cc2222'/>"
            "  </svg>"
            "</div>"
            "<div id='amaskwrap' style='position:absolute;left:50px;top:300px;width:40px;height:40px;'>"
            "  <svg width='40' height='40' viewBox='0 0 40 40' xmlns='http://www.w3.org/2000/svg'>"
            "    <mask id='m2' style='mask-type:alpha'><rect x='0' y='0' width='40' height='40' fill='url(#g2)'/></mask>"
            "    <g mask='url(#m2)'><rect x='0' y='0' width='40' height='40' fill='#000000'/></g>"
            "    <defs><radialGradient id='g2'><stop stop-color='#fff' stop-opacity='0.1'/><stop offset='1' stop-color='#fff' stop-opacity='0'/></radialGradient></defs>"
            "  </svg>"
            "</div>"
            "</body></html>";
        int bx, by, bw, bh, gx, gy, gw, gh, ax, ay, aw, ah;
        int c1x, c1y, c1w, c1h, c2x, c2y, c2w, c2h, c4x, c4y, c4w, c4h;
        int a1x, a1y, a1w, a1h, a3x, a3y, a3w, a3h;

        PCore_FreeDocument(doc8); doc8 = NULL;
        doc9 = PCore_ParseHTML(k_html9, (unsigned int) strlen(k_html9));
        if (doc9 == NULL) {
            strcpy(g_compat1396_error, "doc9 parse failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc9, NULL) != 0 ||
                PCore_LayoutDocument(doc9, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc9 style/layout failed");
            goto done;
        }
        /* Hero grid: blurb in col 0 (3fr -> 318px), gopher in col 1 row 0
         * (minmax(100px,1fr) -> 106px, same y as blurb), actions spans 1/3 (440px, below row 0 + 10px row-gap). */
        if (!compat1396_rect(doc9, "blurb", &bx, &by, &bw, &bh) ||
                !compat1396_rect(doc9, "gopher", &gx, &gy, &gw, &gh) ||
                !compat1396_rect(doc9, "actions", &ax, &ay, &aw, &ah)) {
            strcpy(g_compat1396_error, "doc9 hero grid rects missing");
            goto done;
        }
        if (bw < 300 || bw > 330 || gw < 100 || gw > 116 ||
                gx < bx + bw + 12 || gy != by ||
                aw < 430 || ay < by + bh + 8) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc9 hero grid mismatch blurb=(%d,%d %dx%d) gopher=(%d,%d %dx%d) act=(%d,%d %dx%d)",
                    bx, by, bw, bh, gx, gy, gw, gh, ax, ay, aw, ah);
            goto done;
        }
        /* repeat(3, minmax(0, 1fr)) + gap: 12px 10px on 320px -> 3x100px cols, c4 wraps to row 1 (y + 32px). */
        if (!compat1396_rect(doc9, "c1", &c1x, &c1y, &c1w, &c1h) ||
                !compat1396_rect(doc9, "c2", &c2x, &c2y, &c2w, &c2h) ||
                !compat1396_rect(doc9, "c4", &c4x, &c4y, &c4w, &c4h) ||
                c1w < 95 || c1w > 105 || c2y != c1y || c2x < c1x + c1w + 8 ||
                c4x != c1x || c4y < c1y + c1h + 10) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc9 repeat(3) mismatch c1=(%d,%d %dx%d) c2=(%d,%d) c4=(%d,%d)",
                    c1x, c1y, c1w, c1h, c2x, c2y, c4x, c4y);
            goto done;
        }
        /* repeat(auto-fill, minmax(120px, 1fr)) on 380px with 10px gap -> 3 cols (3*120+20=380). */
        if (!compat1396_rect(doc9, "a1", &a1x, &a1y, &a1w, &a1h) ||
                !compat1396_rect(doc9, "a3", &a3x, &a3y, &a3w, &a3h) ||
                a3y != a1y || a3x < a1x + 240) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc9 auto-fill mismatch a1=(%d,%d %dx%d) a3=(%d,%d)",
                    a1x, a1y, a1w, a1h, a3x, a3y);
            goto done;
        }
        PCore_PaintDocument(doc9, dc, 0, 0);
        /* background: no-repeat center/2rem #00aa44 parsed cleanly. */
        if (!compat1396_rect(doc9, "bgslash", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc9 bgslash rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 10);
        if (GetGValue(px) < 140 || GetRValue(px) > 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc9 bgslash pixel mismatch: 0x%06lx", (unsigned long) px);
            goto done;
        }
        /* Luminance <mask> white rect stripped -> red #cc2222 rect visible at (20, 320). */
        px = GetPixel(dc, 20, 320);
        if (GetRValue(px) < 170 || GetGValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc9 SVG <mask> strip failed (covered by white mask): 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        /* Alpha <mask> with stop-opacity=0.1 -> black rect blended to light gray (~230) over white. */
        px = GetPixel(dc, 70, 320);
        if (GetRValue(px) < 180) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc9 SVG alpha-mask opacity failed (solid black): 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
    }

    /* 17. Round 9 real-site invariants:
     *     - Native WebP decoding in positron_image (lossless VP8L, lossy VP8,
     *       and corrupt RIFF/WEBP fail-closed)
     *     - Core <picture><source type='image/webp'> selection + lazy
     *       data-src / data-original fallback when src/srcset are absent */
    {
        static const unsigned char k_bad_webp[16] = {
            'R', 'I', 'F', 'F', 8, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' '
        };
        static const char k_html10[] =
            "<!doctype html><html><head><style>"
            "html,body{margin:0;padding:0;background:#ffffff;}"
            "img{display:block;width:24px;height:24px;}"
            "</style></head><body>"
            "<picture><source type='image/webp' srcset='http://test.local/pic.webp 1x'>"
            "<img id='wpic' src='http://test.local/fallback.png'></picture>"
            "<img id='l1' data-src='http://test.local/lazy1.webp'>"
            "<img id='l2' data-original='http://test.local/lazy2.webp'>"
            "</body></html>";
        PIMAGE_BITMAP wbmp = NULL;
        int ww = 0, wh = 0;
        int found = 0, fetched = 0;

        if (PImage_CreateBitmapFromMemory(
                (const char *) g_compat1396_webp_vp8l_red,
                (int) sizeof(g_compat1396_webp_vp8l_red), &wbmp) != PIMAGE_OK ||
                wbmp == NULL ||
                PImage_BitmapGetInfo(wbmp, &ww, &wh) != PIMAGE_OK ||
                ww != 4 || wh != 4) {
            if (wbmp != NULL) { PImage_FreeBitmap(wbmp); }
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "VP8L red WebP decode failed (%dx%d)", ww, wh);
            goto done;
        }
        PImage_FreeBitmap(wbmp);
        wbmp = NULL;

        if (PImage_CreateBitmapFromMemory(
                (const char *) g_compat1396_webp_vp8_blue,
                (int) sizeof(g_compat1396_webp_vp8_blue), &wbmp) != PIMAGE_OK ||
                wbmp == NULL ||
                PImage_BitmapGetInfo(wbmp, &ww, &wh) != PIMAGE_OK ||
                ww != 4 || wh != 4) {
            if (wbmp != NULL) { PImage_FreeBitmap(wbmp); }
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "VP8 blue WebP decode failed (%dx%d)", ww, wh);
            goto done;
        }
        PImage_FreeBitmap(wbmp);
        wbmp = NULL;

        if (PImage_CreateBitmapFromMemory((const char *) k_bad_webp,
                (int) sizeof(k_bad_webp), &wbmp) == PIMAGE_OK || wbmp != NULL) {
            if (wbmp != NULL) { PImage_FreeBitmap(wbmp); }
            strcpy(g_compat1396_error, "corrupt WebP did not fail closed");
            goto done;
        }

        PCore_FreeDocument(doc9); doc9 = NULL;
        doc10 = PCore_ParseHTML(k_html10, (unsigned int) strlen(k_html10));
        if (doc10 == NULL) {
            strcpy(g_compat1396_error, "doc10 parse failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc10, NULL) != 0 ||
                PCore_FetchImageResources(doc10, compat1396_webp_fetch,
                        compat1396_webp_free, NULL, &found, &fetched) != 0 ||
                found != 3 || fetched != 3 ||
                PCore_LayoutDocument(doc10, 480, 640) != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc10 WebP/lazy fetch failed (found=%d fetched=%d)",
                    found, fetched);
            goto done;
        }
        PCore_PaintDocument(doc10, dc, 0, 0);
        if (!compat1396_rect(doc10, "wpic", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc10 wpic rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetRValue(px) < 180 || GetGValue(px) > 80 || GetBValue(px) > 80) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc10 picture WebP pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        if (!compat1396_rect(doc10, "l1", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc10 l1 rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetRValue(px) < 180 || GetGValue(px) > 80 || GetBValue(px) > 80) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc10 data-src WebP pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        if (!compat1396_rect(doc10, "l2", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc10 l2 rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetBValue(px) < 170 || GetRValue(px) > 70) {
            int wx = 0, wy = 0, ww2 = 0, wh2 = 0;
            int lx = 0, ly = 0, lw2 = 0, lh2 = 0;
            compat1396_rect(doc10, "wpic", &wx, &wy, &ww2, &wh2);
            compat1396_rect(doc10, "l1", &lx, &ly, &lw2, &lh2);
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc10 data-original WebP pixel mismatch: 0x%06lx wpic=(%d,%d %dx%d) l1=(%d,%d %dx%d) l2=(%d,%d %dx%d)",
                    (unsigned long) px, wx, wy, ww2, wh2, lx, ly, lw2, lh2,
                    x1, y1, w1, h1);
            goto done;
        }
    }

    /* 18. Round 10 real-site visual fidelity invariants:
     *     - object-fit: contain (aspect preserved, letterboxed) & cover (clipped)
     *     - background-size: contain & background: ... center/cover
     *     - CSS SVG fill: <color> overriding presentation fill="none" on root
     *       and child SVG elements */
    {
        static const char k_html11[] =
            "<!doctype html><html><head><style>"
            "html,body{margin:0;padding:0;background:#ffffff;}"
            "#ofc,#ofv,#bgc,#bgv{display:block;width:40px;height:40px;"
            "margin:10px 0 0 20px;background:#eeeeee;}"
            "#ofc{object-fit:contain;}"
            "#ofv{object-fit:cover;}"
            "#bgc{background-image:url(http://test.local/rect8x2.bmp);"
            "background-repeat:no-repeat;background-position:center;"
            "background-size:contain;}"
            "#bgv{background:#eeeeee url(http://test.local/rect8x2.bmp) "
            "no-repeat center/cover;}"
            ".sfill{fill:#cc2222;}"
            ".cfill{fill:#2244cc;}"
            "#svgwrap{margin:10px 0 0 20px;width:40px;height:40px;}"
            "</style></head><body>"
            "<img id='ofc' src='http://test.local/rect8x2.bmp'>"
            "<img id='ofv' src='http://test.local/rect8x2.bmp'>"
            "<div id='bgc'></div>"
            "<div id='bgv'></div>"
            "<div id='svgwrap'><svg id='svg1' width='40' height='40' "
            "viewBox='0 0 40 40' fill='none' class='sfill'>"
            "<rect x='0' y='0' width='20' height='40'/>"
            "<rect class='cfill' x='20' y='0' width='20' height='40'/>"
            "</svg></div>"
            "</body></html>";
        int found = 0, fetched = 0;

        PCore_FreeDocument(doc10); doc10 = NULL;
        doc11 = PCore_ParseHTML(k_html11, (unsigned int) strlen(k_html11));
        if (doc11 == NULL) {
            strcpy(g_compat1396_error, "doc11 parse failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc11, NULL) != 0 ||
                PCore_FetchImageResources(doc11, compat1396_webp_fetch,
                        compat1396_webp_free, NULL, &found, &fetched) != 0 ||
                found < 2 || fetched < 2 ||
                PCore_LayoutDocument(doc11, 480, 640) != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 fetch/layout failed (found=%d fetched=%d)",
                    found, fetched);
            goto done;
        }
        PCore_PaintDocument(doc11, dc, 0, 0);

        /* object-fit: contain (4:1 image inside 40x40 -> 40x10 centered at y+15..y+25) */
        if (!compat1396_rect(doc11, "ofc", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc11 ofc rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 20, y1 + 4);
        if (GetRValue(px) < 200 || GetGValue(px) < 200 || GetBValue(px) < 200) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:contain missing top letterbox: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 20);
        if (GetRValue(px) < 180 || GetGValue(px) > 60 || GetBValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:contain left red mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 30, y1 + 20);
        if (GetBValue(px) < 180 || GetRValue(px) > 60 || GetGValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:contain right blue mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* object-fit: cover (4:1 image inside 40x40 -> 160x40 clipped to 40x40) */
        if (!compat1396_rect(doc11, "ofv", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc11 ofv rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 5, y1 + 5);
        if (GetRValue(px) < 180 || GetGValue(px) > 60 || GetBValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:cover top-left not filled red: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 35, y1 + 5);
        if (GetBValue(px) < 180 || GetRValue(px) > 60 || GetGValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:cover top-right not filled blue: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 - 6, y1 + 20);
        if (GetRValue(px) < 230 || GetGValue(px) < 230 || GetBValue(px) < 230) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:cover bled left outside box: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 46, y1 + 20);
        if (GetRValue(px) < 230 || GetGValue(px) < 230 || GetBValue(px) < 230) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 object-fit:cover bled right outside box: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* background-size: contain */
        if (!compat1396_rect(doc11, "bgc", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc11 bgc rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 20, y1 + 4);
        if (GetRValue(px) < 200 || GetGValue(px) < 200 || GetBValue(px) < 200) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 background-size:contain missing top letterbox: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 20);
        if (GetRValue(px) < 180 || GetGValue(px) > 60 || GetBValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 background-size:contain left red mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 30, y1 + 20);
        if (GetBValue(px) < 180 || GetRValue(px) > 60 || GetGValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 background-size:contain right blue mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* background: ... center/cover */
        if (!compat1396_rect(doc11, "bgv", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc11 bgv rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 5, y1 + 5);
        if (GetRValue(px) < 180 || GetGValue(px) > 60 || GetBValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 background center/cover top-left not red: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 46, y1 + 20);
        if (GetRValue(px) < 230 || GetGValue(px) < 230 || GetBValue(px) < 230) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 background center/cover bled outside box: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* CSS SVG fill overriding fill='none' on root <svg> and child <rect> */
        if (!compat1396_rect(doc11, "svgwrap", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc11 svgwrap rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 10, y1 + 20);
        if (GetRValue(px) < 170 || GetGValue(px) > 70 || GetBValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 CSS SVG root fill override failed: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x1 + 30, y1 + 20);
        if (GetBValue(px) < 170 || GetRValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc11 CSS SVG child fill override failed: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
    }

    /* 19. Round 11 real-site invariants (Baidu mobile & legacy mobile web):
     *     - HTML5 ASCII whitespace (\n/\r/\t) in class="..." via libdom
     *     - Legacy 2009 flexbox (display:-webkit-box/-moz-box/box, -webkit-box-flex,
     *       -webkit-box-pack) keeping search input + button horizontal, while
     *       -webkit-box + -webkit-line-clamp stays block & height-clamped
     *     - Bounded base64 raster data:image/png;base64,... CSS background
     *     - Inline style="--var:..." fallback resolved without clobbering :root */
    {
        static const char k_html12[] =
            "<!doctype html><html><head><style>"
            ":root{--root-bg:#22aa44;}"
            "html,body{margin:0;padding:0;background:#ffffff;font-family:sans-serif;font-size:14px;}"
            ".ml1.ml2{width:64px;height:20px;background:#22aa44;}"
            "#lwrap{display:-moz-box;display:-webkit-box;display:box;width:300px;}"
            "#lleft{-webkit-box-flex:1;-moz-box-flex:1;box-flex:1;height:36px;background:#eeeeee;}"
            "#lbtn{width:78px;height:36px;border:0;margin:0;padding:0;background:#4e6ef2;color:#ffffff;}"
            "#clamp{display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;"
            "width:80px;font-size:14px;line-height:18px;}"
            "#dpng{width:24px;height:24px;"
            "background:url(data:image/png;base64,"
            "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEklEQVR4nGO8IyLCwMDAxAAGAA0iAQi1toQdAAAAAElFTkSuQmCC) "
            "no-repeat;background-size:100% 100%;}"
            ".chip{width:24px;height:24px;background:var(--chip-bg);}"
            ".rkeep{width:24px;height:24px;background:var(--root-bg);}"
            ".op1.op2 .op3{opacity:0;width:24px;height:24px;background:#cc2222;}"
            ".pbg{position:relative;width:24px;height:24px;}"
            ".pbg::after{content:'';display:block;width:24px;height:24px;"
            "background:url(data:image/png;base64,"
            "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEklEQVR4nGO8IyLCwMDAxAAGAA0iAQi1toQdAAAAAElFTkSuQmCC) "
            "no-repeat;background-size:100% 100%;}"
            "</style><style>.op3{color:#111111;}</style></head><body>"
            "<div id='ml' class='\n  ml1\t\r\n  ml2 \n'></div>"
            "<div id='lwrap'><div id='lleft'></div><button id='lbtn' type='submit'>Go</button></div>"
            "<div id='clamp'>one two three four five six seven eight nine ten eleven twelve</div>"
            "<div id='dpng'></div>"
            "<div style='--chip-bg:#2244cc;--root-bg:#cc2222;'><div id='chip' class='chip'></div></div>"
            "<div id='rkeep' class='rkeep'></div>"
            "<div class='op1 op2'><div id='opbox' class='op3' style='opacity:1;'></div></div>"
            "<div id='pbg' class='pbg'></div>"
            "</body></html>";

        PCore_FreeDocument(doc11); doc11 = NULL;
        doc12 = PCore_ParseHTML(k_html12, (unsigned int) strlen(k_html12));
        if (doc12 == NULL) {
            strcpy(g_compat1396_error, "doc12 parse failed");
            goto done;
        }
        PCore_SetDeviceViewport(480, 640, 96);
        if (PCore_StyleDocument(doc12, NULL) != 0 ||
                PCore_FetchImageResources(doc12, compat1396_webp_fetch,
                        compat1396_webp_free, NULL, NULL, NULL) != 0 ||
                PCore_LayoutDocument(doc12, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc12 style/fetch/layout failed");
            goto done;
        }
        PCore_PaintDocument(doc12, dc, 0, 0);

        /* Multi-line class attribute matched .ml1.ml2 */
        if (!compat1396_rect(doc12, "ml", &x1, &y1, &w1, &h1) ||
                w1 != 64 || h1 != 20) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 multiline class attr failed: %dx%d", w1, h1);
            goto done;
        }

        /* Legacy -webkit-box row placed lleft and lbtn side-by-side */
        if (!compat1396_rect(doc12, "lleft", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc12, "lbtn", &x2, &y2, &w2, &h2) ||
                y1 != y2 || x2 < x1 + 200 || w1 < 200 || w2 < 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 legacy -webkit-box failed: lleft=(%d,%d %dx%d) lbtn=(%d,%d %dx%d)",
                    x1, y1, w1, h1, x2, y2, w2, h2);
            goto done;
        }

        /* -webkit-box with -webkit-line-clamp stayed height-clamped */
        if (!compat1396_rect(doc12, "clamp", &x1, &y1, &w1, &h1) ||
                h1 <= 0 || h1 > 55) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 -webkit-line-clamp height regression: %dx%d", w1, h1);
            goto done;
        }

        /* data:image/png;base64 CSS background decoded and painted red */
        if (!compat1396_rect(doc12, "dpng", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc12 dpng rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetRValue(px) < 180 || GetGValue(px) > 60 || GetBValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 data:image/png;base64 pixel mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* Inline --chip-bg resolved to blue while :root --root-bg stayed green */
        if (!compat1396_rect(doc12, "chip", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc12, "rkeep", &x2, &y2, &w2, &h2)) {
            strcpy(g_compat1396_error, "doc12 chip/rkeep rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetBValue(px) < 170 || GetRValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 inline --chip-bg mismatch: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
        px = GetPixel(dc, x2 + 12, y2 + 12);
        if (GetGValue(px) < 140 || GetRValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 inline var clobbered :root --root-bg: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* Inline style='opacity:1;' outranks earlier higher-specificity opacity:0 */
        if (!compat1396_rect(doc12, "opbox", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc12 opbox rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetRValue(px) < 170 || GetGValue(px) > 70 || GetBValue(px) > 70) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 inline style specificity failed (opacity:0 won): 0x%06lx",
                    (unsigned long) px);
            goto done;
        }

        /* ::after pseudo-element background-image fetched and attached */
        if (!compat1396_rect(doc12, "pbg", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc12 pbg rect missing");
            goto done;
        }
        px = GetPixel(dc, x1 + 12, y1 + 12);
        if (GetRValue(px) < 180 || GetGValue(px) > 60 || GetBValue(px) > 60) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc12 ::after background-image missing: 0x%06lx",
                    (unsigned long) px);
            goto done;
        }
    }

    /* 20. Batch A real-site & small-screen invariants:
     *     - LibCSS flex shorthand: flex: 0 0 54px and flex: 1 0 auto parsed
     *       properly (shrink before basis when grow is already parsed)
     *     - Replaced <img> with height:100% inside flex item resolves ancestor
     *       definite height so flex centering does not shift logo off-center
     *     - Low effective DPI viewport scaling (240x242 @ 48 DPI => 480x484
     *       CSS viewport) triggers @media (min-width: 400px) and scales 0.5x */
    {
        static const char k_html13[] =
            "<!doctype html><html><head><style>"
            "html,body{margin:0;padding:0;background:#ffffff;}"
            "#fbar{display:flex;width:240px;height:40px;}"
            "#flogo{flex:0 0 54px;width:54px;height:40px;background:#ffd200;}"
            "#finp{flex:1 0 auto;min-width:0;height:40px;background:#eeeeee;}"
            "#fbtn{flex:0 0 60px;width:60px;height:40px;background:#4e6ef2;}"
            "#clogo{display:flex;width:240px;height:40px;justify-content:center;}"
            "#clogo a{display:block;height:100%;}"
            "#clogo img{height:100%;max-width:200px;}"
            "#mqscale{width:240px;height:20px;background:#0080ff;}"
            "@media (min-width:400px){#mqscale{height:40px;}}"
            "</style></head><body>"
            "<div id='fbar'><div id='flogo'></div><div id='finp'></div><div id='fbtn'></div></div>"
            "<div id='clogo'><a id='clink' href='#'><img id='cimg' src='http://test.local/rect8x2.bmp'></a></div>"
            "<div id='mqscale'></div>"
            "</body></html>";

        PCore_FreeDocument(doc12); doc12 = NULL;
        doc13 = PCore_ParseHTML(k_html13, (unsigned int) strlen(k_html13));
        if (doc13 == NULL) {
            strcpy(g_compat1396_error, "doc13 parse failed");
            goto done;
        }
        /* First pass: 240x242 @ 96 DPI (1x native QVGA) */
        PCore_SetDeviceViewport(240, 242, 96);
        if (PCore_StyleDocument(doc13, NULL) != 0 ||
                PCore_FetchImageResources(doc13, compat1396_webp_fetch,
                        compat1396_webp_free, NULL, NULL, NULL) != 0 ||
                PCore_LayoutDocument(doc13, 240, 242) != 0) {
            strcpy(g_compat1396_error, "doc13 1x layout failed");
            goto done;
        }
        if (!compat1396_rect(doc13, "flogo", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc13, "finp", &x2, &y2, &w2, &h2) ||
                w1 < 50 || w1 > 58 || w2 < 120 || x2 < 50) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc13 flex:0 0 54px / 1 0 auto failed: flogo=%dx%d finp=(%d,%d %dx%d)",
                    w1, h1, x2, y2, w2, h2);
            goto done;
        }
        /* 4:1 bitmap (16x4) with height:100% of 40px => width 160px centered in 240px => x~40 */
        if (!compat1396_rect(doc13, "cimg", &x1, &y1, &w1, &h1) ||
                w1 < 150 || w1 > 170 || x1 < 30 || x1 > 50) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc13 flex height:100%% img centering failed: cimg=(%d,%d %dx%d)",
                    x1, y1, w1, h1);
            goto done;
        }
        if (!compat1396_rect(doc13, "mqscale", &x1, &y1, &w1, &h1) || h1 != 20) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc13 1x mqscale expected h=20, got %d", h1);
            goto done;
        }
        /* Second pass: 240x242 @ 48 DPI (2x declared viewport => 480x484 CSS px).
         * compat1396_rect reports CSS px (240x40 matching @media min-width:400px),
         * while rendered device pixels scale 0.5x to ~120x20 on the 240px canvas. */
        PCore_SetDeviceViewport(240, 242, 48);
        if (PCore_StyleDocument(doc13, NULL) != 0 ||
                PCore_LayoutDocument(doc13, 240, 242) != 0) {
            strcpy(g_compat1396_error, "doc13 2x scaled layout failed");
            goto done;
        }
        if (!compat1396_rect(doc13, "mqscale", &x1, &y1, &w1, &h1) ||
                w1 < 236 || w1 > 244 || h1 < 38 || h1 > 42) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc13 2x viewport CSSOM failed: mqscale=%dx%d (expected ~240x40 CSS px)",
                    w1, h1);
            goto done;
        }
        {
            RECT fill13;
            int py_mid;
            COLORREF px_in;
            COLORREF px_out;

            fill13.left = 0; fill13.top = 0; fill13.right = 480; fill13.bottom = 640;
            FillRect(dc, &fill13, (HBRUSH) GetStockObject(WHITE_BRUSH));
            PCore_PaintDocument(doc13, dc, 0, 0);
            py_mid = MulDiv(y1 + h1 / 2, 48, 96);
            px_in = GetPixel(dc, 60, py_mid);
            px_out = GetPixel(dc, 140, py_mid);
            if (GetRValue(px_in) > 32 || GetBValue(px_in) < 200 ||
                    GetRValue(px_out) < 240 || GetGValue(px_out) < 240 ||
                    GetBValue(px_out) < 240) {
                _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                        "doc13 2x rendered pixel scale failed at y=%d: in=0x%06lx out=0x%06lx",
                        py_mid, (unsigned long) px_in, (unsigned long) px_out);
                goto done;
            }
        }
        PCore_SetDeviceViewport(480, 640, 96);
        PCore_FreeDocument(doc13);
        doc13 = NULL;

        /* Step 20b: Verify >4x PNG downscale (512x128 RGBA PNG -> 80x20, 6.4x)
         * succeeds cleanly on WM6 imaging.dll (m.baidu.com logo at Auto/2x).
         * Release each intermediate buffer immediately to avoid WM6 Slot-0 pressure. */
        {
            unsigned char *rgba;
            PIMAGE_BITMAP src_bmp;
            PIMAGE_BITMAP png_bmp;
            unsigned char *png_data;
            int png_len;
            int i;
            int rc_step;
            int err_stage = 0;
            unsigned long err_hr = 0;
            RECT clear_rc;
            COLORREF px_logo;

            rgba = (unsigned char *) malloc(512U * 128U * 4U);
            src_bmp = NULL;
            png_bmp = NULL;
            png_data = NULL;
            png_len = 0;
            if (rgba == NULL) {
                strcpy(g_compat1396_error, "doc13 png alloc failed");
                goto done;
            }
            for (i = 0; i < 512 * 128; i++) {
                rgba[i * 4 + 0] = 220; /* B */
                rgba[i * 4 + 1] = 40;  /* G */
                rgba[i * 4 + 2] = 20;  /* R */
                rgba[i * 4 + 3] = 255; /* A */
            }
            rc_step = PImage_CreateBitmapFromPixels(rgba, 512 * 128 * 4,
                    512, 128, 512 * 4, PIMAGE_PIXEL_BGRA32, &src_bmp);
            free(rgba);
            rgba = NULL;
            if (rc_step != PIMAGE_OK || src_bmp == NULL) {
                PImage_BitmapLastError(&err_stage, &err_hr);
                _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                        "doc13 512x128 CreateBitmapFromPixels failed: rc=%d st=%d hr=0x%08lx",
                        rc_step, err_stage, err_hr);
                goto done;
            }
            rc_step = PImage_EncodeBitmap(src_bmp, PIMAGE_ENCODE_PNG,
                    &png_data, &png_len);
            PImage_FreeBitmap(src_bmp);
            src_bmp = NULL;
            if (rc_step != PIMAGE_OK || png_data == NULL || png_len <= 0) {
                PImage_BitmapLastError(&err_stage, &err_hr);
                if (png_data != NULL) { PImage_FreeBuffer(png_data); }
                _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                        "doc13 512x128 EncodeBitmap(PNG) failed: rc=%d st=%d hr=0x%08lx",
                        rc_step, err_stage, err_hr);
                goto done;
            }
            rc_step = PImage_CreateBitmapFromMemory((const char *) png_data,
                    png_len, &png_bmp);
            PImage_FreeBuffer(png_data);
            png_data = NULL;
            if (rc_step != PIMAGE_OK || png_bmp == NULL) {
                PImage_BitmapLastError(&err_stage, &err_hr);
                _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                        "doc13 512x128 CreateBitmapFromMemory(PNG) failed: rc=%d st=%d hr=0x%08lx",
                        rc_step, err_stage, err_hr);
                goto done;
            }
            clear_rc.left = 0; clear_rc.top = 0; clear_rc.right = 120; clear_rc.bottom = 40;
            FillRect(dc, &clear_rc, (HBRUSH) GetStockObject(WHITE_BRUSH));
            if (PImage_DrawBitmap(png_bmp, dc, 10, 10, 80, 20) != PIMAGE_OK) {
                PImage_BitmapLastError(&err_stage, &err_hr);
                PImage_FreeBitmap(png_bmp);
                _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                        "doc13 >4x PNG downscale PImage_DrawBitmap failed: st=%d hr=0x%08lx",
                        err_stage, err_hr);
                goto done;
            }
            px_logo = GetPixel(dc, 50, 20);
            PImage_FreeBitmap(png_bmp);
            if (GetBValue(px_logo) < 160 || GetRValue(px_logo) > 80) {
                _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                        "doc13 >4x PNG downscale pixel mismatch: 0x%06lx",
                        (unsigned long) px_logo);
                goto done;
            }
        }
    }

    /* Step 21: Batch B rendering coverage & small-screen visual polish:
     *   - Flexbox 4.5 auto min-size capped by specified width (Sohu 54px logo)
     *   - PCore_TextInputHasBorder (author border:none vs unstyled vs override)
     *   - sr-only / visually-hidden 1x1 absolute overflow:hidden suppression
     *   - display:contents unwrapping into flex container
     *   - aspect-ratio: 16/9 height derivation
     *   - border-radius: 12px GDI RoundRect corner cutout */
    {
        static const char k_html14[] =
            "<!doctype html><html><head><style>"
            "html,body{margin:0;padding:0;background:#ffffff;}"
            ".hdr{display:flex;width:240px;}"
            ".logo{display:flex;flex:0 0 54px;width:54px;height:28px;}"
            ".logo img{display:block;width:100%;}"
            ".srch{flex:1;height:28px;}"
            ".in0{border:none;width:100px;height:20px;}"
            ".in1{width:100px;height:20px;}"
            ".in2{border:none;border:1px solid #333333;width:100px;height:20px;}"
            ".sr{position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0,0,0,0);}"
            ".fx{display:flex;width:200px;}"
            ".wrap{display:contents;}"
            ".fi{flex:1;height:20px;}"
            ".ar{width:160px;aspect-ratio:16 / 9;background:#eeeeee;}"
            ".rad{width:60px;height:30px;background:#0000ff;border-radius:12px;}"
            "</style></head><body>"
            "<div class='hdr'>"
            "<div id='b14_logo' class='logo'><img width='244' height='120' alt='SOHU'></div>"
            "<div id='b14_srch' class='srch'>Search</div>"
            "</div>"
            "<form>"
            "<input id='b14_in0' class='in0' type='text'>"
            "<input id='b14_in1' class='in1' type='text'>"
            "<input id='b14_in2' class='in2' type='text'>"
            "</form>"
            "<span id='b14_sr' class='sr'>Hidden screen-reader label</span>"
            "<div class='fx'><div class='wrap'>"
            "<div id='b14_c1' class='fi'>A</div>"
            "<div id='b14_c2' class='fi'>B</div>"
            "</div></div>"
            "<div id='b14_ar' class='ar'></div>"
            "<div id='b14_rad' class='rad'></div>"
            "</body></html>";
        int has_b0 = -1, has_b1 = -1, has_b2 = -1;
        RECT fill14;
        COLORREF px_corner, px_mid;

        PCore_SetDeviceViewport(480, 640, 96);
        doc14 = PCore_ParseHTML(k_html14, (unsigned int) strlen(k_html14));
        if (doc14 == NULL ||
                PCore_StyleDocument(doc14, NULL) != 0 ||
                PCore_LayoutDocument(doc14, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc14 Batch B layout failed");
            goto done;
        }
        /* 1. Flexbox 4.5: 54px flex item containing 244px wide img stays 54px. */
        if (!compat1396_rect(doc14, "b14_logo", &x1, &y1, &w1, &h1) ||
                w1 < 50 || w1 > 58) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 flex auto-min logo stretched: w=%d (expected ~54)", w1);
            goto done;
        }
        if (!compat1396_rect(doc14, "b14_srch", &x2, &y2, &w2, &h2) ||
                x2 < 50 || x2 > 60 || w2 < 170) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 flex sibling compressed: x=%d w=%d", x2, w2);
            goto done;
        }
        /* 2. PCore_TextInputHasBorder: border:none -> 0, unstyled -> 1, override -> 1. */
        if (PCore_TextInputHasBorder(doc14, 0, &has_b0) != 0 || has_b0 != 0 ||
                PCore_TextInputHasBorder(doc14, 1, &has_b1) != 0 || has_b1 != 1 ||
                PCore_TextInputHasBorder(doc14, 2, &has_b2) != 0 || has_b2 != 1) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 TextInputHasBorder mismatch: b0=%d b1=%d b2=%d (expected 0,1,1)",
                    has_b0, has_b1, has_b2);
            goto done;
        }
        /* 3. sr-only element must be suppressed from layout tree. */
        if (compat1396_rect(doc14, "b14_sr", &x1, &y1, &w1, &h1)) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 sr-only element unexpectedly laid out: %dx%d", w1, h1);
            goto done;
        }
        /* 4. display:contents unwraps children as direct horizontal flex items. */
        if (!compat1396_rect(doc14, "b14_c1", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc14, "b14_c2", &x2, &y2, &w2, &h2) ||
                y1 != y2 || x2 < x1 + 90 || w1 < 95 || w1 > 105 ||
                w2 < 95 || w2 > 105) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 display:contents flex unwrap failed: c1=(%d,%d %dx%d) c2=(%d,%d %dx%d)",
                    x1, y1, w1, h1, x2, y2, w2, h2);
            goto done;
        }
        /* 5. aspect-ratio: 16/9 on 160px wide block -> height ~90px. */
        if (!compat1396_rect(doc14, "b14_ar", &x1, &y1, &w1, &h1) ||
                w1 < 158 || w1 > 162 || h1 < 88 || h1 > 92) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 aspect-ratio 16/9 failed: %dx%d (expected 160x90)", w1, h1);
            goto done;
        }
        /* 6. border-radius: 12px paints rounded corners (outer corner stays white). */
        if (!compat1396_rect(doc14, "b14_rad", &x1, &y1, &w1, &h1) ||
                w1 < 58 || h1 < 28) {
            strcpy(g_compat1396_error, "doc14 border-radius box missing");
            goto done;
        }
        fill14.left = 0; fill14.top = 0; fill14.right = 480; fill14.bottom = 640;
        FillRect(dc, &fill14, (HBRUSH) GetStockObject(WHITE_BRUSH));
        PCore_PaintDocument(doc14, dc, 0, 0);
        px_corner = GetPixel(dc, x1, y1);
        px_mid = GetPixel(dc, x1 + 30, y1 + 15);
        if (GetRValue(px_corner) < 240 || GetGValue(px_corner) < 240 ||
                GetBValue(px_corner) < 240 ||
                GetRValue(px_mid) > 30 || GetGValue(px_mid) > 30 ||
                GetBValue(px_mid) < 220) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc14 border-radius corner pixel failed at (%d,%d): corner=0x%06lx mid=0x%06lx",
                    x1, y1, (unsigned long) px_corner, (unsigned long) px_mid);
            goto done;
        }
    }

    /* 22. CSS hit-test stacking order, opacity:0, and visibility:hidden:
     *     - Earlier full-screen background layer and z-index:-1 layer must not
     *       intercept hits meant for a foreground submit button or link.
     *     - Later opacity:0 and visibility:hidden overlays must not block hits.
     *     - Visible higher z-index overlay must still win over lower sibling. */
    {
        static const char k_html15[] =
            "<!doctype html><html><head><style>"
            "body{margin:0;}"
            ".skin{position:fixed;top:0;left:0;width:100%;height:100%;z-index:-1;}"
            ".early-bg{position:fixed;top:0;left:0;width:100%;height:100%;}"
            ".main{position:relative;padding:24px;}"
            "#b15_btn{display:inline-block;width:90px;height:36px;}"
            "#b15_lnk{display:inline-block;width:90px;height:28px;margin-top:12px;}"
            ".ghost-op{position:fixed;top:0;left:0;width:100%;height:100%;opacity:0;z-index:50;}"
            ".ghost-vis{position:fixed;top:0;left:0;width:100%;height:100%;visibility:hidden;z-index:60;}"
            ".zwrap{position:relative;height:40px;margin-top:12px;}"
            ".ztop{position:absolute;top:0;left:0;width:100px;height:30px;z-index:10;}"
            ".zbot{position:absolute;top:0;left:0;width:100px;height:30px;z-index:1;}"
            "</style></head><body>"
            "<div class='skin'></div>"
            "<div class='early-bg'></div>"
            "<div class='main'>"
            "<form id='b15_form' action='/s' method='get'>"
            "<input id='b15_kw' name='word' value='hello'>"
            "<button id='b15_btn' type='submit'>Go</button>"
            "</form>"
            "<div><a id='b15_lnk' href='/next'>Next</a></div>"
            "<div class='zwrap'>"
            "<a id='b15_top' class='ztop' href='/top'>Top</a>"
            "<a id='b15_bot' class='zbot' href='/bot'>Bot</a>"
            "</div>"
            "</div>"
            "<div class='ghost-op'><span>hidden opacity</span></div>"
            "<div class='ghost-vis'><span>hidden visibility</span></div>"
            "</body></html>";
        PCoreFormValidationInfo vinfo;
        PCoreFormSubmissionInfo sinfo;
        char action_buf[64];
        char body_buf[128];
        char href_buf[64];
        int cx, cy, rc_v, rc_s, rc_l;

        PCore_SetDeviceViewport(480, 640, 96);
        doc15 = PCore_ParseHTML(k_html15, (unsigned int) strlen(k_html15));
        if (doc15 == NULL ||
                PCore_StyleDocument(doc15, NULL) != 0 ||
                PCore_LayoutDocument(doc15, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc15 hit-test layout failed");
            goto done;
        }
        if (!compat1396_rect(doc15, "b15_btn", &x1, &y1, &w1, &h1) ||
                w1 < 40 || h1 < 20) {
            strcpy(g_compat1396_error, "doc15 submit button rect missing");
            goto done;
        }
        cx = x1 + w1 / 2;
        cy = y1 + h1 / 2;
        memset(&vinfo, 0, sizeof(vinfo));
        rc_v = PCore_FormValidationAt(doc15, cx, cy, &vinfo);
        if (rc_v != 1 || !vinfo.valid) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc15 FormValidationAt(%d,%d) failed: rc=%d valid=%d",
                    cx, cy, rc_v, vinfo.valid);
            goto done;
        }
        memset(&sinfo, 0, sizeof(sinfo));
        action_buf[0] = '\0';
        body_buf[0] = '\0';
        rc_s = PCore_FormSubmissionAt(doc15, cx, cy, &sinfo,
                action_buf, (int) sizeof(action_buf),
                body_buf, (int) sizeof(body_buf));
        if (rc_s != 1 || strcmp(action_buf, "/s") != 0 ||
                strcmp(body_buf, "word=hello") != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc15 FormSubmissionAt failed: rc=%d action=%s body=%s",
                    rc_s, action_buf, body_buf);
            goto done;
        }
        if (!compat1396_rect(doc15, "b15_lnk", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc15 link rect missing");
            goto done;
        }
        href_buf[0] = '\0';
        rc_l = PCore_LinkAt(doc15, x1 + w1 / 2, y1 + h1 / 2,
                href_buf, (int) sizeof(href_buf));
        if (rc_l != 1 || strcmp(href_buf, "/next") != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc15 LinkAt foreground failed: rc=%d href=%s",
                    rc_l, href_buf);
            goto done;
        }
        if (!compat1396_rect(doc15, "b15_top", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc15 ztop rect missing");
            goto done;
        }
        href_buf[0] = '\0';
        rc_l = PCore_LinkAt(doc15, x1 + w1 / 2, y1 + h1 / 2,
                href_buf, (int) sizeof(href_buf));
        if (rc_l != 1 || strcmp(href_buf, "/top") != 0) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc15 z-index:10 hit-test failed: rc=%d href=%s",
                    rc_l, href_buf);
            goto done;
        }
    }

    /* 23. Visual/layout batch:
     *     - Unrounded boxes must NOT get accidental 2px border-radius rounding,
     *       while explicit border-radius:12px still rounds and border-radius:0
     *       resets back to sharp corners.
     *     - position:absolute <img> (both display:block and display:inline)
     *       inside a padding-bottom responsive card aligns to right:0 with
     *       padding-box percentage width/height.
     *     - Static CSS transform:translate(-50%,-50%) centers absolute boxes
     *       and transform:none resets translate back to 0.
     *     - scrollbar-width:none and ::-webkit-scrollbar{display:none}
     *       suppress scrollbar chrome and bottom padding reservation. */
    {
        static const char k_html16[] =
            "<!doctype html><html><head><style>"
            "html,body{margin:0;padding:0;background:#ffffff;}"
            "#b16_sharp{width:60px;height:30px;background:#0000ff;}"
            "#b16_reset{width:60px;height:30px;background:#0000ff;"
            "border-radius:12px;border-radius:0;}"
            "#b16_rad{width:60px;height:30px;background:#0000ff;border-radius:12px;}"
            ".card{position:relative;width:300px;padding-bottom:100px;background:#eeeeee;}"
            ".card img.blk{display:block;position:absolute;top:0;right:0;width:30%;height:100%;}"
            ".card img.inl{position:absolute;bottom:0;right:0;width:60px;height:40px;}"
            ".trwrap{position:relative;width:400px;height:100px;background:#fafafa;}"
            "#b16_tr{position:absolute;left:50%;top:50%;width:100px;height:40px;"
            "transform:translate(-50%,-50%);background:#cc0000;}"
            "#b16_tr0{position:absolute;left:50%;top:0;width:80px;height:20px;"
            "transform:translate(-50%);transform:none;background:#008800;}"
            "#b16_sb1{width:120px;height:30px;overflow-x:scroll;scrollbar-width:none;"
            "background:#00cc00;}"
            "#b16_sb2{width:120px;height:30px;overflow-x:scroll;background:#00cc00;}"
            "#b16_sb2::-webkit-scrollbar{display:none;}"
            ".wide{width:300px;height:8px;}"
            "</style></head><body>"
            "<div id='b16_sharp'></div>"
            "<div id='b16_reset'></div>"
            "<div id='b16_rad'></div>"
            "<div class='card'>"
            "<img id='b16_img_blk' class='blk' width='20' height='20' "
            "src='data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEklEQVR4nGO8IyLCwMDAxAAGAA0iAQi1toQdAAAAAElFTkSuQmCC'>"
            "<img id='b16_img_inl' class='inl' width='20' height='20' "
            "src='data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEklEQVR4nGO8IyLCwMDAxAAGAA0iAQi1toQdAAAAAElFTkSuQmCC'>"
            "</div>"
            "<div class='trwrap'>"
            "<div id='b16_tr'></div>"
            "<div id='b16_tr0'></div>"
            "</div>"
            "<div id='b16_sb1'><div class='wide'></div></div>"
            "<div id='b16_sb2'><div class='wide'></div></div>"
            "</body></html>";
        RECT fill16;
        COLORREF px_c;
        int img_x = 0, img_y = 0, img_w = 0, img_h = 0;

        PCore_SetDeviceViewport(480, 640, 96);
        doc16 = PCore_ParseHTML(k_html16, (unsigned int) strlen(k_html16));
        if (doc16 == NULL ||
                PCore_StyleDocument(doc16, NULL) != 0 ||
                PCore_LayoutDocument(doc16, 480, 640) != 0) {
            strcpy(g_compat1396_error, "doc16 visual/layout batch failed");
            goto done;
        }
        fill16.left = 0; fill16.top = 0; fill16.right = 480; fill16.bottom = 640;
        FillRect(dc, &fill16, (HBRUSH) GetStockObject(WHITE_BRUSH));
        PCore_PaintDocument(doc16, dc, 0, 0);

        /* 1a. Unrounded box must keep sharp blue pixel at exact (x1, y1). */
        if (!compat1396_rect(doc16, "b16_sharp", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc16 b16_sharp rect missing");
            goto done;
        }
        px_c = GetPixel(dc, x1, y1);
        if (GetRValue(px_c) > 30 || GetGValue(px_c) > 30 || GetBValue(px_c) < 220) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 unrounded box corner rounded unexpectedly at (%d,%d): 0x%06lx",
                    x1, y1, (unsigned long) px_c);
            goto done;
        }
        /* 1b. border-radius:0 override resets corner back to sharp blue. */
        if (!compat1396_rect(doc16, "b16_reset", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc16 b16_reset rect missing");
            goto done;
        }
        px_c = GetPixel(dc, x1, y1);
        if (GetRValue(px_c) > 30 || GetGValue(px_c) > 30 || GetBValue(px_c) < 220) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 border-radius:0 reset failed at (%d,%d): 0x%06lx",
                    x1, y1, (unsigned long) px_c);
            goto done;
        }
        /* 1c. Explicit border-radius:12px leaves white outer corner (even at +2,+1). */
        if (!compat1396_rect(doc16, "b16_rad", &x1, &y1, &w1, &h1)) {
            strcpy(g_compat1396_error, "doc16 b16_rad rect missing");
            goto done;
        }
        px_c = GetPixel(dc, x1 + 2, y1 + 1);
        if (GetRValue(px_c) < 240 || GetGValue(px_c) < 240 || GetBValue(px_c) < 240) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 border-radius:12px corner not rounded at (%d,%d): 0x%06lx",
                    x1 + 2, y1 + 1, (unsigned long) px_c);
            goto done;
        }

        /* 2. position:absolute <img> (block & inline) align to right:0. */
        if (!compat1396_rect(doc16, "b16_img_blk", &img_x, &img_y, &img_w, &img_h) ||
                img_x < 205 || img_x > 215 || img_w < 86 || img_w > 94 ||
                img_h < 96 || img_h > 104) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 abs block img rect mismatch: (%d,%d %dx%d) expected ~(210,*,90x100)",
                    img_x, img_y, img_w, img_h);
            goto done;
        }
        if (!compat1396_rect(doc16, "b16_img_inl", &img_x, &img_y, &img_w, &img_h) ||
                img_x < 236 || img_x > 244 || img_w < 58 || img_w > 62 ||
                img_h < 38 || img_h > 42) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 abs inline img rect mismatch: (%d,%d %dx%d) expected ~(240,*,60x40)",
                    img_x, img_y, img_w, img_h);
            goto done;
        }

        /* 3. transform:translate(-50%,-50%) centers box; transform:none stays at 50%. */
        if (!compat1396_rect(doc16, "b16_tr", &x1, &y1, &w1, &h1) ||
                !compat1396_rect(doc16, "b16_tr0", &x2, &y2, &w2, &h2) ||
                x1 < 146 || x1 > 154 || (y1 - y2) < 26 || (y1 - y2) > 34 ||
                x2 < 196 || x2 > 204) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 transform translate mismatch: tr=(%d,%d %dx%d) tr0=(%d,%d %dx%d)",
                    x1, y1, w1, h1, x2, y2, w2, h2);
            goto done;
        }

        /* 4. scrollbar-width:none & ::-webkit-scrollbar{display:none} hide chrome. */
        if (!compat1396_rect(doc16, "b16_sb1", &x1, &y1, &w1, &h1) ||
                h1 < 28 || h1 > 32) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 scrollbar-width:none box height inflated: h=%d (expected 30)", h1);
            goto done;
        }
        px_c = GetPixel(dc, x1 + 60, y1 + h1 - 3);
        if (GetGValue(px_c) < 180 || GetRValue(px_c) > 40 || GetBValue(px_c) > 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 scrollbar-width:none painted chrome at (%d,%d): 0x%06lx",
                    x1 + 60, y1 + h1 - 3, (unsigned long) px_c);
            goto done;
        }
        if (!compat1396_rect(doc16, "b16_sb2", &x2, &y2, &w2, &h2) ||
                h2 < 28 || h2 > 32) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 webkit-scrollbar:none box height inflated: h=%d (expected 30)", h2);
            goto done;
        }
        px_c = GetPixel(dc, x2 + 60, y2 + h2 - 3);
        if (GetGValue(px_c) < 180 || GetRValue(px_c) > 40 || GetBValue(px_c) > 40) {
            _snprintf(g_compat1396_error, sizeof(g_compat1396_error) - 1,
                    "doc16 webkit-scrollbar:none painted chrome at (%d,%d): 0x%06lx",
                    x2 + 60, y2 + h2 - 3, (unsigned long) px_c);
            goto done;
        }
    }

    ok = 1;

done:
    if (dc != NULL && old != NULL) { SelectObject(dc, old); }
    if (bmp != NULL) { DeleteObject(bmp); }
    if (dc != NULL) { DeleteDC(dc); }
    if (screen != NULL) { ReleaseDC(NULL, screen); }
    if (doc16 != NULL) { PCore_FreeDocument(doc16); }
    if (doc15 != NULL) { PCore_FreeDocument(doc15); }
    if (doc14 != NULL) { PCore_FreeDocument(doc14); }
    if (doc13 != NULL) { PCore_FreeDocument(doc13); }
    if (doc12 != NULL) { PCore_FreeDocument(doc12); }
    if (doc11 != NULL) { PCore_FreeDocument(doc11); }
    if (doc10 != NULL) { PCore_FreeDocument(doc10); }
    if (doc9 != NULL) { PCore_FreeDocument(doc9); }
    if (doc8 != NULL) { PCore_FreeDocument(doc8); }
    if (doc7 != NULL) { PCore_FreeDocument(doc7); }
    if (doc6 != NULL) { PCore_FreeDocument(doc6); }
    if (doc5 != NULL) { PCore_FreeDocument(doc5); }
    if (doc4 != NULL) { PCore_FreeDocument(doc4); }
    if (doc3 != NULL) { PCore_FreeDocument(doc3); }
    if (doc2 != NULL) { PCore_FreeDocument(doc2); }
    if (doc != NULL) { PCore_FreeDocument(doc); }
    return ok ? TRUE : FALSE;
}

const char *test1396_web_layout_compat_error(void)
{
    g_compat1396_error[sizeof(g_compat1396_error) - 1] = '\0';
    return g_compat1396_error;
}
