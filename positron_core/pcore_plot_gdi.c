/*
 * pcore_plot_gdi.c - GDI backing for NetSurf's plotter interface.
 *
 * Milestone H, M1. NetSurf's redraw.c emits all drawing through a
 * `struct plotter_table` of function pointers (target-independent plotting).
 * To paint the laid-out page with NetSurf's own redraw engine we back that
 * table with WinCE GDI here - this is the "deal with GDI" half of porting the
 * real layout/redraw engine; the engine itself (layout.c / redraw.c) is ported
 * in later milestones and will call into this table.
 *
 * M1 stands alone: PCore_PlotTest() builds a redraw_context around a given DC
 * and drives the plotter directly (no layout yet), so the table, colour
 * conversion, pen/brush handling and text baseline can be device-verified
 * before redraw.c is wired in.
 *
 * Coordinates handed to the plotter are final device pixels: NetSurf's redraw
 * applies the scroll/origin itself (via content_redraw_data), so priv carries
 * only the target DC.
 *
 * C89 only.
 */

#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <string.h>
#include <stdlib.h>              /* malloc / free for measurement buffers */

#include "utils/errors.h"        /* nserror - plotters.h uses it un-included */
#include "netsurf/types.h"       /* colour (XBGR), struct rect */
#include "netsurf/plot_style.h"  /* plot_style_t, plot_font_style_t */
#include "netsurf/plotters.h"    /* struct plotter_table, redraw_context */
#include "netsurf/bitmap.h"      /* cached WM Imaging image carrier */
#include "netsurf/layout.h"      /* struct gui_layout_table (font measure) */

#include "positron_core.h"
#include "positron_image.h"
#include "pcore_internal.h"
#include "pcore_font_coverage.h"

#define PCORE_FONT_BASE          0
#define PCORE_FONT_SYMBOLS       1
#define PCORE_FONT_SYMBOLS_BASIC 2
#define PCORE_FONT_EMOJI         3

static int g_font_init_refs = 0;
static int g_symbols_basic_loaded = 0;
static int g_symbols_loaded = 0;
static int g_emoji_loaded = 0;
static int g_symbols_basic_owned = 0;
static int g_symbols_owned = 0;
static int g_emoji_owned = 0;
static WCHAR g_symbols_basic_path[MAX_PATH];
static WCHAR g_symbols_path[MAX_PATH];
static WCHAR g_emoji_path[MAX_PATH];

static void pcore_font_cache_reset(void);
static HFONT pcore_font_for_metrics(HDC dc, const plot_font_style_t *fstyle,
        int font_kind, int *cached_out, int **ascent_out,
        int **has_ascent_out);
static HBRUSH pcore_brush_for(COLORREF col, int *cached_out);
static HPEN pcore_pen_for(int width, COLORREF col, int *cached_out);

static int pcore_font_path(HMODULE module, const WCHAR *filename,
        WCHAR *out, int capacity)
{
    DWORD length;
    int i;

    if (module == NULL || filename == NULL || out == NULL || capacity < 16) {
        return 0;
    }
    length = GetModuleFileNameW(module, out, (DWORD) capacity);
    if (length == 0 || length >= (DWORD) capacity) {
        out[0] = L'\0';
        return 0;
    }
    i = (int) length - 1;
    while (i >= 0 && out[i] != L'\\' && out[i] != L'/') {
        i--;
    }
    if (i < 0) {
        out[0] = L'\0';
        return 0;
    }
    out[i + 1] = L'\0';
    if ((int) lstrlenW(out) + 6 + (int) lstrlenW(filename) + 1 > capacity) {
        out[0] = L'\0';
        return 0;
    }
    lstrcatW(out, L"fonts\\");
    lstrcatW(out, filename);
    return 1;
}

#ifdef _WIN32_WCE
static int CALLBACK pcore_font_enum_cb(const LOGFONTW *lf,
        const TEXTMETRICW *tm, DWORD font_type, LPARAM lparam)
{
    int *found = (int *) lparam;
    (void) lf;
    (void) tm;
    (void) font_type;
    if (found != NULL) {
        *found = 1;
    }
    return 0;
}

static int pcore_font_family_registered(HDC dc, const WCHAR *face)
{
    int found = 0;

    if (dc == NULL || face == NULL || face[0] == L'\0') {
        return 0;
    }
    EnumFontFamiliesW(dc, face, (FONTENUMPROC) pcore_font_enum_cb,
            (LPARAM) &found);
    return found;
}
#endif

static int pcore_font_register_one(HDC dc, HMODULE module,
        const WCHAR *filename, const WCHAR *face,
        WCHAR *path_out, int path_cap, int *loaded_out, int *owned_out)
{
    *loaded_out = 0;
    *owned_out = 0;
    path_out[0] = L'\0';
#ifdef _WIN32_WCE
    /* On WinCE, AddFontResourceW mutates a global gwes.exe refcount that is
     * not rolled back on TerminateProcess. Reuse an already-registered system
     * or prior-session face without inflating the global refcount. */
    if (pcore_font_family_registered(dc, face)) {
        *loaded_out = 1;
        return 0;
    }
    if (pcore_font_path(module, filename, path_out, path_cap)) {
        if (AddFontResourceW(path_out) > 0) {
            *loaded_out = 1;
            *owned_out = 1;
            return 1;
        }
    }
    return 0;
#else
    (void) dc;
    (void) face;
    if (pcore_font_path(module, filename, path_out, path_cap)) {
        if (AddFontResourceExW(path_out, FR_PRIVATE, 0) > 0) {
            *loaded_out = 1;
            *owned_out = 1;
        }
    }
    return 0;
#endif
}

int pcore_font_initialize(HMODULE module)
{
    int changed;
    HDC dc;

    if (g_font_init_refs > 0) {
        g_font_init_refs++;
        return 0;
    }
    g_font_init_refs = 1;
    changed = 0;
    dc = GetDC(NULL);
    changed |= pcore_font_register_one(dc, module, L"PositronSymbolsBasic.ttf",
            L"Positron Symbols Basic", g_symbols_basic_path, MAX_PATH,
            &g_symbols_basic_loaded, &g_symbols_basic_owned);
    changed |= pcore_font_register_one(dc, module, L"PositronSymbols.ttf",
            L"Positron Symbols", g_symbols_path, MAX_PATH,
            &g_symbols_loaded, &g_symbols_owned);
    changed |= pcore_font_register_one(dc, module, L"PositronEmoji.ttf",
            L"Positron Emoji", g_emoji_path, MAX_PATH,
            &g_emoji_loaded, &g_emoji_owned);
    if (dc != NULL) {
        ReleaseDC(NULL, dc);
    }
    if (changed) {
        /* WM6 can retain a stale test-host window after a timed-out run.
         * A synchronous broadcast would make the next PCore_Init wait on
         * that peer forever; the font table is already installed, so notify
         * peers asynchronously and keep initialization fail-closed. */
        PostMessage(HWND_BROADCAST, WM_FONTCHANGE, 0, 0);
    }
    return 0;
}

void pcore_font_shutdown(void)
{
    int changed;

    if (g_font_init_refs <= 0) {
        return;
    }
    g_font_init_refs--;
    if (g_font_init_refs > 0) {
        return;
    }
    pcore_font_cache_reset();
    changed = 0;
#ifdef _WIN32_WCE
    if (g_symbols_basic_owned) {
        changed |= RemoveFontResourceW(g_symbols_basic_path) != FALSE;
    }
    if (g_symbols_owned) {
        changed |= RemoveFontResourceW(g_symbols_path) != FALSE;
    }
    if (g_emoji_owned) {
        changed |= RemoveFontResourceW(g_emoji_path) != FALSE;
    }
#else
    if (g_symbols_basic_owned) {
        RemoveFontResourceExW(g_symbols_basic_path, FR_PRIVATE, 0);
    }
    if (g_symbols_owned) {
        RemoveFontResourceExW(g_symbols_path, FR_PRIVATE, 0);
    }
    if (g_emoji_owned) {
        RemoveFontResourceExW(g_emoji_path, FR_PRIVATE, 0);
    }
#endif
    g_symbols_basic_loaded = 0;
    g_symbols_loaded = 0;
    g_emoji_loaded = 0;
    g_symbols_basic_owned = 0;
    g_symbols_owned = 0;
    g_emoji_owned = 0;
    g_symbols_basic_path[0] = L'\0';
    g_symbols_path[0] = L'\0';
    g_emoji_path[0] = L'\0';
    if (changed) {
        PostMessage(HWND_BROADCAST, WM_FONTCHANGE, 0, 0);
    }
}

void pcore_font_status(int *symbols_loaded, int *emoji_loaded)
{
    if (symbols_loaded != NULL) {
        *symbols_loaded = g_symbols_basic_loaded && g_symbols_loaded;
    }
    if (emoji_loaded != NULL) {
        *emoji_loaded = g_emoji_loaded;
    }
}

