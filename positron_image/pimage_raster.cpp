/*
 * pimage_raster.cpp - adapt libsvgtiny output to NanoSVG's anti-aliased
 * software rasterizer, then composite the premultiplied pixels with WM GDI.
 */

#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include <svgtiny.h>

/* The Windows Mobile VS2008 CRT exposes the double-precision forms only. */
static float pimage_cosf(float value) { return (float) cos((double) value); }
static float pimage_sinf(float value) { return (float) sin((double) value); }
static float pimage_atan2f(float y, float x)
{
    return (float) atan2((double) y, (double) x);
}
static float pimage_acosf(float value) { return (float) acos((double) value); }

#define cosf pimage_cosf
#define sinf pimage_sinf
#define atan2f pimage_atan2f
#define acosf pimage_acosf
#define NANOSVGRAST_IMPLEMENTATION
#include "third_party/nanosvg/nanosvgrast.h"
#undef cosf
#undef sinf
#undef atan2f
#undef acosf

#include "pimage_raster.h"
#include "pimage_arena.h"
#include "positron_accel_loader.h"

#ifdef _WIN32_WCE
typedef BOOL (WINAPI *pimage_alphablend_fn)(HDC, int, int, int, int,
        HDC, int, int, int, int, BLENDFUNCTION);

static pimage_alphablend_fn pimage_resolve_alphablend(void)
{
    static int resolved = 0;
    static pimage_alphablend_fn fn = NULL;

    if (!resolved) {
        HMODULE core = GetModuleHandleW(L"coredll.dll");
        if (core != NULL) {
            fn = (pimage_alphablend_fn) GetProcAddress(core, L"AlphaBlend");
        }
        resolved = 1;
    }
    return fn;
}
#endif

/* Pure-C banded premultiplied AC_SRC_OVER fallback for WinCE 5.0 ROMs built
 * without SYSGEN_GDI_ALPHABLEND (coredll ordinal 1883). */
