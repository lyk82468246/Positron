/*
 * image_arena_tests.c - TEST 1395: positron_image 0x42000000+ large-buffer
 * pool and expanded >1M-pixel SVG rasterization regression.
 *
 * Uses WinCE VirtualQuery on 0x42000000-0x7E000000 to verify that large image
 * pixel buffers and >1M-pixel SVG rasters commit outside 32 MiB Slot-0 and
 * immediately MEM_DECOMMIT on release with zero leak.
 *
 * C89 only.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "positron_image.h"

static char g_t1395_err[320];
static char g_t1395_summary[320];

const char *test1395_image_arena_last_error(void)
{
    return g_t1395_err;
}

const char *test1395_image_arena_summary(void)
{
    return g_t1395_summary;
}

static void t1395_fail(const char *msg)
{
    _snprintf(g_t1395_err, sizeof(g_t1395_err) - 1, "%s", msg ? msg : "fail");
    g_t1395_err[sizeof(g_t1395_err) - 1] = '\0';
}

static DWORD t1395_large_commit_bytes(void)
{
    DWORD addr = 0x42000000UL;
    DWORD total = 0;
    MEMORY_BASIC_INFORMATION mbi;

    while (addr < 0x7E000000UL) {
        DWORD step;
        if (VirtualQuery((LPCVOID) addr, &mbi, sizeof(mbi)) == 0 ||
                mbi.RegionSize == 0) {
            step = 0x10000UL;
        } else {
            if (mbi.State == MEM_COMMIT) {
                total += (DWORD) mbi.RegionSize;
            }
            step = (DWORD) mbi.RegionSize;
        }
        if (step > 0x7E000000UL - addr) {
            break;
        }
        addr += step;
    }
    return total;
}

static void t1395_slot0_free(DWORD *out_total, DWORD *out_max)
{
    DWORD addr = 0x00010000UL;
    DWORD total = 0;
    DWORD max_run = 0;
    MEMORY_BASIC_INFORMATION mbi;

    while (addr < 0x02000000UL) {
        DWORD step;
        if (VirtualQuery((LPCVOID) addr, &mbi, sizeof(mbi)) == 0 ||
                mbi.RegionSize == 0) {
            step = 0x10000UL;
        } else {
            if (mbi.State == MEM_FREE) {
                total += (DWORD) mbi.RegionSize;
                if ((DWORD) mbi.RegionSize > max_run) {
                    max_run = (DWORD) mbi.RegionSize;
                }
            }
            step = (DWORD) mbi.RegionSize;
        }
        if (step > 0x02000000UL - addr) {
            break;
        }
        addr += step;
    }
    if (out_total != NULL) *out_total = total;
    if (out_max != NULL) *out_max = max_run;
}

static int t1395_create_dc32(int w, int h, HDC *out_dc, HBITMAP *out_bmp,
        HBITMAP *out_old, unsigned char **out_bits)
{
    BITMAPINFO bi;
    HDC dc;
    HBITMAP bmp;
    void *bits = NULL;

    dc = CreateCompatibleDC(NULL);
    if (dc == NULL) {
        return 0;
    }
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bmp == NULL || bits == NULL) {
        if (bmp != NULL) DeleteObject(bmp);
        DeleteDC(dc);
        return 0;
    }
    *out_old = (HBITMAP) SelectObject(dc, bmp);
    *out_dc = dc;
    *out_bmp = bmp;
    *out_bits = (unsigned char *) bits;
    return 1;
}

BOOL test1395_image_arena_contract(void)
{
    static const char BIG_SVG[] =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 1080 1000\">"
        "<rect x=\"0\" y=\"0\" width=\"1080\" height=\"1000\" fill=\"#cc3322\"/>"
        "</svg>";
    const int bmp_w = 512;
    const int bmp_h = 256;
    const int bmp_bytes = 512 * 256 * 4; /* 512 KiB */
    unsigned char *pixels = NULL;
    PIMAGE_BITMAP bmp = NULL;
    PIMAGE_SVG svg = NULL;
    HDC dc = NULL;
    HBITMAP dib = NULL;
    HBITMAP old_dib = NULL;
    unsigned char *dib_bits = NULL;
    DWORD commit_base;
    DWORD commit_bmp;
    DWORD commit_after_bmp;
    DWORD commit_after_svg;
    DWORD commit_final;
    int i;
    int ok = 0;

    g_t1395_err[0] = '\0';
    g_t1395_summary[0] = '\0';
    pixels = (unsigned char *) malloc((size_t) bmp_bytes);
    if (pixels == NULL) {
        t1395_fail("malloc 512KiB pixels failed");
        goto done;
    }
    for (i = 0; i < bmp_w * bmp_h; i++) {
        pixels[i * 4 + 0] = 0x22;
        pixels[i * 4 + 1] = 0x88;
        pixels[i * 4 + 2] = 0xDD;
        pixels[i * 4 + 3] = 0xFF;
    }
    if (!t1395_create_dc32(16, 16, &dc, &dib, &old_dib, &dib_bits)) {
        t1395_fail("create 16x16 32bpp DC failed");
        goto done;
    }

    /* Phase 1: 512 KiB BGRA32 bitmap commits in 0x42000000+ & decommits on free */
    commit_base = t1395_large_commit_bytes();
    if (PImage_CreateBitmapFromPixels(pixels, bmp_bytes, bmp_w, bmp_h, 0,
            PIMAGE_PIXEL_BGRA32, &bmp) != PIMAGE_OK || bmp == NULL) {
        t1395_fail("phase1 PImage_CreateBitmapFromPixels failed");
        goto done;
    }
    commit_bmp = t1395_large_commit_bytes();
    if (commit_bmp < commit_base + (512UL * 1024UL)) {
        t1395_fail("phase1 512KiB bitmap not committed in 0x42000000+");
        goto done;
    }
    memset(dib_bits, 0, 16 * 16 * 4);
    if (PImage_DrawBitmap(bmp, dc, 0, 0, 16, 16) != PIMAGE_OK ||
            dib_bits[(8 * 16 + 8) * 4 + 2] < 0xC0) {
        t1395_fail("phase1 PImage_DrawBitmap pixel check failed");
        goto done;
    }
    PImage_FreeBitmap(bmp);
    bmp = NULL;
    commit_after_bmp = t1395_large_commit_bytes();
    if (commit_after_bmp > commit_base) {
        t1395_fail("phase1 PImage_FreeBitmap did not MEM_DECOMMIT 0x42000000+");
        goto done;
    }

    /* Phase 2: >1M-pixel SVG rasterization (1080x1000 = 1.08M px, 4.32 MiB RGBA) */
    if (PImage_CreateSvgFromMemory(BIG_SVG, (int) sizeof(BIG_SVG) - 1,
            1080, 1000, &svg) != PIMAGE_OK || svg == NULL) {
        t1395_fail("phase2 PImage_CreateSvgFromMemory failed");
        goto done;
    }
    memset(dib_bits, 0, 16 * 16 * 4);
    {
        int draw_rc = PImage_DrawSvg(svg, dc, 0, 0, 1080, 1000);
        DWORD gle = GetLastError();
        unsigned char px_r = dib_bits[(4 * 16 + 4) * 4 + 2];
        if (draw_rc != PIMAGE_OK || px_r < 0xB0) {
            MEMORYSTATUS ms;
            DWORD s0_tot = 0, s0_max = 0;
            ms.dwLength = sizeof(ms);
            GlobalMemoryStatus(&ms);
            t1395_slot0_free(&s0_tot, &s0_max);
            _snprintf(g_t1395_err, sizeof(g_t1395_err) - 1,
                    "phase2 1080x1000 SVG failed rc=%d gle=%lu px_r=%u "
                    "phys=%luK/%luK slot0_free=%luK(max=%luK)",
                    draw_rc, (unsigned long) gle, (unsigned int) px_r,
                    (unsigned long) (ms.dwAvailPhys / 1024UL),
                    (unsigned long) (ms.dwTotalPhys / 1024UL),
                    (unsigned long) (s0_tot / 1024UL),
                    (unsigned long) (s0_max / 1024UL));
            g_t1395_err[sizeof(g_t1395_err) - 1] = '\0';
            goto done;
        }
    }
    PImage_FreeSvg(svg);
    svg = NULL;
    commit_after_svg = t1395_large_commit_bytes();
    if (commit_after_svg > commit_base) {
        t1395_fail("phase2 >1M px SVG leaked 0x42000000+ pages");
        goto done;
    }

    /* Phase 3: 8x large-bitmap churn -> zero leak */
    for (i = 0; i < 8; i++) {
        if (PImage_CreateBitmapFromPixels(pixels, bmp_bytes, bmp_w, bmp_h, 0,
                PIMAGE_PIXEL_BGRA32, &bmp) != PIMAGE_OK || bmp == NULL) {
            t1395_fail("phase3 churn create failed");
            goto done;
        }
        PImage_FreeBitmap(bmp);
        bmp = NULL;
    }
    commit_final = t1395_large_commit_bytes();
    if (commit_final > commit_base) {
        t1395_fail("phase3 8x churn leaked 0x42000000+ committed bytes");
        goto done;
    }

    _snprintf(g_t1395_summary, sizeof(g_t1395_summary) - 1,
            "Image 0x42000000+ pool OK (512K bmp=+%luK->0K, 1080x1000 SVG OK, 8x churn zero-leak)",
            (unsigned long) ((commit_bmp - commit_base) / 1024UL));
    g_t1395_summary[sizeof(g_t1395_summary) - 1] = '\0';
    ok = 1;

done:
    if (bmp != NULL) PImage_FreeBitmap(bmp);
    if (svg != NULL) PImage_FreeSvg(svg);
    if (dc != NULL) {
        if (old_dib != NULL) SelectObject(dc, old_dib);
        if (dib != NULL) DeleteObject(dib);
        DeleteDC(dc);
    }
    free(pixels);
    return ok ? TRUE : FALSE;
}