static int pcore_range_contains(const pcore_font_range *ranges,
        unsigned int count, unsigned long codepoint)
{
    unsigned int low;
    unsigned int high;

    low = 0;
    high = count;
    while (low < high) {
        unsigned int middle = low + (high - low) / 2;
        if (codepoint < ranges[middle].first) {
            high = middle;
        } else if (codepoint > ranges[middle].last) {
            low = middle + 1;
        } else {
            return 1;
        }
    }
    return 0;
}

static int pcore_font_kind_for_codepoint(unsigned long codepoint)
{
    /* All three bundled coverage tables start at or above U+200D. Fast-path
     * ASCII/Latin/BMP text below U+200D to avoid 3 binary searches per char. */
    if (codepoint < 0x200dUL) {
        return PCORE_FONT_BASE;
    }
    /* Symbols 2 keeps the accepted list-marker forms. The basic Symbols
     * face fills only its genuine cmap gaps, notably U+2190..U+2193. */
    if (g_symbols_loaded && codepoint <= 0xffffUL &&
            pcore_range_contains(pcore_symbol_ranges,
                    (unsigned int) PCORE_SYMBOL_RANGES_COUNT, codepoint)) {
        return PCORE_FONT_SYMBOLS;
    }
    if (g_symbols_basic_loaded && codepoint <= 0xffffUL &&
            pcore_range_contains(pcore_symbol_basic_ranges,
                    (unsigned int) PCORE_SYMBOL_BASIC_RANGES_COUNT,
                    codepoint)) {
        return PCORE_FONT_SYMBOLS_BASIC;
    }
    if (g_emoji_loaded && pcore_range_contains(pcore_emoji_ranges,
            (unsigned int) PCORE_EMOJI_RANGES_COUNT, codepoint)) {
        return PCORE_FONT_EMOJI;
    }
    return PCORE_FONT_BASE;
}

int pcore_font_supports(unsigned long codepoint)
{
    return pcore_font_kind_for_codepoint(codepoint) != PCORE_FONT_BASE;
}

static unsigned short pcore_emoji_alias_for(unsigned long codepoint)
{
    unsigned int low;
    unsigned int high;

    low = 0;
    high = (unsigned int) PCORE_EMOJI_ALIASES_COUNT;
    while (low < high) {
        unsigned int middle;
        middle = low + (high - low) / 2;
        if (codepoint < pcore_emoji_aliases[middle].codepoint) {
            high = middle;
        } else if (codepoint > pcore_emoji_aliases[middle].codepoint) {
            low = middle + 1;
        } else {
            return pcore_emoji_aliases[middle].pua;
        }
    }
    return 0;
}

static unsigned long pcore_wide_codepoint(const WCHAR *text, int length,
        int index, int *units)
{
    unsigned long codepoint;

    codepoint = (unsigned long) text[index];
    *units = 1;
    if (codepoint >= 0xd800UL && codepoint <= 0xdbffUL &&
            index + 1 < length && text[index + 1] >= 0xdc00 &&
            text[index + 1] <= 0xdfff) {
        codepoint = 0x10000UL + ((codepoint - 0xd800UL) << 10) +
                ((unsigned long) text[index + 1] - 0xdc00UL);
        *units = 2;
    }
    return codepoint;
}

static int pcore_font_kind_at(const WCHAR *text, int length, int index,
        int *units)
{
    return pcore_font_kind_for_codepoint(
            pcore_wide_codepoint(text, length, index, units));
}

/* Windows CE's GDI predates dependable supplementary-plane cmap handling.
 * The generated emoji font therefore carries BMP private-use aliases. Compact
 * surrogate pairs to those aliases immediately before GDI sees the string;
 * DOM text and every public UTF-8 API remain standard Unicode. */
static int pcore_gdi_wide_normalize(WCHAR *text, int length)
{
    int read_index;
    int write_index;

    read_index = 0;
    write_index = 0;
    while (read_index < length) {
        int units;
        unsigned long codepoint;
        unsigned short alias;

        codepoint = pcore_wide_codepoint(text, length, read_index, &units);
        alias = (g_emoji_loaded && units == 2) ?
                pcore_emoji_alias_for(codepoint) : 0;
        if (alias != 0) {
            text[write_index++] = (WCHAR) alias;
        } else {
            text[write_index++] = text[read_index];
            if (units == 2) {
                text[write_index++] = text[read_index + 1];
            }
        }
        read_index += units;
    }
    return write_index;
}

static void pcore_gdi_get_origin(HDC hdc, int *out_x, int *out_y)
{
    POINT viewport_org;
    POINT window_org;
#ifdef _WIN32_WCE
    typedef BOOL (WINAPI *pfn_get_org_t)(HDC, LPPOINT);
    static int resolved = 0;
    static pfn_get_org_t pGetViewportOrgEx = NULL;
    static pfn_get_org_t pGetWindowOrgEx = NULL;

    if (!resolved) {
        HMODULE core = GetModuleHandleW(L"coredll.dll");
        if (core != NULL) {
            pGetViewportOrgEx = (pfn_get_org_t) GetProcAddress(core,
                    L"GetViewportOrgEx");
            pGetWindowOrgEx = (pfn_get_org_t) GetProcAddress(core,
                    L"GetWindowOrgEx");
        }
        resolved = 1;
    }
    if (pGetViewportOrgEx != NULL && pGetWindowOrgEx != NULL &&
            pGetViewportOrgEx(hdc, &viewport_org) &&
            pGetWindowOrgEx(hdc, &window_org)) {
        *out_x = viewport_org.x - window_org.x;
        *out_y = viewport_org.y - window_org.y;
    }
#else
    if (GetViewportOrgEx(hdc, &viewport_org) &&
            GetWindowOrgEx(hdc, &window_org)) {
        *out_x = viewport_org.x - window_org.x;
        *out_y = viewport_org.y - window_org.y;
    }
#endif
}

void pcore_plot_context_begin(pcore_plot_ctx *ctx, HDC hdc)
{
    if (ctx == NULL) {
        return;
    }
    ctx->hdc = hdc;
    ctx->base_save = 0;
    ctx->base_active = 0;
    ctx->origin_x = 0;
    ctx->origin_y = 0;
    ctx->has_clip = 0;
    ctx->clip_x0 = 0;
    ctx->clip_y0 = 0;
    ctx->clip_x1 = 0;
    ctx->clip_y1 = 0;
    ctx->corner_radius = 0;
    ctx->clip_rgn = NULL;
    if (hdc != NULL) {
        ctx->base_save = SaveDC(hdc);
        ctx->base_active = (ctx->base_save != 0) ? 1 : 0;
        pcore_gdi_get_origin(hdc, &ctx->origin_x, &ctx->origin_y);
    }
}

void pcore_plot_context_end(pcore_plot_ctx *ctx)
{
    if (ctx == NULL || ctx->hdc == NULL) {
        return;
    }
    if (ctx->base_active) {
        RestoreDC(ctx->hdc, ctx->base_save);
    }
    if (ctx->clip_rgn != NULL) {
        DeleteObject(ctx->clip_rgn);
        ctx->clip_rgn = NULL;
    }
    ctx->base_save = 0;
    ctx->base_active = 0;
    ctx->has_clip = 0;
    ctx->corner_radius = 0;
}

void pcore_plot_set_corner_radius(const struct redraw_context *ctx,
        int radius_px)
{
    pcore_plot_ctx *p;

    if (ctx == NULL || ctx->priv == NULL) {
        return;
    }
    p = (pcore_plot_ctx *) ctx->priv;
    p->corner_radius = (radius_px > 0) ? radius_px : 0;
}

static void pcore_select_device_clip(pcore_plot_ctx *p,
        const struct rect *clip)
{
    int left;
    int top;
    int right;
    int bottom;

    if (p == NULL || p->hdc == NULL || clip == NULL) {
        return;
    }
    left = p->origin_x + clip->x0;
    top = p->origin_y + clip->y0;
    right = p->origin_x + clip->x1;
    bottom = p->origin_y + clip->y1;

    if (p->clip_rgn == NULL) {
        p->clip_rgn = CreateRectRgn(left, top, right, bottom);
        if (p->clip_rgn == NULL) {
            return;
        }
    } else if (!SetRectRgn(p->clip_rgn, left, top, right, bottom)) {
        return;
    }

    /* SelectClipRgn replaces the DC's application clip region in device
     * coordinates, so reusing one HRGN avoids per-clip RestoreDC/SaveDC and
     * CreateRectRgn/DeleteObject churn. pcore_plot_context_end restores the
     * host clip via RestoreDC(base_save). */
    SelectClipRgn(p->hdc, p->clip_rgn);
}

/* NetSurf `colour` is XBGR (red in the low byte) - identical byte order to a
 * Win32 COLORREF (0x00BBGGRR), so the conversion is just masking the alpha. */
static COLORREF ns_to_colorref(colour c)
{
    return (COLORREF) (c & 0x00FFFFFF);
}

/* Draw a line honouring dotted/dashed styles by hand. WinCE/WM GDI pens are
 * solid-only (no PS_DOT/PS_DASH), so rather than drop the style - which would
 * lose the page's real border appearance - we step along the line emitting
 * dash segments ourselves. Works for any direction; exact for the axis-aligned
 * border edges this is used for. */