static int pimage_software_alphablend_dib(HDC hdc, int dx, int dy,
        int dw, int dh, HBITMAP src_dib, int sx, int sy, int sw, int sh,
        unsigned int const_alpha)
{
    DIBSECTION ds;
    const unsigned char *src_bits;
    int src_total_w;
    int src_total_h;
    int src_bottom_up;
    int src_stride;
    int dst_stride;
    int band_rows;
    BITMAPINFO bmi;
    unsigned char *tmp_bits;
    HBITMAP tmp_bmp;
    HDC tmp_dc;
    HBITMAP old_bmp;
    int row0;
    RECT clip;
    int rx0, ry0, draw_w, draw_h;
    int step, step_rem, sample0, rem0;
    unsigned char *sample_row;
    const PositronAccelVTable *vt;
    __int64 end_x, end_y, start;

    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || src_dib == NULL) {
        return 0;
    }
    memset(&ds, 0, sizeof(ds));
    if (GetObject(src_dib, sizeof(ds), &ds) < (int) sizeof(BITMAP) ||
            ds.dsBm.bmBits == NULL || ds.dsBm.bmBitsPixel != 32) {
        return 0;
    }
    src_bits = (const unsigned char *) ds.dsBm.bmBits;
    src_total_w = ds.dsBm.bmWidth;
    if (ds.dsBmih.biHeight == LONG_MIN) return 0;
    src_total_h = ds.dsBmih.biHeight < 0 ? -ds.dsBmih.biHeight : ds.dsBmih.biHeight;
    src_bottom_up = ds.dsBmih.biHeight > 0 ? 1 : 0;
    src_stride = ds.dsBm.bmWidthBytes;
    if (src_total_w <= 0 || src_total_w > INT_MAX / 4 ||
            src_total_h <= 0 || src_stride < src_total_w * 4 ||
            (size_t) src_total_h > (size_t) -1 / (size_t) src_stride) {
        return 0;
    }
    end_x = (__int64) dx + dw;
    end_y = (__int64) dy + dh;
    if (end_x > INT_MAX || end_y > INT_MAX) return 0;
    if (GetClipBox(hdc, &clip) == ERROR) return 0;
    if ((__int64) clip.left >= end_x || (__int64) clip.top >= end_y ||
            clip.right <= dx || clip.bottom <= dy || const_alpha == 0U) return 1;
    rx0 = clip.left > dx ? (int) ((__int64) clip.left - dx) : 0;
    ry0 = clip.top > dy ? (int) ((__int64) clip.top - dy) : 0;
    draw_w = (int) (end_x < clip.right ? end_x : clip.right) - (dx + rx0);
    draw_h = (int) (end_y < clip.bottom ? end_y : clip.bottom) - (dy + ry0);
    if (draw_w <= 0 || draw_h <= 0) return 1;
    if (draw_w > INT_MAX / 4) return 0;
    dst_stride = draw_w * 4;
    band_rows = (int) ((256U * 1024U) / (size_t) dst_stride);
    if (band_rows < 1) band_rows = 1;
    if (band_rows > draw_h) band_rows = draw_h;
    if ((size_t) band_rows > (size_t) -1 / (size_t) dst_stride) return 0;
    /* floor(rx * sw / dw): quotient plus a bounded remainder carry.
     * Splitting sw first avoids both per-pixel division and sw/dw iterations. */
    step = sw / dw;
    step_rem = sw % dw;
    start = (__int64) rx0 * sw;
    sample0 = (int) (start / dw);
    rem0 = (int) (start % dw);

    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = draw_w;
    bmi.bmiHeader.biHeight = -band_rows; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    tmp_bits = NULL;
    tmp_bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS,
            (void **) &tmp_bits, NULL, 0);
    if (tmp_bmp == NULL || tmp_bits == NULL) {
        if (tmp_bmp != NULL) DeleteObject(tmp_bmp);
        return 0;
    }
    tmp_dc = CreateCompatibleDC(hdc);
    if (tmp_dc == NULL) {
        DeleteObject(tmp_bmp);
        return 0;
    }
    old_bmp = (HBITMAP) SelectObject(tmp_dc, tmp_bmp);
    if (old_bmp == NULL || old_bmp == (HBITMAP) -1) {
        DeleteDC(tmp_dc);
        DeleteObject(tmp_bmp);
        return 0;
    }
    sample_row = sw != dw && dst_stride <= 16384 ?
            (unsigned char *) malloc((size_t) dst_stride) : NULL;
    vt = PositronAccel_GetVTable();

    for (row0 = 0; row0 < draw_h; ) {
        int cur_rows = draw_h - row0;
        int ry;
        if (cur_rows > band_rows) cur_rows = band_rows;
        if (!BitBlt(tmp_dc, 0, 0, draw_w, cur_rows, hdc,
                dx + rx0, dy + ry0 + row0, SRCCOPY)) break;
        for (ry = 0; ry < cur_rows; ry++) {
            __int64 source_y = (__int64) sy +
                    ((__int64) (ry0 + row0 + ry) * sh) / dh;
            int src_y;
            int buf_y;
            const unsigned char *srow;
            unsigned char *drow;
            int rx;
            int sample = sample0;
            unsigned int rem = (unsigned int) rem0;
            src_y = source_y < 0 ? 0 : source_y >= src_total_h ?
                    src_total_h - 1 : (int) source_y;
            buf_y = src_bottom_up ? (src_total_h - 1 - src_y) : src_y;
            srow = src_bits + (size_t) buf_y * (size_t) src_stride;
            drow = tmp_bits + (size_t) ry * (size_t) dst_stride;
            if (vt != NULL && vt->blend_premul_bgra_over != NULL &&
                    const_alpha == 255U && sw == dw &&
                    (__int64) sx + rx0 >= 0 &&
                    (__int64) sx + rx0 + draw_w <= src_total_w) {
                vt->blend_premul_bgra_over(drow,
                        srow + (size_t) (sx + rx0) * 4U, draw_w);
                continue;
            }
            for (rx = 0; rx < draw_w; rx++) {
                __int64 source_x = (__int64) sx + sample;
                int src_x;
                const unsigned char *sp;
                unsigned char *dp;
                unsigned int sa;
                src_x = source_x < 0 ? 0 : source_x >= src_total_w ?
                        src_total_w - 1 : (int) source_x;
                sp = srow + (size_t) src_x * 4U;
                /* No last-pixel advance: sample always remains below sw. */
                if (rx + 1 < draw_w) {
                    sample += step;
                    rem += (unsigned int) step_rem;
                    if (rem >= (unsigned int) dw) {
                        rem -= (unsigned int) dw;
                        sample++;
                    }
                }
                if (sample_row != NULL) {
                    memcpy(sample_row + (size_t) rx * 4U, sp, 4U);
                }
                if (sample_row != NULL && const_alpha == 255U &&
                        vt != NULL && vt->blend_premul_bgra_over != NULL) continue;
                sa = sp[3];
                sa = (sa * const_alpha + 127U) / 255U;
                if (sa == 0U) continue;
                dp = drow + (size_t) rx * 4U;
                if (sa == 255U) {
                    dp[0] = sp[0];
                    dp[1] = sp[1];
                    dp[2] = sp[2];
                    dp[3] = 255U;
                } else {
                    unsigned int inv = 255U - sa;
                    unsigned int b = ((unsigned int) sp[0] * const_alpha + 127U) / 255U +
                            (((unsigned int) dp[0] * inv + 127U) / 255U);
                    unsigned int g = ((unsigned int) sp[1] * const_alpha + 127U) / 255U +
                            (((unsigned int) dp[1] * inv + 127U) / 255U);
                    unsigned int r = ((unsigned int) sp[2] * const_alpha + 127U) / 255U +
                            (((unsigned int) dp[2] * inv + 127U) / 255U);
                    dp[0] = (unsigned char) (b > 255U ? 255U : b);
                    dp[1] = (unsigned char) (g > 255U ? 255U : g);
                    dp[2] = (unsigned char) (r > 255U ? 255U : r);
                    dp[3] = 255U;
                }
            }
            if (sample_row != NULL && const_alpha == 255U &&
                    vt != NULL && vt->blend_premul_bgra_over != NULL) {
                vt->blend_premul_bgra_over(drow, sample_row, draw_w);
            }
        }
        if (!BitBlt(hdc, dx + rx0, dy + ry0 + row0, draw_w, cur_rows,
                tmp_dc, 0, 0, SRCCOPY)) break;
        row0 += cur_rows;
    }

    free(sample_row);
    SelectObject(tmp_dc, old_bmp);
    DeleteDC(tmp_dc);
    DeleteObject(tmp_bmp);
    return row0 == draw_h;
}

static int pimage_alphablend_dib(HDC hdc, int dx, int dy, int dw, int dh,
        HDC src_dc, HBITMAP src_dib, int sx, int sy, int sw, int sh,
        BLENDFUNCTION blend)
{
#ifdef _WIN32_WCE
    pimage_alphablend_fn fn = pimage_resolve_alphablend();
    if (fn != NULL) {
        return fn(hdc, dx, dy, dw, dh, src_dc, sx, sy, sw, sh, blend) ? 1 : 0;
    }
    return pimage_software_alphablend_dib(hdc, dx, dy, dw, dh, src_dib,
            sx, sy, sw, sh, blend.SourceConstantAlpha);
#else
    /* Win32 diagnostic switch exercises the CE fallback without new ABI. */
    char software[2];
    if (GetEnvironmentVariableA("POSITRON_IMAGE_SOFTWARE_BLEND", software,
            sizeof(software)) == 1 && software[0] == '1') {
        return pimage_software_alphablend_dib(hdc, dx, dy, dw, dh, src_dib,
                sx, sy, sw, sh, blend.SourceConstantAlpha);
    }
    return AlphaBlend(hdc, dx, dy, dw, dh, src_dc, sx, sy, sw, sh, blend) ? 1 : 0;
#endif
}

#define PIMAGE_RASTER_MAX_PIXELS 2097152
#define PIMAGE_RASTER_CACHE_MAX_BYTES (2 * 1024 * 1024)

#define PIMAGE_ITEM_PATHS 1
#define PIMAGE_ITEM_TEXT 2

typedef struct pimage_raster_item {
    int type;
    NSVGshape *shapes;
    const struct svgtiny_shape *text_shape;
    HBITMAP cached_bitmap;
    int cached_width;
    int cached_height;
    size_t cached_bytes;
    struct pimage_raster_item *next;
} pimage_raster_item;

typedef struct pimage_raster_image {
    float width;
    float height;
    NSVGrasterizer *rasterizer;
    pimage_raster_item *items;
    size_t cached_bytes_total;
} pimage_raster_image;

typedef struct pimage_path_builder {
    NSVGpath *path;
    int capacity;
    float current_x;
    float current_y;
} pimage_path_builder;

static unsigned int pimage_nsvg_color(svgtiny_colour color)
{
	return ((unsigned int) svgtiny_RED(color)) |
			((unsigned int) svgtiny_GREEN(color) << 8) |
			((unsigned int) svgtiny_BLUE(color) << 16) |
			0xff000000UL;
}

static unsigned int pimage_nsvg_stroke_color(svgtiny_colour color,
		float opacity)
{
	unsigned int alpha;

	if (opacity <= 0.0f) {
		alpha = 0;
	} else if (opacity >= 1.0f) {
		alpha = 255;
	} else {
		alpha = (unsigned int) (opacity * 255.0f + 0.5f);
	}
	return ((unsigned int) svgtiny_RED(color)) |
			((unsigned int) svgtiny_GREEN(color) << 8) |
			((unsigned int) svgtiny_BLUE(color) << 16) |
			(alpha << 24);
}

static unsigned int pimage_nsvg_gradient_color(
        const struct svgtiny_gradient_stop *stop)
{
    unsigned int alpha;

    if (stop->opacity <= 0.0f) {
        alpha = 0;
    } else if (stop->opacity >= 1.0f) {
        alpha = 255;
    } else {
        alpha = (unsigned int) (stop->opacity * 255.0f + 0.5f);
    }
    return (pimage_nsvg_color(stop->color) & 0x00ffffffUL) |
            (alpha << 24);
}

static int pimage_path_reserve(pimage_path_builder *builder, int needed)
{
    float *points;
    int capacity;

    if (needed <= builder->capacity) {
        return 1;
    }
    capacity = (builder->capacity == 0) ? 16 : builder->capacity;
    while (capacity < needed) {
        if (capacity > 262144) {
            return 0;
        }
        capacity *= 2;
    }
    points = (float *) realloc(builder->path->pts,
            (size_t) capacity * 2 * sizeof(float));
    if (points == NULL) {
        return 0;
    }
    builder->path->pts = points;
    builder->capacity = capacity;
    return 1;
}

static int pimage_path_add_point(pimage_path_builder *builder,
        float x, float y)
{
    int index;

    if (!pimage_path_reserve(builder, builder->path->npts + 1)) {
        return 0;
    }
    index = builder->path->npts * 2;
    builder->path->pts[index] = x;
    builder->path->pts[index + 1] = y;
    builder->path->npts++;
    builder->current_x = x;
    builder->current_y = y;
    return 1;
}

static int pimage_path_add_cubic(pimage_path_builder *builder,
        float c1x, float c1y, float c2x, float c2y, float x, float y)
{
    return pimage_path_add_point(builder, c1x, c1y) &&
            pimage_path_add_point(builder, c2x, c2y) &&
            pimage_path_add_point(builder, x, y);
}