static void stroke_line(HDC hdc, int x0, int y0, int x1, int y1,
        int w, COLORREF col, plot_operation_type_t st)
{
    int pen_cached = 0;
    HPEN pen = pcore_pen_for((w < 1) ? 1 : w, col, &pen_cached);
    HPEN old;

    if (pen == NULL) {
        return;
    }
    old = (HPEN) SelectObject(hdc, pen);

    if (st == PLOT_OP_TYPE_DOT || st == PLOT_OP_TYPE_DASH) {
        int dx = x1 - x0;
        int dy = y1 - y0;
        int adx = (dx < 0) ? -dx : dx;
        int ady = (dy < 0) ? -dy : dy;
        int len = (adx > ady) ? adx : ady;
        int unit = (w < 1) ? 1 : w;
        int on = (st == PLOT_OP_TYPE_DOT) ? unit : (unit * 3);
        int t = 0;

        if (len <= 0) {
            MoveToEx(hdc, x0, y0, NULL);
            LineTo(hdc, x1, y1);
        } else if (dy == 0) {
            int dir = (dx > 0) ? 1 : -1;
            while (t < len) {
                int e = t + on;
                if (e > len) {
                    e = len;
                }
                MoveToEx(hdc, x0 + dir * t, y0, NULL);
                LineTo(hdc, x0 + dir * e, y0);
                t = e + on;
            }
        } else if (dx == 0) {
            int dir = (dy > 0) ? 1 : -1;
            while (t < len) {
                int e = t + on;
                if (e > len) {
                    e = len;
                }
                MoveToEx(hdc, x0, y0 + dir * t, NULL);
                LineTo(hdc, x0, y0 + dir * e);
                t = e + on;
            }
        } else {
            while (t < len) {
                int e = t + on;
                int sx;
                int sy;
                int ex;
                int ey;
                if (e > len) {
                    e = len;
                }
                sx = x0 + (dx * t) / len;
                sy = y0 + (dy * t) / len;
                ex = x0 + (dx * e) / len;
                ey = y0 + (dy * e) / len;
                MoveToEx(hdc, sx, sy, NULL);
                LineTo(hdc, ex, ey);
                t = e + on;   /* gap length == dash length */
            }
        }
    } else {
        MoveToEx(hdc, x0, y0, NULL);
        LineTo(hdc, x1, y1);
    }

    SelectObject(hdc, old);
    if (!pen_cached) {
        DeleteObject(pen);
    }
}

/* Build an HFONT from a NetSurf plot_font_style_t, scaled to the DC's DPI.
 * (M2 will grow this into the shared gui_layout_table font path.) */
static HFONT pcore_plot_font(HDC hdc, const plot_font_style_t *fstyle,
        int font_kind)
{
    LOGFONTW lf;
    int dpi;
    int pt;
    int px;
    const WCHAR *face;

    memset(&lf, 0, sizeof(lf));

    /* Core's viewport setter is authoritative. A paint HDC and a compatible
     * memory DC can report different LOGPIXELS values on WM6, so measuring
     * from one DC and painting from another would otherwise split line boxes
     * from the glyphs they are meant to contain. */
    dpi = pcore_get_device_dpi();
    if (dpi <= 0) {
        dpi = (hdc != NULL) ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
    }
    if (dpi <= 0) {
        dpi = 96;
    }
    /* fstyle->size is fixed-point points. Keep the fraction until the final
     * device-pixel conversion; truncating to whole points makes the paint
     * font smaller than the CSS/device line metrics at high DPI. */
    if (fstyle->size < 1) {
        pt = 1;
    } else {
        pt = fstyle->size;
    }
    px = MulDiv(pt, dpi, 72 * PLOT_STYLE_SCALE);
    if (px < 1) {
        px = 1;
    }

    lf.lfHeight = -px;
    lf.lfWeight = fstyle->weight;   /* CSS 100..900 maps directly to LOGFONT */
    if (fstyle->flags & (FONTF_ITALIC | FONTF_OBLIQUE)) {
        lf.lfItalic = (BYTE) 1;
    }
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
    lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    lf.lfQuality = (font_kind == PCORE_FONT_BASE) ?
            DEFAULT_QUALITY : ANTIALIASED_QUALITY;

    if (font_kind == PCORE_FONT_SYMBOLS) {
        face = L"Positron Symbols";
        lf.lfPitchAndFamily = (BYTE) (DEFAULT_PITCH | FF_DONTCARE);
    } else if (font_kind == PCORE_FONT_SYMBOLS_BASIC) {
        face = L"Positron Symbols Basic";
        lf.lfPitchAndFamily = (BYTE) (DEFAULT_PITCH | FF_DONTCARE);
    } else if (font_kind == PCORE_FONT_EMOJI) {
        face = L"Positron Emoji";
        lf.lfPitchAndFamily = (BYTE) (DEFAULT_PITCH | FF_DONTCARE);
    } else switch (fstyle->family) {
    case PLOT_FONT_FAMILY_SERIF:
        face = L"Times New Roman";
        lf.lfPitchAndFamily = (BYTE) (DEFAULT_PITCH | FF_ROMAN);
        break;
    case PLOT_FONT_FAMILY_MONOSPACE:
        face = L"Courier New";
        lf.lfPitchAndFamily = (BYTE) (FIXED_PITCH | FF_MODERN);
        break;
    default:
        face = L"Tahoma";
        lf.lfPitchAndFamily = (BYTE) (DEFAULT_PITCH | FF_DONTCARE);
        break;
    }
    lstrcpyW(lf.lfFaceName, face);
    return CreateFontIndirectW(&lf);
}

/* ------------------------------------------------------------------ */
/* plotter callbacks                                                   */
/* ------------------------------------------------------------------ */

static nserror plot_clip(const struct redraw_context *ctx,
        const struct rect *clip)
{
    pcore_plot_ctx *p = (pcore_plot_ctx *) ctx->priv;

    if (p == NULL || p->hdc == NULL || clip == NULL) {
        return NSERROR_INVALID;
    }
    if (p->has_clip && p->clip_x0 == clip->x0 && p->clip_y0 == clip->y0 &&
            p->clip_x1 == clip->x1 && p->clip_y1 == clip->y1) {
        return NSERROR_OK;
    }
    pcore_select_device_clip(p, clip);
    p->has_clip = 1;
    p->clip_x0 = clip->x0;
    p->clip_y0 = clip->y0;
    p->clip_x1 = clip->x1;
    p->clip_y1 = clip->y1;
    return NSERROR_OK;
}

static nserror plot_rectangle(const struct redraw_context *ctx,
        const plot_style_t *style, const struct rect *r)
{
    pcore_plot_ctx *p = (pcore_plot_ctx *) ctx->priv;
    RECT rc;
    int radius = (p != NULL && p->corner_radius > 0) ? p->corner_radius : 0;
    int rw = r->x1 - r->x0;
    int rh = r->y1 - r->y0;
    int diam = 0;

    if (radius > 0 && rw > 2 && rh > 2) {
        int max_r = ((rw < rh) ? rw : rh) / 2;
        if (radius > max_r) {
            radius = max_r;
        }
        diam = radius * 2;
    }

    if (style->fill_type != PLOT_OP_TYPE_NONE) {
        int br_cached = 0;
        COLORREF fcol = ns_to_colorref(style->fill_colour);
        HBRUSH br = pcore_brush_for(fcol, &br_cached);
        if (br != NULL) {
            if (diam >= 2) {
                int pen_cached = 0;
                HPEN pen = pcore_pen_for(1, fcol, &pen_cached);
                if (pen != NULL) {
                    HPEN oldpen = (HPEN) SelectObject(p->hdc, pen);
                    HBRUSH oldbr = (HBRUSH) SelectObject(p->hdc, br);
                    RoundRect(p->hdc, r->x0, r->y0, r->x1, r->y1, diam, diam);
                    SelectObject(p->hdc, oldbr);
                    SelectObject(p->hdc, oldpen);
                    if (!pen_cached) {
                        DeleteObject(pen);
                    }
                } else {
                    rc.left = r->x0;
                    rc.top = r->y0;
                    rc.right = r->x1;
                    rc.bottom = r->y1;
                    FillRect(p->hdc, &rc, br);
                }
            } else {
                rc.left = r->x0;
                rc.top = r->y0;
                rc.right = r->x1;
                rc.bottom = r->y1;
                FillRect(p->hdc, &rc, br);
            }
            if (!br_cached) {
                DeleteObject(br);
            }
        }
    }
    if (style->stroke_type != PLOT_OP_TYPE_NONE) {
        int w = plot_style_fixed_to_int(style->stroke_width);
        COLORREF col = ns_to_colorref(style->stroke_colour);
        if (w < 1) {
            w = 1;
        }
        if (style->stroke_type == PLOT_OP_TYPE_SOLID) {
            int pen_cached = 0;
            HPEN pen = pcore_pen_for(w, col, &pen_cached);
            if (pen != NULL) {
                HPEN oldpen = (HPEN) SelectObject(p->hdc, pen);
                HBRUSH oldbr = (HBRUSH) SelectObject(p->hdc,
                        (HBRUSH) GetStockObject(HOLLOW_BRUSH));
                if (diam >= 2) {
                    RoundRect(p->hdc, r->x0, r->y0, r->x1, r->y1, diam, diam);
                } else {
                    Rectangle(p->hdc, r->x0, r->y0, r->x1, r->y1);
                }
                SelectObject(p->hdc, oldbr);
                SelectObject(p->hdc, oldpen);
                if (!pen_cached) {
                    DeleteObject(pen);
                }
            }
        } else {
            /* Dotted/dashed: stroke the four edges by hand. */
            stroke_line(p->hdc, r->x0, r->y0, r->x1, r->y0, w, col,
                    style->stroke_type);
            stroke_line(p->hdc, r->x1, r->y0, r->x1, r->y1, w, col,
                    style->stroke_type);
            stroke_line(p->hdc, r->x1, r->y1, r->x0, r->y1, w, col,
                    style->stroke_type);
            stroke_line(p->hdc, r->x0, r->y1, r->x0, r->y0, w, col,
                    style->stroke_type);
        }
    }
    return NSERROR_OK;
}

static nserror plot_line(const struct redraw_context *ctx,
        const plot_style_t *style, const struct rect *l)
{
    pcore_plot_ctx *p = (pcore_plot_ctx *) ctx->priv;
    int w = plot_style_fixed_to_int(style->stroke_width);

    if (w < 1) {
        w = 1;
    }
    stroke_line(p->hdc, l->x0, l->y0, l->x1, l->y1, w,
            ns_to_colorref(style->stroke_colour), style->stroke_type);
    return NSERROR_OK;
}

static nserror plot_text(const struct redraw_context *ctx,
        const plot_font_style_t *fstyle, int x, int y,
        const char *text, size_t length)
{
    pcore_plot_ctx *p = (pcore_plot_ctx *) ctx->priv;
    WCHAR wbuf[1024];
    int wl;
    int start;
    int draw_x;

    wl = MultiByteToWideChar(CP_UTF8, 0, text, (int) length, wbuf, 1024);
    if (wl <= 0) {
        return NSERROR_OK;
    }
    wl = pcore_gdi_wide_normalize(wbuf, wl);
    SetTextColor(p->hdc, ns_to_colorref(fstyle->foreground));
    SetBkMode(p->hdc, TRANSPARENT);
    start = 0;
    draw_x = x;
    while (start < wl) {
        int units;
        int kind;
        int end;
        HFONT f;
        int font_cached;
        int *cached_ascent;
        int *has_ascent;
        HFONT old;
        TEXTMETRICW tm;
        SIZE size;
        int top;

        kind = pcore_font_kind_at(wbuf, wl, start, &units);
        end = start + units;
        while (end < wl) {
            int next_units;
            int next_kind;
            next_kind = pcore_font_kind_at(wbuf, wl, end, &next_units);
            if (next_kind != kind) {
                break;
            }
            end += next_units;
        }
        font_cached = 0;
        cached_ascent = NULL;
        has_ascent = NULL;
        f = pcore_font_for_metrics(p->hdc, fstyle, kind, &font_cached,
                &cached_ascent, &has_ascent);
        if (f == NULL) {
            start = end;
            continue;
        }
        old = (HFONT) SelectObject(p->hdc, f);
        /* NetSurf passes a baseline; each fallback run has its own ascent. */
        top = y;
        if (has_ascent != NULL && *has_ascent) {
            top = y - *cached_ascent;
        } else if (GetTextMetricsW(p->hdc, &tm)) {
            top = y - tm.tmAscent;
            if (cached_ascent != NULL && has_ascent != NULL) {
                *cached_ascent = tm.tmAscent;
                *has_ascent = 1;
            }
        }
        ExtTextOutW(p->hdc, draw_x, top, 0, NULL,
                wbuf + start, end - start, NULL);
        if (end < wl && GetTextExtentPoint32W(p->hdc, wbuf + start,
                end - start, &size)) {
            draw_x += size.cx;
        }
        SelectObject(p->hdc, old);
        if (!font_cached) {
            DeleteObject(f);
        }
        start = end;
    }
    return NSERROR_OK;
}

static nserror plot_disc(const struct redraw_context *ctx,
        const plot_style_t *style, int x, int y, int radius)
{
    pcore_plot_ctx *p = (pcore_plot_ctx *) ctx->priv;
    HBRUSH br;
    HBRUSH oldbr;
    HPEN pen;
    HPEN oldpen;
    int filled = (style->fill_type != PLOT_OP_TYPE_NONE);
    int br_cached = 0;
    int pen_cached = 0;

    br = filled ? pcore_brush_for(ns_to_colorref(style->fill_colour),
                    &br_cached)
                : (HBRUSH) GetStockObject(HOLLOW_BRUSH);
    pen = pcore_pen_for(1, ns_to_colorref(
            (style->stroke_type != PLOT_OP_TYPE_NONE)
                    ? style->stroke_colour : style->fill_colour),
            &pen_cached);
    oldbr = (HBRUSH) SelectObject(p->hdc, br);
    oldpen = (HPEN) SelectObject(p->hdc, pen);
    Ellipse(p->hdc, x - radius, y - radius, x + radius, y + radius);
    SelectObject(p->hdc, oldpen);
    SelectObject(p->hdc, oldbr);
    if (!pen_cached && pen != NULL) {
        DeleteObject(pen);
    }
    if (filled && !br_cached && br != NULL) {
        DeleteObject(br);
    }
    return NSERROR_OK;
}

static nserror plot_arc(const struct redraw_context *ctx,
        const plot_style_t *style, int x, int y,
        int radius, int angle1, int angle2)
{
    /* Rare (a few CSS shapes). Stub for now; redraw works without it. */
    (void) ctx; (void) style; (void) x; (void) y;
    (void) radius; (void) angle1; (void) angle2;
    return NSERROR_OK;
}

static nserror plot_polygon(const struct redraw_context *ctx,
        const plot_style_t *style, const int *poly, unsigned int n)
{
    pcore_plot_ctx *p = (pcore_plot_ctx *) ctx->priv;
    POINT pts[64];
    unsigned int i;
    HBRUSH br;
    HBRUSH oldbr;
    HPEN oldpen;
    int br_cached = 0;

    if (n < 2 || n > 64) {
        return NSERROR_OK;
    }
    for (i = 0; i < n; i++) {
        pts[i].x = poly[i * 2];
        pts[i].y = poly[i * 2 + 1];
    }
    br = pcore_brush_for(ns_to_colorref(style->fill_colour), &br_cached);
    oldbr = (HBRUSH) SelectObject(p->hdc,
            (br != NULL) ? br : (HBRUSH) GetStockObject(HOLLOW_BRUSH));
    oldpen = (HPEN) SelectObject(p->hdc, (HPEN) GetStockObject(NULL_PEN));
    Polygon(p->hdc, pts, (int) n);
    SelectObject(p->hdc, oldpen);
    SelectObject(p->hdc, oldbr);
    if (!br_cached && br != NULL) {
        DeleteObject(br);
    }
    return NSERROR_OK;
}

static nserror plot_path(const struct redraw_context *ctx,
        const plot_style_t *style, const float *p,
        unsigned int n, const float transform[6])
{
    /* Bezier paths (SVG / <canvas>) - not needed for HTML box redraw. */
    (void) ctx; (void) style; (void) p; (void) n; (void) transform;
    return NSERROR_OK;
}

static nserror pcore_plot_bitmap_once(pcore_plot_ctx *p,
        struct bitmap *bitmap, int x, int y, int width, int height)
{
    if (bitmap->kind == PCORE_BITMAP_SVG && bitmap->svg != NULL) {
        return PImage_DrawSvg((PIMAGE_SVG) bitmap->svg, p->hdc,
                x, y, width, height) == PIMAGE_OK ?
                NSERROR_OK : NSERROR_INVALID;
    }
    if (bitmap->kind == PCORE_BITMAP_WM_IMAGE &&
            bitmap->native_image != NULL) {
        return PImage_DrawBitmap((PIMAGE_BITMAP) bitmap->native_image,
                p->hdc, x, y, width, height) == PIMAGE_OK ?
                NSERROR_OK : NSERROR_INVALID;
    }
    return NSERROR_INVALID;
}

/* NetSurf supplies a CSS-pixel intrinsic background tile to the plotter. The
 * layout tree already converts the containing box to device pixels when Core
 * uses PCore_SetDeviceViewport, but repeated background dimensions are not
 * passed through that conversion. Scale the tile only on the repeated path;
 * replaced images and non-repeating fit logic keep their existing dimensions
 * and therefore cannot be double-scaled. */
static int pcore_repeated_tile_dimension(struct bitmap *bitmap, int value)
{
    int dpi;
    int scaled;

    if (bitmap == NULL || bitmap->kind != PCORE_BITMAP_SVG || value <= 0) {
        return value;
    }
    dpi = pcore_get_device_dpi();
    if (dpi <= 96) {
        return value;
    }
    scaled = MulDiv(value, dpi, 96);
    return scaled > 0 ? scaled : value;
}