static int pimage_path_add_line(pimage_path_builder *builder,
        float x, float y)
{
    float dx;
    float dy;
    float c1x;
    float c1y;
    float c2x;
    float c2y;

    dx = x - builder->current_x;
    dy = y - builder->current_y;
    c1x = builder->current_x + dx / 3.0f;
    c1y = builder->current_y + dy / 3.0f;
    c2x = builder->current_x + dx * 2.0f / 3.0f;
    c2y = builder->current_y + dy * 2.0f / 3.0f;
    return pimage_path_add_cubic(builder, c1x, c1y, c2x, c2y, x, y);
}

static void pimage_free_paths(NSVGpath *path)
{
    NSVGpath *next;

    while (path != NULL) {
        next = path->next;
        free(path->pts);
        free(path);
        path = next;
    }
}

static void pimage_free_shapes(NSVGshape *shape)
{
    NSVGshape *next;

    while (shape != NULL) {
        next = shape->next;
        pimage_free_paths(shape->paths);
        if (shape->fill.type == NSVG_PAINT_LINEAR_GRADIENT ||
                shape->fill.type == NSVG_PAINT_RADIAL_GRADIENT) {
            free(shape->fill.gradient);
        }
        if (shape->stroke.type == NSVG_PAINT_LINEAR_GRADIENT ||
                shape->stroke.type == NSVG_PAINT_RADIAL_GRADIENT) {
            free(shape->stroke.gradient);
        }
        free(shape);
        shape = next;
    }
}

static void pimage_free_items(pimage_raster_item *item)
{
    pimage_raster_item *next;

    while (item != NULL) {
        next = item->next;
        if (item->cached_bitmap != NULL) {
            DeleteObject(item->cached_bitmap);
            item->cached_bitmap = NULL;
        }
        pimage_free_shapes(item->shapes);
        free(item);
        item = next;
    }
}

static int pimage_finish_path(pimage_path_builder *builder,
        NSVGpath **first, NSVGpath **last)
{
    NSVGpath *path;

    path = builder->path;
    if (path == NULL) {
        return 1;
    }
    builder->path = NULL;
    builder->capacity = 0;
    if (path->npts < 4 || ((path->npts - 1) % 3) != 0) {
        free(path->pts);
        free(path);
        return 1;
    }
    if (*last == NULL) {
        *first = path;
    } else {
        (*last)->next = path;
    }
    *last = path;
    return 1;
}

static int pimage_begin_path(pimage_path_builder *builder,
        NSVGpath **first, NSVGpath **last, float x, float y)
{
    if (!pimage_finish_path(builder, first, last)) {
        return 0;
    }
    builder->path = (NSVGpath *) calloc(1, sizeof(NSVGpath));
    if (builder->path == NULL) {
        return 0;
    }
    return pimage_path_add_point(builder, x, y);
}

static NSVGpath *pimage_convert_paths(const struct svgtiny_shape *source)
{
    pimage_path_builder builder;
    NSVGpath *first;
    NSVGpath *last;
    unsigned int i;
    int command;

    memset(&builder, 0, sizeof(builder));
    first = NULL;
    last = NULL;
    for (i = 0; i < source->path_length; ) {
        command = (int) source->path[i];
        if (command == svgtiny_PATH_MOVE) {
            if (i + 2 >= source->path_length ||
                    !pimage_begin_path(&builder, &first, &last,
                    source->path[i + 1], source->path[i + 2])) {
                goto error;
            }
            i += 3;
        } else if (command == svgtiny_PATH_LINE) {
            if (builder.path == NULL || i + 2 >= source->path_length ||
                    !pimage_path_add_line(&builder,
                    source->path[i + 1], source->path[i + 2])) {
                goto error;
            }
            i += 3;
        } else if (command == svgtiny_PATH_BEZIER) {
            if (builder.path == NULL || i + 6 >= source->path_length ||
                    !pimage_path_add_cubic(&builder,
                    source->path[i + 1], source->path[i + 2],
                    source->path[i + 3], source->path[i + 4],
                    source->path[i + 5], source->path[i + 6])) {
                goto error;
            }
            i += 7;
        } else if (command == svgtiny_PATH_CLOSE) {
            if (builder.path == NULL) {
                goto error;
            }
            builder.path->closed = 1;
            if (!pimage_finish_path(&builder, &first, &last)) {
                goto error;
            }
            i += 1;
        } else {
            goto error;
        }
    }
    if (!pimage_finish_path(&builder, &first, &last)) {
        goto error;
    }
    return first;

error:
    if (builder.path != NULL) {
        free(builder.path->pts);
        free(builder.path);
    }
    pimage_free_paths(first);
    return NULL;
}

static NSVGshape *pimage_convert_shape(const struct svgtiny_shape *source)
{
    NSVGshape *shape;
    NSVGgradient *gradient;
    size_t gradient_size;
    unsigned int i;

    if (source->path == NULL) {
        return NULL;
    }
    shape = (NSVGshape *) calloc(1, sizeof(NSVGshape));
    if (shape == NULL) {
        return NULL;
    }
    shape->paths = pimage_convert_paths(source);
    if (shape->paths == NULL) {
        free(shape);
        return NULL;
    }
    if (source->fill_gradient_type != svgtiny_GRADIENT_NONE &&
            source->fill_gradient_stop_count != 0) {
        gradient_size = sizeof(NSVGgradient) +
                (source->fill_gradient_stop_count - 1) *
                sizeof(NSVGgradientStop);
        gradient = (NSVGgradient *) calloc(1, gradient_size);
        if (gradient == NULL) {
            pimage_free_paths(shape->paths);
            free(shape);
            return NULL;
        }
        memcpy(gradient->xform, source->fill_gradient_xform,
                sizeof(gradient->xform));
        gradient->spread = NSVG_SPREAD_PAD;
        gradient->nstops = (int) source->fill_gradient_stop_count;
        for (i = 0; i < source->fill_gradient_stop_count; i++) {
            gradient->stops[i].offset =
                    source->fill_gradient_stop[i].offset;
            gradient->stops[i].color = pimage_nsvg_gradient_color(
                    &source->fill_gradient_stop[i]);
        }
        shape->fill.type =
                (source->fill_gradient_type == svgtiny_GRADIENT_RADIAL) ?
                NSVG_PAINT_RADIAL_GRADIENT : NSVG_PAINT_LINEAR_GRADIENT;
        shape->fill.gradient = gradient;
    } else {
        shape->fill.type = (source->fill == svgtiny_TRANSPARENT) ?
                NSVG_PAINT_NONE : NSVG_PAINT_COLOR;
        shape->fill.color = pimage_nsvg_color(source->fill);
    }
    shape->stroke.type = (source->stroke == svgtiny_TRANSPARENT) ?
            NSVG_PAINT_NONE : NSVG_PAINT_COLOR;
	shape->stroke.color = pimage_nsvg_stroke_color(source->stroke,
			source->stroke_opacity);
	shape->opacity = (source->opacity >= 0.0f && source->opacity <= 1.0f) ?
			source->opacity : 1.0f;
	shape->strokeWidth = (float) source->stroke_width;
	shape->strokeLineJoin = NSVG_JOIN_MITER;
	shape->strokeLineCap = (source->stroke_linecap == svgtiny_LINECAP_ROUND) ?
			NSVG_CAP_ROUND : (source->stroke_linecap == svgtiny_LINECAP_SQUARE) ?
			NSVG_CAP_SQUARE : NSVG_CAP_BUTT;
    shape->miterLimit = 4.0f;
    shape->fillRule = (source->fill_rule == svgtiny_FILL_EVENODD) ?
            NSVG_FILLRULE_EVENODD : NSVG_FILLRULE_NONZERO;
    shape->flags = NSVG_FLAGS_VISIBLE;
    return shape;
}

extern "C" void *pimage_raster_create(const struct svgtiny_diagram *diagram)
{
    pimage_raster_image *result;
    pimage_raster_item *item;
    pimage_raster_item *last_item;
    NSVGshape *shape;
    NSVGshape *last_shape;
    unsigned int i;

    if (diagram == NULL) {
        return NULL;
    }
    result = (pimage_raster_image *) calloc(1, sizeof(*result));
    if (result == NULL) {
        return NULL;
    }
    result->width = (float) diagram->width;
    result->height = (float) diagram->height;
    last_item = NULL;
    last_shape = NULL;
    for (i = 0; i < diagram->shape_count; i++) {
        if (diagram->shape[i].path == NULL && diagram->shape[i].text == NULL) {
            continue;
        }
        if (diagram->shape[i].text != NULL) {
            item = (pimage_raster_item *) calloc(1, sizeof(*item));
            if (item == NULL) {
                pimage_free_items(result->items);
                free(result);
                return NULL;
            }
            item->type = PIMAGE_ITEM_TEXT;
            item->text_shape = &diagram->shape[i];
            if (last_item == NULL) {
                result->items = item;
            } else {
                last_item->next = item;
            }
            last_item = item;
            last_shape = NULL;
            continue;
        }
        if (last_item == NULL || last_item->type != PIMAGE_ITEM_PATHS) {
            item = (pimage_raster_item *) calloc(1, sizeof(*item));
            if (item == NULL) {
                pimage_free_items(result->items);
                free(result);
                return NULL;
            }
            item->type = PIMAGE_ITEM_PATHS;
            if (last_item == NULL) {
                result->items = item;
            } else {
                last_item->next = item;
            }
            last_item = item;
            last_shape = NULL;
        }
        shape = pimage_convert_shape(&diagram->shape[i]);
        if (shape == NULL) {
            pimage_free_items(result->items);
            free(result);
            return NULL;
        }
        if (last_shape == NULL) {
            last_item->shapes = shape;
        } else {
            last_shape->next = shape;
        }
        last_shape = shape;
    }
    result->rasterizer = nsvgCreateRasterizer();
    if (result->rasterizer == NULL) {
        pimage_free_items(result->items);
        free(result);
        return NULL;
    }
    return result;
}

extern "C" void pimage_raster_free(void *raster_image)
{
    pimage_raster_image *image = (pimage_raster_image *) raster_image;

    if (image != NULL) {
        nsvgDeleteRasterizer(image->rasterizer);
        pimage_free_items(image->items);
        free(image);
    }
}