static nserror plot_bitmap(const struct redraw_context *ctx,
        struct bitmap *bitmap, int x, int y, int width, int height,
        colour bg, bitmap_flags_t flags)
{
    pcore_plot_ctx *p;
    RECT clip;
    int repeat_x;
    int repeat_y;
    int start_x;
    int start_y;
    int end_x;
    int end_y;
    int px;
    int py;
    int tile_width;
    int tile_height;
    nserror err;

    (void) bg;
    if (ctx == NULL || ctx->priv == NULL || bitmap == NULL) {
        return NSERROR_INVALID;
    }
    p = (pcore_plot_ctx *) ctx->priv;
    if (p->hdc == NULL || width <= 0 || height <= 0) {
        return NSERROR_OK;
    }
    repeat_x = (flags & BITMAPF_REPEAT_X) != 0;
    repeat_y = (flags & BITMAPF_REPEAT_Y) != 0;
    if (!repeat_x && !repeat_y) {
        return pcore_plot_bitmap_once(p, bitmap, x, y, width, height);
    }
    tile_width = pcore_repeated_tile_dimension(bitmap, width);
    tile_height = pcore_repeated_tile_dimension(bitmap, height);
    if (tile_width <= 0 || tile_height <= 0) {
        return NSERROR_INVALID;
    }
    if (GetClipBox(p->hdc, &clip) == ERROR) {
        clip.left = x;
        clip.top = y;
        clip.right = x + width;
        clip.bottom = y + height;
    }

    start_x = x;
    start_y = y;
    if (repeat_x) {
        while (start_x > clip.left) {
            start_x -= tile_width;
        }
        if (start_x + tile_width <= clip.left) {
            start_x += ((clip.left - start_x) / tile_width) * tile_width;
            while (start_x + tile_width <= clip.left) {
                start_x += tile_width;
            }
        }
    }
    if (repeat_y) {
        while (start_y > clip.top) {
            start_y -= tile_height;
        }
        if (start_y + tile_height <= clip.top) {
            start_y += ((clip.top - start_y) / tile_height) * tile_height;
            while (start_y + tile_height <= clip.top) {
                start_y += tile_height;
            }
        }
    }
    end_x = repeat_x ? clip.right : start_x + 1;
    end_y = repeat_y ? clip.bottom : start_y + 1;
    for (px = start_x; px < end_x; px += tile_width) {
        for (py = start_y; py < end_y; py += tile_height) {
            err = pcore_plot_bitmap_once(p, bitmap, px, py, tile_width,
                    tile_height);
            if (err != NSERROR_OK) {
                return err;
            }
        }
    }
    return NSERROR_OK;
}

/* The GDI plotter table. Field order MUST match struct plotter_table:
 * clip, arc, disc, line, rectangle, polygon, path, bitmap, text,
 * group_start, group_end, flush, option_knockout. Non-static: redraw.c
 * (milestone M5) will reference it. */
const struct plotter_table pcore_gdi_plotters = {
    plot_clip,
    plot_arc,
    plot_disc,
    plot_line,
    plot_rectangle,
    plot_polygon,
    plot_path,
    plot_bitmap,
    plot_text,
    NULL,   /* group_start */
    NULL,   /* group_end   */
    NULL,   /* flush       */
    false   /* option_knockout */
};

/* ================================================================== */
/* M2: GDI font-measurement table (struct gui_layout_table)            */
/* layout.c (font_func) and redraw.c (guit->layout) both measure text   */
/* through this. It works in UTF-8 byte offsets while GDI measures       */
/* UTF-16, so we decode UTF-8 -> UTF-16 keeping each unit's byte offset. */
/* ================================================================== */

/* Lazily-created screen-compatible DC for measurement (process lifetime). */
static HDC g_measure_dc = NULL;
static HFONT g_measure_dc_orig_font = NULL;
static HFONT g_measure_dc_cur_font = NULL;

static HDC pcore_measure_dc(void)
{
    if (g_measure_dc == NULL) {
        g_measure_dc = CreateCompatibleDC(NULL);
        g_measure_dc_orig_font = NULL;
        g_measure_dc_cur_font = NULL;
    }
    return g_measure_dc;
}

/* Bounded solid brush and pen caches (16 entries each, round-robin eviction)
 * to avoid per-primitive GWES handle creation during redraw. */
#define PCORE_GDI_OBJ_CACHE_MAX 16

typedef struct pcore_brush_entry {
    COLORREF col;
    HBRUSH   brush;
} pcore_brush_entry;

typedef struct pcore_pen_entry {
    int      width;
    COLORREF col;
    HPEN     pen;
} pcore_pen_entry;

static pcore_brush_entry g_bc[PCORE_GDI_OBJ_CACHE_MAX];
static int g_bc_n = 0;
static int g_bc_next = 0;

static pcore_pen_entry g_pc[PCORE_GDI_OBJ_CACHE_MAX];
static int g_pc_n = 0;
static int g_pc_next = 0;

static HBRUSH pcore_brush_for(COLORREF col, int *cached_out)
{
    int i;
    HBRUSH br;

    if (cached_out != NULL) {
        *cached_out = 0;
    }
    for (i = 0; i < g_bc_n; i++) {
        if (g_bc[i].col == col && g_bc[i].brush != NULL) {
            if (cached_out != NULL) {
                *cached_out = 1;
            }
            return g_bc[i].brush;
        }
    }
    br = CreateSolidBrush(col);
    if (br == NULL) {
        return NULL;
    }
    if (g_bc_n < PCORE_GDI_OBJ_CACHE_MAX) {
        g_bc[g_bc_n].col = col;
        g_bc[g_bc_n].brush = br;
        g_bc_n++;
    } else {
        if (g_bc[g_bc_next].brush != NULL) {
            DeleteObject(g_bc[g_bc_next].brush);
        }
        g_bc[g_bc_next].col = col;
        g_bc[g_bc_next].brush = br;
        g_bc_next = (g_bc_next + 1) % PCORE_GDI_OBJ_CACHE_MAX;
    }
    if (cached_out != NULL) {
        *cached_out = 1;
    }
    return br;
}

static HPEN pcore_pen_for(int width, COLORREF col, int *cached_out)
{
    int i;
    HPEN pen;

    if (cached_out != NULL) {
        *cached_out = 0;
    }
    if (width < 1) {
        width = 1;
    }
    for (i = 0; i < g_pc_n; i++) {
        if (g_pc[i].width == width && g_pc[i].col == col &&
                g_pc[i].pen != NULL) {
            if (cached_out != NULL) {
                *cached_out = 1;
            }
            return g_pc[i].pen;
        }
    }
    pen = CreatePen(PS_SOLID, width, col);
    if (pen == NULL) {
        return NULL;
    }
    if (g_pc_n < PCORE_GDI_OBJ_CACHE_MAX) {
        g_pc[g_pc_n].width = width;
        g_pc[g_pc_n].col = col;
        g_pc[g_pc_n].pen = pen;
        g_pc_n++;
    } else {
        if (g_pc[g_pc_next].pen != NULL) {
            DeleteObject(g_pc[g_pc_next].pen);
        }
        g_pc[g_pc_next].width = width;
        g_pc[g_pc_next].col = col;
        g_pc[g_pc_next].pen = pen;
        g_pc_next = (g_pc_next + 1) % PCORE_GDI_OBJ_CACHE_MAX;
    }
    if (cached_out != NULL) {
        *cached_out = 1;
    }
    return pen;
}

static void pcore_gdi_obj_cache_clear(void)
{
    int i;

    for (i = 0; i < g_bc_n; i++) {
        if (g_bc[i].brush != NULL) {
            DeleteObject(g_bc[i].brush);
        }
    }
    memset(g_bc, 0, sizeof(g_bc));
    g_bc_n = 0;
    g_bc_next = 0;

    for (i = 0; i < g_pc_n; i++) {
        if (g_pc[i].pen != NULL) {
            DeleteObject(g_pc[i].pen);
        }
    }
    memset(g_pc, 0, sizeof(g_pc));
    g_pc_n = 0;
    g_pc_next = 0;
}

/* Small font cache shared by both layout measurement and plot_text.
 * Keyed on DPI, resolved px size, weight, italic, family and fallback kind. */
typedef struct pcore_fc2 {
    int   dpi;
    int   px;
    int   weight;
    int   italic;
    int   family;
    int   font_kind;
    HFONT font;
    int   ascent;
    int   has_ascent;
} pcore_fc2;

static pcore_fc2 g_fc[72];
static int       g_fc_n = 0;
static int       g_font_cache_dpi = 0;

static void pcore_font_cache_clear(void)
{
    int i;

    if (g_measure_dc != NULL && g_measure_dc_orig_font != NULL) {
        SelectObject(g_measure_dc, g_measure_dc_orig_font);
        g_measure_dc_orig_font = NULL;
        g_measure_dc_cur_font = NULL;
    }
    for (i = 0; i < g_fc_n; i++) {
        if (g_fc[i].font != NULL) {
            DeleteObject(g_fc[i].font);
        }
    }
    memset(g_fc, 0, sizeof(g_fc));
    g_fc_n = 0;
    g_font_cache_dpi = 0;
}

static void pcore_font_cache_reset(void)
{
    pcore_font_cache_clear();
    pcore_gdi_obj_cache_clear();
    if (g_measure_dc != NULL) {
        DeleteDC(g_measure_dc);
        g_measure_dc = NULL;
    }
    g_measure_dc_orig_font = NULL;
    g_measure_dc_cur_font = NULL;
}

static int pcore_font_px(HDC dc, const plot_font_style_t *fstyle)
{
    int dpi = pcore_get_device_dpi();
    int pt;
    int px;

    if (dpi <= 0) {
        dpi = (dc != NULL) ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    }
    if (dpi <= 0) {
        dpi = 96;
    }
    if (fstyle->size < 1) {
        pt = 1;
    } else {
        pt = fstyle->size;
    }
    px = MulDiv(pt, dpi, 72 * PLOT_STYLE_SCALE);
    return (px < 1) ? 1 : px;
}

static HFONT pcore_font_for_metrics(HDC dc, const plot_font_style_t *fstyle,
        int font_kind, int *cached_out, int **ascent_out,
        int **has_ascent_out)
{
    int dpi = pcore_get_device_dpi();
    int px = pcore_font_px(dc, fstyle);
    int italic = (fstyle->flags & (FONTF_ITALIC | FONTF_OBLIQUE)) ? 1 : 0;
    int weight = fstyle->weight;
    int family = (int) fstyle->family;
    int i;
    HFONT f;

    if (cached_out != NULL) {
        *cached_out = 0;
    }
    if (ascent_out != NULL) {
        *ascent_out = NULL;
    }
    if (has_ascent_out != NULL) {
        *has_ascent_out = NULL;
    }

    if (dpi <= 0) {
        dpi = (dc != NULL) ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
    }
    if (dpi <= 0) {
        dpi = 96;
    }
    if (g_font_cache_dpi != 0 && g_font_cache_dpi != dpi) {
        pcore_font_cache_clear();
    }
    g_font_cache_dpi = dpi;

    for (i = 0; i < g_fc_n; i++) {
        if (g_fc[i].dpi == dpi && g_fc[i].px == px &&
                g_fc[i].weight == weight &&
                g_fc[i].italic == italic && g_fc[i].family == family &&
                g_fc[i].font_kind == font_kind) {
            if (cached_out != NULL) {
                *cached_out = 1;
            }
            if (ascent_out != NULL) {
                *ascent_out = &g_fc[i].ascent;
            }
            if (has_ascent_out != NULL) {
                *has_ascent_out = &g_fc[i].has_ascent;
            }
            return g_fc[i].font;
        }
    }
    f = pcore_plot_font(dc, fstyle, font_kind);
    if (f != NULL && g_fc_n < 72) {
        g_fc[g_fc_n].dpi = dpi;
        g_fc[g_fc_n].px = px;
        g_fc[g_fc_n].weight = weight;
        g_fc[g_fc_n].italic = italic;
        g_fc[g_fc_n].family = family;
        g_fc[g_fc_n].font_kind = font_kind;
        g_fc[g_fc_n].font = f;
        g_fc[g_fc_n].ascent = 0;
        g_fc[g_fc_n].has_ascent = 0;
        if (ascent_out != NULL) {
            *ascent_out = &g_fc[g_fc_n].ascent;
        }
        if (has_ascent_out != NULL) {
            *has_ascent_out = &g_fc[g_fc_n].has_ascent;
        }
        g_fc_n++;
        if (cached_out != NULL) {
            *cached_out = 1;
        }
    }
    return f;
}

static HFONT pcore_font_for(HDC dc, const plot_font_style_t *fstyle,
        int font_kind, int *cached_out)
{
    return pcore_font_for_metrics(dc, fstyle, font_kind, cached_out,
            NULL, NULL);
}

static int pcore_measure_wide_limit(const plot_font_style_t *fstyle,
        const WCHAR *text, int length, int *cumulative, int *width,
        int max_extent, int *measured_out)
{
    HDC dc;
    int start;
    int total;

    dc = pcore_measure_dc();
    if (width != NULL) {
        *width = 0;
    }
    if (measured_out != NULL) {
        *measured_out = 0;
    }
    if (dc == NULL || text == NULL || length <= 0) {
        return 0;
    }
    start = 0;
    total = 0;
    while (start < length) {
        int units;
        int kind;
        int end;
        HFONT font;
        int font_cached;
        HFONT old;
        SIZE size;

        if (cumulative != NULL && max_extent > 0 && total > max_extent) {
            break;
        }
        kind = pcore_font_kind_at(text, length, start, &units);
        end = start + units;
        while (end < length) {
            int next_units;
            int next_kind;
            next_kind = pcore_font_kind_at(text, length, end, &next_units);
            if (next_kind != kind) {
                break;
            }
            end += next_units;
        }
        font = pcore_font_for(dc, fstyle, kind, &font_cached);
        if (font == NULL) {
            return 0;
        }
        old = NULL;
        if (font_cached) {
            if (g_measure_dc_cur_font != font) {
                old = (HFONT) SelectObject(dc, font);
                if (old == NULL) {
                    return 0;
                }
                if (g_measure_dc_orig_font == NULL) {
                    g_measure_dc_orig_font = old;
                }
                g_measure_dc_cur_font = font;
            }
        } else {
            old = (HFONT) SelectObject(dc, font);
            if (old == NULL) {
                DeleteObject(font);
                return 0;
            }
        }
        if (cumulative != NULL) {
            int fit_chars;
            int i;
            int run_limit;
            fit_chars = 0;
            run_limit = (max_extent > 0) ? (max_extent - total) : 0x7fffffff;
            if (run_limit < 0) {
                run_limit = 0;
            }
            if (!GetTextExtentExPointW(dc, text + start, end - start,
                    run_limit, &fit_chars, cumulative + start, &size)) {
                if (!font_cached) {
                    SelectObject(dc, old);
                    DeleteObject(font);
                }
                return 0;
            }
            if (max_extent > 0 && fit_chars < end - start) {
                for (i = start; i < start + fit_chars; i++) {
                    cumulative[i] += total;
                }
                if (!font_cached) {
                    SelectObject(dc, old);
                    DeleteObject(font);
                }
                if (measured_out != NULL) {
                    *measured_out = start + fit_chars;
                }
                if (width != NULL) {
                    *width = (fit_chars > 0) ?
                            cumulative[start + fit_chars - 1] : total;
                }
                return 1;
            }
            for (i = start; i < end; i++) {
                cumulative[i] += total;
            }
        } else if (!GetTextExtentPoint32W(dc, text + start,
                end - start, &size)) {
            if (!font_cached) {
                SelectObject(dc, old);
                DeleteObject(font);
            }
            return 0;
        }
        total += size.cx;
        if (!font_cached) {
            SelectObject(dc, old);
            DeleteObject(font);
        }
        start = end;
    }
    if (measured_out != NULL) {
        *measured_out = start;
    }
    if (width != NULL) {
        *width = total;
    }
    return 1;
}

static int pcore_measure_wide(const plot_font_style_t *fstyle,
        const WCHAR *text, int length, int *cumulative, int *width)
{
    return pcore_measure_wide_limit(fstyle, text, length, cumulative, width,
            0, NULL);
}

/* Decode UTF-8 [0,len) into wbuf (UTF-16) and byteofs[] (the UTF-8 byte offset
 * at which each UTF-16 unit's code point begins; byteofs[nunits] == len).
 * wbuf and byteofs must hold at least `cap` and `cap+1` entries. Returns the
 * number of UTF-16 units, or -1 on overflow. */
static int pcore_utf8_map(const char *s, int len, WCHAR *wbuf,
        int *byteofs, int cap)
{
    int i = 0;
    int n = 0;

    while (i < len) {
        unsigned char c = (unsigned char) s[i];
        unsigned int cp;
        int nb;
        int k;

        if (c < 0x80) {
            cp = c; nb = 1;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F; nb = 2;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F; nb = 3;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07; nb = 4;
        } else {
            cp = c; nb = 1;   /* invalid lead byte: pass through as one unit */
        }
        for (k = 1; k < nb; k++) {
            unsigned char cc;
            if (i + k >= len) {
                nb = k;       /* truncated sequence */
                break;
            }
            cc = (unsigned char) s[i + k];
            if ((cc & 0xC0) != 0x80) {
                nb = k;       /* not a continuation byte */
                break;
            }
            cp = (cp << 6) | (cc & 0x3F);
        }

        if (cp <= 0xFFFF) {
            if (n >= cap) {
                return -1;
            }
            byteofs[n] = i;
            wbuf[n++] = (WCHAR) cp;
        } else {
            unsigned short alias;
            alias = g_emoji_loaded ?
                    pcore_emoji_alias_for((unsigned long) cp) : 0;
            if (alias != 0) {
                if (n >= cap) {
                    return -1;
                }
                byteofs[n] = i;
                wbuf[n++] = (WCHAR) alias;
            } else {
                if (n + 1 >= cap) {
                    return -1;
                }
                cp -= 0x10000;
                byteofs[n] = i;
                wbuf[n++] = (WCHAR) (0xD800 + (cp >> 10));
                byteofs[n] = i;
                wbuf[n++] = (WCHAR) (0xDC00 + (cp & 0x3FF));
            }
        }
        i += nb;
    }
    byteofs[n] = len;
    return n;
}