static int pimage_make_raster_size(const pimage_raster_image *image,
        int width, int height, int *out_width, int *out_height,
        float *out_scale)
{
    double scale_x;
    double scale_y;
    double scale;
    double pixels;
    int raster_width;
    int raster_height;

    if (image->width <= 0.0f || image->height <= 0.0f ||
            width <= 0 || height <= 0) {
        return 0;
    }
    scale_x = (double) width / (double) image->width;
    scale_y = (double) height / (double) image->height;
    scale = (scale_x > scale_y) ? scale_x : scale_y;
    pixels = (double) image->width * (double) image->height *
            scale * scale;
    if (pixels > PIMAGE_RASTER_MAX_PIXELS) {
        scale = sqrt((double) PIMAGE_RASTER_MAX_PIXELS /
                ((double) image->width * (double) image->height));
    }
    raster_width = (int) ceil((double) image->width * scale);
    raster_height = (int) ceil((double) image->height * scale);
    if (raster_width < 1) { raster_width = 1; }
    if (raster_height < 1) { raster_height = 1; }
    if ((double) raster_width * (double) raster_height >
            PIMAGE_RASTER_MAX_PIXELS) {
        return 0;
    }
    *out_width = raster_width;
    *out_height = raster_height;
    *out_scale = (float) scale;
    return 1;
}

static void pimage_premultiply_rows(const unsigned char *rgba,
        unsigned char *dib_bits, int raster_width, int row_start,
        int row_count, int stride)
{
    int r;
    int column;
    int alpha;
    const unsigned char *source;
    unsigned char *target;
    const PositronAccelVTable *vt;

    vt = PositronAccel_GetVTable();
    if (vt != NULL && vt->premultiply_rgba_to_bgra != NULL) {
        for (r = 0; r < row_count; r++) {
            source = rgba + (size_t) (row_start + r) * (size_t) stride;
            target = dib_bits + (size_t) (row_count - 1 - r) * (size_t) stride;
            vt->premultiply_rgba_to_bgra(target, source, raster_width);
        }
        return;
    }

    /* Exact division-free premultiply: ((c * a + 128) + ((c * a + 128) >> 8)) >> 8
     * is bit-for-bit identical to (c * a + 127) / 255 for all 0..255 inputs. */
    for (r = 0; r < row_count; r++) {
        source = rgba + (size_t) (row_start + r) * (size_t) stride;
        target = dib_bits + (size_t) (row_count - 1 - r) * (size_t) stride;
        for (column = 0; column < raster_width; column++) {
            alpha = source[3];
            if (alpha == 0) {
                target[0] = 0;
                target[1] = 0;
                target[2] = 0;
                target[3] = 0;
            } else if (alpha == 255) {
                target[0] = source[2];
                target[1] = source[1];
                target[2] = source[0];
                target[3] = 255;
            } else {
                int tb = source[2] * alpha + 128;
                int tg = source[1] * alpha + 128;
                int tr = source[0] * alpha + 128;
                target[0] = (unsigned char) ((tb + (tb >> 8)) >> 8);
                target[1] = (unsigned char) ((tg + (tg >> 8)) >> 8);
                target[2] = (unsigned char) ((tr + (tr >> 8)) >> 8);
                target[3] = (unsigned char) alpha;
            }
            source += 4;
            target += 4;
        }
    }
}

/* Banded CreateDIBSection + AlphaBlend for large rasters (> cache cap or when
 * WinCE 32 MiB Slot-0 lacks a contiguous multi-megabyte DIBSection gap). */
static int pimage_draw_rgba_banded(const unsigned char *rgba, HDC hdc,
        int x, int y, int width, int height,
        int raster_width, int raster_height, int stride)
{
    const size_t k_band_budget = 256U * 1024U;
    int band_rows;
    BITMAPINFO bitmap_info;
    unsigned char *dib_bits = NULL;
    HBITMAP bitmap;
    HDC memory_dc;
    HBITMAP old_bitmap;
    BLENDFUNCTION blend;
    int y0;
    int ok = 1;

    if (stride <= 0 || raster_width <= 0 || raster_height <= 0) {
        return 0;
    }
    band_rows = (int) (k_band_budget / (size_t) stride);
    if (band_rows < 1) {
        band_rows = 1;
    }
    if (band_rows > raster_height) {
        band_rows = raster_height;
    }

    memset(&bitmap_info, 0, sizeof(bitmap_info));
    bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap_info.bmiHeader.biWidth = raster_width;
    bitmap_info.bmiHeader.biHeight = band_rows;
    bitmap_info.bmiHeader.biPlanes = 1;
    bitmap_info.bmiHeader.biBitCount = 32;
    bitmap_info.bmiHeader.biCompression = BI_RGB;
    bitmap = CreateDIBSection(hdc, &bitmap_info, DIB_RGB_COLORS,
            (void **) &dib_bits, NULL, 0);
    if (bitmap == NULL || dib_bits == NULL) {
        if (bitmap != NULL) {
            DeleteObject(bitmap);
        }
        return 0;
    }
    memory_dc = CreateCompatibleDC(hdc);
    if (memory_dc == NULL) {
        DeleteObject(bitmap);
        return 0;
    }
    old_bitmap = (HBITMAP) SelectObject(memory_dc, bitmap);
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    for (y0 = 0; y0 < raster_height; y0 += band_rows) {
        int cur_rows = raster_height - y0;
        int dst_y0;
        int dst_y1;
        int src_y_top;

        if (cur_rows > band_rows) {
            cur_rows = band_rows;
        }
        dst_y0 = y + (int) (((__int64) y0 * (__int64) height) /
                (__int64) raster_height);
        dst_y1 = y + (int) (((__int64) (y0 + cur_rows) * (__int64) height) /
                (__int64) raster_height);
        if (dst_y1 <= dst_y0) {
            continue;
        }
        /* Bottom-up DIB of height band_rows: place cur_rows at top rows
         * [band_rows - cur_rows .. band_rows) so src_y_top = 0 works cleanly. */
        pimage_premultiply_rows(rgba,
                dib_bits + (size_t) (band_rows - cur_rows) * (size_t) stride,
                raster_width, y0, cur_rows, stride);
        src_y_top = 0;
        if (!pimage_alphablend_dib(hdc, x, dst_y0, width, dst_y1 - dst_y0,
                memory_dc, bitmap, 0, src_y_top, raster_width, cur_rows,
                blend)) {
            ok = 0;
            break;
        }
    }

    SelectObject(memory_dc, old_bitmap);
    DeleteDC(memory_dc);
    DeleteObject(bitmap);
    return ok;
}