#define PCORE_MEASURE_STACK_CAP 128

static nserror gdi_font_width(const struct plot_font_style *fstyle,
        const char *string, size_t length, int *width)
{
    HDC dc = pcore_measure_dc();
    WCHAR wstack[PCORE_MEASURE_STACK_CAP];
    WCHAR *wbuf;
    int wl;

    *width = 0;
    if (length == 0 || dc == NULL) {
        return NSERROR_OK;
    }
    if (length <= PCORE_MEASURE_STACK_CAP) {
        wbuf = wstack;
    } else {
        wbuf = (WCHAR *) malloc(sizeof(WCHAR) * length);
        if (wbuf == NULL) {
            return NSERROR_NOMEM;
        }
    }
    wl = MultiByteToWideChar(CP_UTF8, 0, string, (int) length,
            wbuf, (int) length);
    if (wl > 0) {
        wl = pcore_gdi_wide_normalize(wbuf, wl);
        pcore_measure_wide(fstyle, wbuf, wl, NULL, width);
    }
    if (wbuf != wstack) {
        free(wbuf);
    }
    return NSERROR_OK;
}

/* Shared helper: measure cumulative per-unit widths and the byte map. Returns
 * unit count (>=0), filling *dx_out / *byteofs_out (caller frees) or -1. */
static int pcore_measure(const struct plot_font_style *fstyle,
        const char *string, int length, WCHAR **wbuf_out,
        int **dx_out, int **byteofs_out)
{
    HDC dc = pcore_measure_dc();
    WCHAR *wbuf;
    int *dx;
    int *byteofs;
    int wl;

    *wbuf_out = NULL; *dx_out = NULL; *byteofs_out = NULL;
    if (dc == NULL) {
        return -1;
    }
    wbuf = (WCHAR *) malloc(sizeof(WCHAR) * (length > 0 ? length : 1));
    dx = (int *) malloc(sizeof(int) * (length > 0 ? length : 1));
    byteofs = (int *) malloc(sizeof(int) * (length + 1));
    if (wbuf == NULL || dx == NULL || byteofs == NULL) {
        free(wbuf); free(dx); free(byteofs);
        return -1;
    }
    wl = pcore_utf8_map(string, length, wbuf, byteofs, length);
    if (wl <= 0) {
        free(wbuf); free(dx); free(byteofs);
        return -1;
    }
    if (!pcore_measure_wide(fstyle, wbuf, wl, dx, NULL)) {
        free(wbuf); free(dx); free(byteofs);
        return -1;
    }

    *wbuf_out = wbuf;
    *dx_out = dx;
    *byteofs_out = byteofs;
    return wl;
}

static nserror gdi_font_position(const struct plot_font_style *fstyle,
        const char *string, size_t length, int x,
        size_t *char_offset, int *actual_x)
{
    WCHAR *wbuf;
    int *dx;
    int *byteofs;
    int wl;
    int fit;

    *char_offset = 0;
    *actual_x = 0;
    if (length == 0) {
        return NSERROR_OK;
    }
    wl = pcore_measure(fstyle, string, (int) length, &wbuf, &dx, &byteofs);
    if (wl < 0) {
        return NSERROR_OK;
    }
    fit = 0;
    while (fit < wl && dx[fit] <= x) {
        fit++;
    }
    if (fit >= wl) {
        *char_offset = length;
        *actual_x = dx[wl - 1];
    } else {
        *char_offset = (size_t) byteofs[fit];
        *actual_x = (fit > 0) ? dx[fit - 1] : 0;
    }
    free(wbuf); free(dx); free(byteofs);
    return NSERROR_OK;
}

/* Emergency-break subset, not a Unicode line-break/shaping engine. Scalar
 * boundaries and common combining/VS, emoji modifier/ZWJ and RI sequences
 * stay together. Complex-script runs are conservatively kept whole. */
static unsigned long pcore_wrap_scalar(const char *s, int start, int end)
{
    unsigned long cp;
    int i;
    unsigned char c;
    c = (unsigned char) s[start];
    cp = c < 0x80 ? c : (c < 0xe0 ? c & 0x1f :
            (c < 0xf0 ? c & 0x0f : c & 0x07));
    for (i = start + 1; i < end; i++) {
        cp = (cp << 6) | ((unsigned char) s[i] & 0x3f);
    }
    return cp;
}

static int pcore_wrap_extend(unsigned long cp)
{
    return (cp >= 0x0300 && cp <= 0x036f) ||
            (cp >= 0x1ab0 && cp <= 0x1aff) ||
            (cp >= 0x1dc0 && cp <= 0x1dff) ||
            (cp >= 0x20d0 && cp <= 0x20ff) ||
            (cp >= 0xfe00 && cp <= 0xfe0f) ||
            (cp >= 0xfe20 && cp <= 0xfe2f) ||
            (cp >= 0x1f3fb && cp <= 0x1f3ff) ||
            (cp >= 0xe0100 && cp <= 0xe01ef);
}

static int pcore_wrap_complex(unsigned long cp)
{
    /* Keep shaped runs, Jamo and emoji tag sequences unsplit. */
    return (cp >= 0x0590 && cp <= 0x1cff) ||
            (cp >= 0xa800 && cp <= 0xabff) ||
            (cp >= 0x11000 && cp <= 0x11fff) ||
            (cp >= 0xe0000 && cp <= 0xe007f) || cp == 0x200c;
}

static void pcore_emergency_split(const char *text, const int *byteofs,
        const int *dx, int wl, int x, size_t *offset, int *width)
{
    int i;
    int best;
    int first;
    int regional;
    best = first = regional = 0;
    for (i = 1; i <= wl; i++) {
        int begin;
        unsigned long cp;
        unsigned long next;
        int boundary;
        if (i < wl && byteofs[i] == byteofs[i - 1]) {
            continue; /* never separate a UTF-16 surrogate pair */
        }
        begin = i - 1;
        while (begin > 0 && byteofs[begin - 1] == byteofs[begin]) {
            begin--;
        }
        cp = pcore_wrap_scalar(text, byteofs[begin], byteofs[i]);
        if (cp >= 0x1f1e6 && cp <= 0x1f1ff) {
            regional++;
        } else {
            regional = 0;
        }
        next = 0;
        if (i < wl) {
            int end;
            end = i + 1;
            while (end < wl && byteofs[end] == byteofs[i]) {
                end++;
            }
            next = pcore_wrap_scalar(text, byteofs[i], byteofs[end]);
        }
        boundary = i == wl || (!pcore_wrap_extend(next) &&
                next != 0x200d && cp != 0x200d &&
                !(regional % 2 == 1 && next >= 0x1f1e6 &&
                  next <= 0x1f1ff) &&
                !(pcore_wrap_complex(cp) || pcore_wrap_complex(next)));
        if (!boundary) {
            continue;
        }
        if (first == 0) {
            first = i;
        }
        if (dx[i - 1] < x) {
            best = i;
        }
    }
    /* If a whole cluster is wider than the line, force it whole. */
    if (best == 0) {
        best = first;
    }
    if (best > 0) {
        *offset = (size_t) byteofs[best];
        *width = dx[best - 1];
    }
}