static int pimage_draw_path_batch(pimage_raster_image *image,
        pimage_raster_item *item, HDC hdc, int x, int y,
        int width, int height, int raster_width, int raster_height,
        float scale)
{
    NSVGimage nsvg_image;
    unsigned char *rgba;
    unsigned char *dib_bits;
    BITMAPINFO bitmap_info;
    BLENDFUNCTION blend;
    HBITMAP bitmap;
    HBITMAP old_bitmap;
    HDC memory_dc;
    size_t bytes;
    int stride;
    int from_cache;
    int ok;

    stride = raster_width * 4;
    bytes = (size_t) stride * (size_t) raster_height;
    from_cache = 0;
    bitmap = NULL;

    if (item->cached_bitmap != NULL &&
            item->cached_width == raster_width &&
            item->cached_height == raster_height) {
        bitmap = item->cached_bitmap;
        from_cache = 1;
    } else {
        if (item->cached_bitmap != NULL) {
            DeleteObject(item->cached_bitmap);
            item->cached_bitmap = NULL;
            if (image->cached_bytes_total >= item->cached_bytes) {
                image->cached_bytes_total -= item->cached_bytes;
            } else {
                image->cached_bytes_total = 0;
            }
            item->cached_width = 0;
            item->cached_height = 0;
            item->cached_bytes = 0;
        }

        memset(&nsvg_image, 0, sizeof(nsvg_image));
        nsvg_image.width = image->width;
        nsvg_image.height = image->height;
        nsvg_image.shapes = item->shapes;
        rgba = (unsigned char *) pimage_large_alloc(bytes);
        if (rgba == NULL) {
            return 0;
        }
        nsvgRasterize(image->rasterizer, &nsvg_image, 0.0f, 0.0f, scale,
                rgba, raster_width, raster_height, stride);

        /* Non-cacheable large rasters (> 2 MiB) skip full-size CreateDIBSection
         * so WinCE 32 MiB Slot-0 never needs a multi-megabyte contiguous gap. */
        if (bytes > PIMAGE_RASTER_CACHE_MAX_BYTES) {
            ok = pimage_draw_rgba_banded(rgba, hdc, x, y, width, height,
                    raster_width, raster_height, stride);
            pimage_large_free(rgba);
            return ok;
        }

        memset(&bitmap_info, 0, sizeof(bitmap_info));
        bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap_info.bmiHeader.biWidth = raster_width;
        bitmap_info.bmiHeader.biHeight = raster_height;
        bitmap_info.bmiHeader.biPlanes = 1;
        bitmap_info.bmiHeader.biBitCount = 32;
        bitmap_info.bmiHeader.biCompression = BI_RGB;
        dib_bits = NULL;
        bitmap = CreateDIBSection(hdc, &bitmap_info, DIB_RGB_COLORS,
                (void **) &dib_bits, NULL, 0);
        if (bitmap == NULL || dib_bits == NULL) {
            if (bitmap != NULL) { DeleteObject(bitmap); }
            ok = pimage_draw_rgba_banded(rgba, hdc, x, y, width, height,
                    raster_width, raster_height, stride);
            pimage_large_free(rgba);
            return ok;
        }
        pimage_premultiply_rows(rgba, dib_bits, raster_width, 0,
                raster_height, stride);
        pimage_large_free(rgba);
    }

    memory_dc = CreateCompatibleDC(hdc);
    if (memory_dc == NULL) {
        if (!from_cache) {
            DeleteObject(bitmap);
        }
        return 0;
    }
    old_bitmap = (HBITMAP) SelectObject(memory_dc, bitmap);
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    ok = pimage_alphablend_dib(hdc, x, y, width, height, memory_dc, bitmap,
            0, 0, raster_width, raster_height, blend) ? 1 : 0;
    SelectObject(memory_dc, old_bitmap);
    DeleteDC(memory_dc);
    if (!from_cache) {
        if (ok && bytes <= PIMAGE_RASTER_CACHE_MAX_BYTES &&
                image->cached_bytes_total + bytes <=
                PIMAGE_RASTER_CACHE_MAX_BYTES) {
            item->cached_bitmap = bitmap;
            item->cached_width = raster_width;
            item->cached_height = raster_height;
            item->cached_bytes = bytes;
            image->cached_bytes_total += bytes;
        } else {
            DeleteObject(bitmap);
        }
    }
    return ok;
}