static nserror gdi_font_split(const struct plot_font_style *fstyle,
        const char *string, size_t length, int x,
        size_t *char_offset, int *actual_x)
{
    WCHAR wstack[PCORE_MEASURE_STACK_CAP];
    int dxstack[PCORE_MEASURE_STACK_CAP];
    int ofsstack[PCORE_MEASURE_STACK_CAP + 1];
    WCHAR *wbuf;
    int *dx;
    int *byteofs;
    int heap_buf;
    int wl;
    int measured;
    int fit;
    int i;
    int sp;
    int limit_x;
    HDC dc;

    *char_offset = length;
    *actual_x = 0;
    if (length == 0) {
        return NSERROR_OK;
    }
    dc = pcore_measure_dc();
    if (dc == NULL) {
        return NSERROR_OK;
    }
    heap_buf = 0;
    if (length <= PCORE_MEASURE_STACK_CAP) {
        wbuf = wstack;
        dx = dxstack;
        byteofs = ofsstack;
    } else {
        wbuf = (WCHAR *) malloc(sizeof(WCHAR) * length);
        dx = (int *) malloc(sizeof(int) * length);
        byteofs = (int *) malloc(sizeof(int) * (length + 1));
        if (wbuf == NULL || dx == NULL || byteofs == NULL) {
            free(wbuf);
            free(dx);
            free(byteofs);
            return NSERROR_OK;
        }
        heap_buf = 1;
    }
    wl = pcore_utf8_map(string, (int) length, wbuf, byteofs, (int) length);
    if (wl <= 0) {
        if (heap_buf) {
            free(wbuf);
            free(dx);
            free(byteofs);
        }
        return NSERROR_OK;
    }

    measured = 0;
    limit_x = (x > 0 && wl > 64 && x < 0x7ffffff0) ? (x + 4) : 0;
    if (!pcore_measure_wide_limit(fstyle, wbuf, wl, dx, NULL, limit_x,
            &measured)) {
        if (heap_buf) {
            free(wbuf);
            free(dx);
            free(byteofs);
        }
        return NSERROR_OK;
    }

    fit = 0;
    while (fit < measured && dx[fit] < x) {
        fit++;
    }
    if (measured < wl) {
        int fast_sp = -1;
        if (fit < measured && wbuf[fit] != L' ') {
            for (i = fit - 1; i > 0; i--) {
                if (wbuf[i] == L' ' && dx[i - 1] < x) {
                    fast_sp = i;
                    break;
                }
            }
        }
        if (fast_sp > 0) {
            *char_offset = (size_t) byteofs[fast_sp];
            *actual_x = dx[fast_sp - 1];
            if (*char_offset == 0) {
                *char_offset = length;
            }
            if (heap_buf) {
                free(wbuf);
                free(dx);
                free(byteofs);
            }
            return NSERROR_OK;
        } else {
            int orig_wl = wl;
            int need_len = wl;
            for (i = fit; i < wl; i++) {
                if (wbuf[i] == L' ') {
                    need_len = i + 1;
                    break;
                }
            }
            if (!pcore_measure_wide_limit(fstyle, wbuf, need_len, dx, NULL,
                    0, &measured)) {
                if (heap_buf) {
                    free(wbuf);
                    free(dx);
                    free(byteofs);
                }
                return NSERROR_OK;
            }
            if (need_len < orig_wl && dx[need_len - 1] < x) {
                /* Defensive fallback if GDI lpnFit underestimated width. */
                if (!pcore_measure_wide_limit(fstyle, wbuf, orig_wl, dx, NULL,
                        0, &measured)) {
                    if (heap_buf) {
                        free(wbuf);
                        free(dx);
                        free(byteofs);
                    }
                    return NSERROR_OK;
                }
                need_len = orig_wl;
            }
            wl = need_len;
            fit = 0;
            while (fit < wl && dx[fit] < x) {
                fit++;
            }
        }
    }

    if (fit >= wl) {
        /* Whole string fits: no split. */
        *char_offset = length;
        *actual_x = dx[wl - 1];
    } else {
        /* NetSurf's layout_text_box_split expects *char_offset to point AT
         * the space character and *actual_x to be the width BEFORE the space,
         * and layout_line compares (x1 - x0 <= x + space_before + w).
         * Prefer the last space whose preceding text strictly fits (< x). */
        sp = -1;
        for (i = (fit < wl ? fit : wl - 1); i > 0; i--) {
            if (wbuf[i] == L' ' && dx[i - 1] < x) {
                sp = i;
                break;
            }
        }
        if (sp < 0) {
            /* No break fits: first space after x (actual_x >= x). */
            for (i = (fit > 0 ? fit : 1); i < wl; i++) {
                if (wbuf[i] == L' ') {
                    sp = i;
                    break;
                }
            }
        }
        if (sp > 0) {
            *char_offset = (size_t) byteofs[sp];
            *actual_x = dx[sp - 1];
        } else {
            *char_offset = length;                    /* unsplittable */
            *actual_x = dx[wl - 1];
        }
    }
    /* CSS-aware line layout alone sets this hint. Ordinary spaces which
     * fit win; min-content/width/position never request emergency splits. */
    if ((fstyle->flags & FONTF_EMERGENCY_WRAP) && *actual_x > x && x > 0) {
        int word_end;
        word_end = 0;
        while (word_end < wl && wbuf[word_end] != L' ') {
            word_end++;
        }
        /* A break including a trailing space can exceed x even though the
         * word fits. That is not an unbreakable overlong word: preserve the
         * existing ordinary-break path exactly, rather than cutting prose. */
        if (word_end > 0 && dx[word_end - 1] > x) {
            pcore_emergency_split(string, byteofs, dx, wl, x,
                    char_offset, actual_x);
        }
    }
    if (*char_offset == 0) {
        *char_offset = length;   /* contract: never return 0 */
    }
    if (heap_buf) {
        free(wbuf);
        free(dx);
        free(byteofs);
    }
    return NSERROR_OK;
}

/* The GDI font-measurement table. Non-static: layout.c / redraw.c (M4/M5)
 * install it as content->font_func and guit->layout respectively. */
const struct gui_layout_table pcore_gdi_layout = {
    gdi_font_width,
    gdi_font_position,
    gdi_font_split
};

/* ------------------------------------------------------------------ */
/* M1 self-test: drive the plotter directly (no layout engine yet)     */
/* ------------------------------------------------------------------ */

PCORE_API void PCore_PlotTest(HDC hdc)
{
    pcore_plot_ctx        pctx;
    struct redraw_context rc;
    plot_style_t          box;
    plot_style_t          ln;
    plot_font_style_t     fs;
    struct rect           r;

    if (hdc == NULL) {
        return;
    }

    pcore_plot_context_begin(&pctx, hdc);
    memset(&rc, 0, sizeof(rc));
    rc.interactive = false;
    rc.background_images = false;
    rc.plot = &pcore_gdi_plotters;
    rc.priv = &pctx;

    /* A grey box with a 2px SOLID red border. */
    memset(&box, 0, sizeof(box));
    box.fill_type = PLOT_OP_TYPE_SOLID;
    box.fill_colour = 0x00d9d9d9;                  /* grey (channel-neutral) */
    box.stroke_type = PLOT_OP_TYPE_SOLID;
    box.stroke_width = plot_style_int_to_fixed(2);
    box.stroke_colour = 0x000000ff;                /* XBGR: red */
    r.x0 = 10; r.y0 = 10; r.x1 = 220; r.y1 = 70;
    rc.plot->rectangle(&rc, &box, &r);

    /* Black text inside the box (y is the BASELINE). */
    memset(&fs, 0, sizeof(fs));
    fs.family = PLOT_FONT_FAMILY_SANS_SERIF;
    fs.size = plot_style_int_to_fixed(12);         /* 12pt */
    fs.weight = 400;
    fs.flags = FONTF_NONE;
    fs.foreground = 0x00000000;                    /* black */
    fs.background = 0x00ffffff;
    rc.plot->text(&rc, &fs, 20, 46,
            "Positron GDI plotter OK", 23);

    /* A DOTTED blue box border (no fill) - drawn by hand, since WinCE pens
     * are solid-only. */
    memset(&box, 0, sizeof(box));
    box.fill_type = PLOT_OP_TYPE_NONE;
    box.stroke_type = PLOT_OP_TYPE_DOT;
    box.stroke_width = plot_style_int_to_fixed(2);
    box.stroke_colour = 0x00ff0000;                /* XBGR: blue */
    r.x0 = 10; r.y0 = 82; r.x1 = 220; r.y1 = 120;
    rc.plot->rectangle(&rc, &box, &r);

    /* A DASHED green line below. */
    memset(&ln, 0, sizeof(ln));
    ln.stroke_type = PLOT_OP_TYPE_DASH;
    ln.stroke_width = plot_style_int_to_fixed(2);
    ln.stroke_colour = 0x0000ff00;                 /* XBGR: green */
    r.x0 = 10; r.y0 = 134; r.x1 = 220; r.y1 = 134;
    rc.plot->line(&rc, &ln, &r);
    pcore_plot_context_end(&pctx);
}

/* M2 self-test: measure a known string and find a split point, formatting a
 * numeric summary so the font table can be sanity-checked without a window. */
PCORE_API void PCore_FontTest(char *out, int cap)
{
    static const char *S = "Hello world example";  /* 19 bytes */
    plot_font_style_t fs;
    int w = 0;
    size_t off = 0;
    int ax = 0;
    WCHAR wtmp[256];

    if (out == NULL || cap <= 0) {
        return;
    }
    memset(&fs, 0, sizeof(fs));
    fs.family = PLOT_FONT_FAMILY_SANS_SERIF;
    fs.size = plot_style_int_to_fixed(12);
    fs.weight = 400;
    fs.flags = FONTF_NONE;
    fs.foreground = 0x00000000;
    fs.background = 0x00ffffff;

    pcore_gdi_layout.width(&fs, S, 19, &w);
    pcore_gdi_layout.split(&fs, S, 19, w / 2, &off, &ax);

    /* WinCE coredll exports only wsprintfW (Unicode); format wide then narrow. */
    wsprintfW(wtmp,
            L"width('Hello world example')=%d px\r\n"
            L"split at half-width(%d): byte offset=%d, x=%d\r\n"
            L"(offset should land on a space boundary)",
            w, w / 2, (int) off, ax);
    WideCharToMultiByte(CP_ACP, 0, wtmp, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}