static const WCHAR *pimage_font_face(svgtiny_font_family family)
{
    if (family == svgtiny_FONT_MONOSPACE) {
        return L"Courier New";
    }
    if (family == svgtiny_FONT_SERIF) {
        return L"Times New Roman";
    }
    return L"Tahoma";
}

static int pimage_draw_text(const pimage_raster_image *image,
        const struct svgtiny_shape *shape, HDC hdc,
        int x, int y, int width, int height)
{
    WCHAR *wide;
    LOGFONTW font_desc;
    HFONT font;
    HFONT old_font;
    SIZE extent;
    COLORREF old_color;
    int old_mode;
    UINT old_align;
    double scale_x;
    double scale_y;
    double radians;
    double anchor;
    int wide_len;
    int font_height;
    int escapement;
    int draw_x;
    int draw_y;
    int ok;

    if (shape == NULL || shape->text == NULL ||
            shape->fill == svgtiny_TRANSPARENT) {
        return 1;
    }
    wide_len = MultiByteToWideChar(CP_UTF8, 0, shape->text, -1,
            NULL, 0);
    if (wide_len <= 1) {
        return wide_len == 1;
    }
    wide = (WCHAR *) malloc((size_t) wide_len * sizeof(WCHAR));
    if (wide == NULL) {
        return 0;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, shape->text, -1,
            wide, wide_len) == 0) {
        free(wide);
        return 0;
    }
    scale_x = (double) width / (double) image->width;
    scale_y = (double) height / (double) image->height;
    font_height = (int) floor((double) shape->text_size * scale_y + 0.5);
    if (font_height < 1) {
        font_height = 1;
    }
    escapement = (int) floor((double) shape->text_rotation * 10.0 + 0.5);
    memset(&font_desc, 0, sizeof(font_desc));
    font_desc.lfHeight = -font_height;
    font_desc.lfEscapement = escapement;
    font_desc.lfOrientation = escapement;
    font_desc.lfWeight = shape->text_weight;
    font_desc.lfItalic = shape->text_italic ? (BYTE) 1 : (BYTE) 0;
    font_desc.lfCharSet = DEFAULT_CHARSET;
    font_desc.lfOutPrecision = OUT_DEFAULT_PRECIS;
    font_desc.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    font_desc.lfQuality = DEFAULT_QUALITY;
    font_desc.lfPitchAndFamily = (shape->text_family ==
            svgtiny_FONT_MONOSPACE) ? (BYTE) (FIXED_PITCH | FF_MODERN) :
            (BYTE) (DEFAULT_PITCH | FF_DONTCARE);
    lstrcpyW(font_desc.lfFaceName, pimage_font_face(shape->text_family));
    font = CreateFontIndirectW(&font_desc);
    if (font == NULL) {
        free(wide);
        return 0;
    }
    old_font = (HFONT) SelectObject(hdc, font);
    old_mode = SetBkMode(hdc, TRANSPARENT);
    old_color = SetTextColor(hdc, RGB(svgtiny_RED(shape->fill),
            svgtiny_GREEN(shape->fill), svgtiny_BLUE(shape->fill)));
    old_align = SetTextAlign(hdc, TA_LEFT | TA_BASELINE);
    if (!GetTextExtentPoint32W(hdc, wide, wide_len - 1, &extent)) {
        extent.cx = 0;
        extent.cy = 0;
    }
    anchor = 0.0;
    if (shape->text_anchor == svgtiny_TEXT_ANCHOR_MIDDLE) {
        anchor = (double) extent.cx / 2.0;
    } else if (shape->text_anchor == svgtiny_TEXT_ANCHOR_END) {
        anchor = (double) extent.cx;
    }
    radians = (double) shape->text_rotation * 3.14159265358979323846 / 180.0;
    draw_x = x + (int) floor((double) shape->text_x * scale_x -
            anchor * cos(radians) + 0.5);
    draw_y = y + (int) floor((double) shape->text_y * scale_y -
            anchor * sin(radians) + 0.5);
    ok = ExtTextOutW(hdc, draw_x, draw_y, 0, NULL,
            wide, (UINT) (wide_len - 1), NULL) ? 1 : 0;
    SetTextAlign(hdc, old_align);
    SetTextColor(hdc, old_color);
    SetBkMode(hdc, old_mode);
    SelectObject(hdc, old_font);
    DeleteObject(font);
    free(wide);
    return ok;
}

extern "C" int pimage_raster_draw(void *raster_image, HDC hdc,
        int x, int y, int width, int height)
{
    pimage_raster_image *image = (pimage_raster_image *) raster_image;
    pimage_raster_item *item;
    float scale;
    int raster_width;
    int raster_height;

    if (image == NULL || hdc == NULL ||
            !pimage_make_raster_size(image, width, height,
            &raster_width, &raster_height, &scale)) {
        return 0;
    }
    for (item = image->items; item != NULL; item = item->next) {
        if (item->type == PIMAGE_ITEM_PATHS) {
            if (!pimage_draw_path_batch(image, item, hdc, x, y,
                    width, height, raster_width, raster_height, scale)) {
                return 0;
            }
        } else if (item->type == PIMAGE_ITEM_TEXT) {
            if (!pimage_draw_text(image, item->text_shape, hdc,
                    x, y, width, height)) {
                return 0;
            }
        }
    }
    return 1;
}
