/*
 * pimage_win32.cpp - Win32 desktop GDI+ bitmap backend for positron_image.
 *
 * Compiled only when !_WIN32_WCE; provides the exact same C ABI as pimage_wm.cpp
 * using Windows GDI+ so host Win32 builds decode, draw, and encode PNG/JPEG/BMP/GIF.
 */
#ifndef _WIN32_WCE

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "positron_image.h"
#include "pimage_arena.h"
#include "pimage_webp.h"

typedef struct pimage_win32_bitmap {
    Gdiplus::Bitmap *bmp;
    HGLOBAL hglobal;
    IStream *stream;
    int width;
    int height;
    DWORD owner_thread;
} pimage_win32_bitmap;

static ULONG_PTR g_gdip_token = 0;
static LONG g_gdip_init_lock = 0;
static int g_gdip_ready = 0;
static HRESULT g_w32_last_hr = S_OK;
static int g_w32_last_stage = PIMAGE_BITMAP_STAGE_NONE;

static void w32_set_error(int stage, HRESULT hr)
{
    g_w32_last_stage = stage;
    g_w32_last_hr = hr;
}

static int w32_ensure_gdip(void)
{
    Gdiplus::GdiplusStartupInput input;
    if (g_gdip_ready) {
        return 1;
    }
    while (InterlockedExchange(&g_gdip_init_lock, 1) != 0) {
        Sleep(0);
    }
    if (!g_gdip_ready) {
        if (Gdiplus::GdiplusStartup(&g_gdip_token, &input, NULL) == Gdiplus::Ok) {
            g_gdip_ready = 1;
        }
    }
    InterlockedExchange(&g_gdip_init_lock, 0);
    return g_gdip_ready;
}

static int w32_check_thread(const pimage_win32_bitmap *b)
{
    if (b == NULL || b->bmp == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    if (b->owner_thread != GetCurrentThreadId()) {
        w32_set_error(PIMAGE_BITMAP_STAGE_THREAD, RPC_E_WRONG_THREAD);
        return PIMAGE_ERROR_THREAD;
    }
    return PIMAGE_OK;
}

extern "C" PIMAGE_API int PImage_CreateBitmapFromMemory(const char *data,
        int len, PIMAGE_BITMAP *out_bitmap)
{
    pimage_win32_bitmap *b;
    HGLOBAL hmem;
    void *dst;
    IStream *stm;
    Gdiplus::Bitmap *bmp;

    if (data == NULL || len <= 0 || out_bitmap == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    *out_bitmap = NULL;
    if (pimage_webp_is_webp((const unsigned char *) data, (size_t) len)) {
        unsigned char *bgra = NULL;
        int w = 0;
        int h = 0;
        int rc = pimage_webp_decode_bgra((const unsigned char *) data,
                (size_t) len, &bgra, &w, &h);
        if (rc != PIMAGE_OK || bgra == NULL || w <= 0 || h <= 0) {
            pimage_large_free(bgra);
            w32_set_error(PIMAGE_BITMAP_STAGE_CREATE, E_FAIL);
            return rc != PIMAGE_OK ? rc : PIMAGE_ERROR_PLATFORM;
        }
        rc = PImage_CreateBitmapFromPixels(bgra, w * h * 4, w, h, w * 4,
                PIMAGE_PIXEL_BGRA32, out_bitmap);
        pimage_large_free(bgra);
        return rc;
    }
    if (!w32_ensure_gdip()) {
        w32_set_error(PIMAGE_BITMAP_STAGE_FACTORY, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    hmem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T) len);
    if (hmem == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    dst = GlobalLock(hmem);
    if (dst == NULL) {
        GlobalFree(hmem);
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    memcpy(dst, data, (size_t) len);
    GlobalUnlock(hmem);
    stm = NULL;
    if (FAILED(CreateStreamOnHGlobal(hmem, FALSE, &stm)) || stm == NULL) {
        GlobalFree(hmem);
        w32_set_error(PIMAGE_BITMAP_STAGE_CREATE, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    bmp = Gdiplus::Bitmap::FromStream(stm, FALSE);
    if (bmp == NULL || bmp->GetLastStatus() != Gdiplus::Ok ||
            bmp->GetWidth() == 0 || bmp->GetHeight() == 0) {
        delete bmp;
        stm->Release();
        GlobalFree(hmem);
        w32_set_error(PIMAGE_BITMAP_STAGE_CREATE, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    b = (pimage_win32_bitmap *) calloc(1, sizeof(*b));
    if (b == NULL) {
        delete bmp;
        stm->Release();
        GlobalFree(hmem);
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    b->bmp = bmp;
    b->hglobal = hmem;
    b->stream = stm;
    b->width = (int) bmp->GetWidth();
    b->height = (int) bmp->GetHeight();
    b->owner_thread = GetCurrentThreadId();
    *out_bitmap = (PIMAGE_BITMAP) b;
    w32_set_error(PIMAGE_BITMAP_STAGE_NONE, S_OK);
    return PIMAGE_OK;
}

extern "C" PIMAGE_API int PImage_CreateBitmapFromPixels(
        const unsigned char *pixels, int pixels_len, int width, int height,
        int stride, int format, PIMAGE_BITMAP *out_bitmap)
{
    int bpp;
    int row_bytes;
    int src_stride;
    int y;
    Gdiplus::PixelFormat gfmt;
    Gdiplus::Bitmap *bmp;
    Gdiplus::BitmapData bd;
    Gdiplus::Rect rect;
    pimage_win32_bitmap *b;

    if (pixels == NULL || pixels_len <= 0 || width <= 0 || height <= 0 ||
            out_bitmap == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    *out_bitmap = NULL;
    if (format == PIMAGE_PIXEL_BGR24) {
        bpp = 3;
        gfmt = PixelFormat24bppRGB;
    } else if (format == PIMAGE_PIXEL_BGRA32) {
        bpp = 4;
        gfmt = PixelFormat32bppARGB;
    } else {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    if (width > INT_MAX / bpp) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    row_bytes = width * bpp;
    src_stride = (stride == 0) ? row_bytes : stride;
    if (src_stride < row_bytes || height > INT_MAX / src_stride ||
            pixels_len < (height - 1) * src_stride + row_bytes) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    if (!w32_ensure_gdip()) {
        w32_set_error(PIMAGE_BITMAP_STAGE_FACTORY, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    bmp = new Gdiplus::Bitmap(width, height, gfmt);
    if (bmp == NULL || bmp->GetLastStatus() != Gdiplus::Ok) {
        delete bmp;
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    rect = Gdiplus::Rect(0, 0, width, height);
    if (bmp->LockBits(&rect, Gdiplus::ImageLockModeWrite, gfmt, &bd) != Gdiplus::Ok) {
        delete bmp;
        w32_set_error(PIMAGE_BITMAP_STAGE_CREATE, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    for (y = 0; y < height; ++y) {
        memcpy((unsigned char *) bd.Scan0 + y * bd.Stride,
                pixels + y * src_stride, (size_t) row_bytes);
    }
    bmp->UnlockBits(&bd);
    b = (pimage_win32_bitmap *) calloc(1, sizeof(*b));
    if (b == NULL) {
        delete bmp;
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    b->bmp = bmp;
    b->width = width;
    b->height = height;
    b->owner_thread = GetCurrentThreadId();
    *out_bitmap = (PIMAGE_BITMAP) b;
    w32_set_error(PIMAGE_BITMAP_STAGE_NONE, S_OK);
    return PIMAGE_OK;
}

extern "C" PIMAGE_API int PImage_BitmapGetInfo(PIMAGE_BITMAP handle,
        int *out_w, int *out_h)
{
    pimage_win32_bitmap *b = (pimage_win32_bitmap *) handle;
    int rc = w32_check_thread(b);
    if (rc != PIMAGE_OK) {
        return rc;
    }
    if (out_w != NULL) {
        *out_w = b->width;
    }
    if (out_h != NULL) {
        *out_h = b->height;
    }
    return PIMAGE_OK;
}

extern "C" PIMAGE_API int PImage_DrawBitmap(PIMAGE_BITMAP handle, HDC hdc,
        int x, int y, int width, int height)
{
    pimage_win32_bitmap *b = (pimage_win32_bitmap *) handle;
    int rc = w32_check_thread(b);
    int dw, dh;
    if (rc != PIMAGE_OK) {
        return rc;
    }
    if (hdc == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    dw = (width > 0) ? width : b->width;
    dh = (height > 0) ? height : b->height;
    Gdiplus::Graphics g(hdc);
    if (g.DrawImage(b->bmp, x, y, dw, dh) != Gdiplus::Ok) {
        w32_set_error(PIMAGE_BITMAP_STAGE_DRAW, E_FAIL);
        return PIMAGE_ERROR_DRAW;
    }
    w32_set_error(PIMAGE_BITMAP_STAGE_NONE, S_OK);
    return PIMAGE_OK;
}

extern "C" PIMAGE_API void PImage_FreeBitmap(PIMAGE_BITMAP handle)
{
    pimage_win32_bitmap *b = (pimage_win32_bitmap *) handle;
    if (b == NULL) {
        return;
    }
    delete b->bmp;
    if (b->stream != NULL) {
        b->stream->Release();
    }
    if (b->hglobal != NULL) {
        GlobalFree(b->hglobal);
    }
    free(b);
}

static int w32_find_encoder(const WCHAR *mime, CLSID *out_clsid)
{
    UINT num = 0, size = 0, i;
    Gdiplus::ImageCodecInfo *info;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) {
        return 0;
    }
    info = (Gdiplus::ImageCodecInfo *) malloc(size);
    if (info == NULL) {
        return 0;
    }
    if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) {
        free(info);
        return 0;
    }
    for (i = 0; i < num; ++i) {
        if (info[i].MimeType != NULL && wcscmp(info[i].MimeType, mime) == 0) {
            *out_clsid = info[i].Clsid;
            free(info);
            return 1;
        }
    }
    free(info);
    return 0;
}

extern "C" PIMAGE_API int PImage_EncodeBitmapEx(PIMAGE_BITMAP handle,
        int format, int quality, unsigned char **out_data, int *out_len)
{
    pimage_win32_bitmap *b = (pimage_win32_bitmap *) handle;
    const WCHAR *mime;
    CLSID clsid;
    IStream *stm;
    HGLOBAL hmem;
    STATSTG st;
    ULONG qval;
    Gdiplus::EncoderParameters ep;
    Gdiplus::EncoderParameters *pep = NULL;
    void *src;
    unsigned char *copy;
    int rc = w32_check_thread(b);
    if (rc != PIMAGE_OK) {
        return rc;
    }
    if (out_data == NULL || out_len == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    *out_data = NULL;
    *out_len = 0;
    if (format == PIMAGE_ENCODE_PNG) {
        mime = L"image/png";
    } else if (format == PIMAGE_ENCODE_JPEG) {
        mime = L"image/jpeg";
    } else if (format == PIMAGE_ENCODE_BMP) {
        mime = L"image/bmp";
    } else if (format == PIMAGE_ENCODE_GIF) {
        mime = L"image/gif";
    } else {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    if (format != PIMAGE_ENCODE_JPEG && quality != -1) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    if (format == PIMAGE_ENCODE_JPEG && (quality < -1 || quality > 100)) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ARGUMENT, E_INVALIDARG);
        return PIMAGE_ERROR_ARGUMENT;
    }
    if (!w32_find_encoder(mime, &clsid)) {
        w32_set_error(PIMAGE_BITMAP_STAGE_ENCODER, E_NOTIMPL);
        return PIMAGE_ERROR_UNSUPPORTED;
    }
    if (format == PIMAGE_ENCODE_JPEG && quality >= 0) {
        qval = (ULONG) quality;
        ep.Count = 1;
        ep.Parameter[0].Guid = Gdiplus::EncoderQuality;
        ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
        ep.Parameter[0].NumberOfValues = 1;
        ep.Parameter[0].Value = &qval;
        pep = &ep;
    }
    stm = NULL;
    if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &stm)) || stm == NULL) {
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    if (b->bmp->Save(stm, &clsid, pep) != Gdiplus::Ok) {
        stm->Release();
        w32_set_error(PIMAGE_BITMAP_STAGE_ENCODER, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    memset(&st, 0, sizeof(st));
    if (FAILED(stm->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0 ||
            st.cbSize.QuadPart > (ULONGLONG) INT_MAX ||
            FAILED(GetHGlobalFromStream(stm, &hmem))) {
        stm->Release();
        w32_set_error(PIMAGE_BITMAP_STAGE_ENCODER, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    copy = (unsigned char *) malloc((size_t) st.cbSize.QuadPart);
    if (copy == NULL) {
        stm->Release();
        w32_set_error(PIMAGE_BITMAP_STAGE_MEMORY, E_OUTOFMEMORY);
        return PIMAGE_ERROR_MEMORY;
    }
    src = GlobalLock(hmem);
    if (src == NULL) {
        free(copy);
        stm->Release();
        w32_set_error(PIMAGE_BITMAP_STAGE_ENCODER, E_FAIL);
        return PIMAGE_ERROR_PLATFORM;
    }
    memcpy(copy, src, (size_t) st.cbSize.QuadPart);
    GlobalUnlock(hmem);
    stm->Release();
    *out_data = copy;
    *out_len = (int) st.cbSize.QuadPart;
    w32_set_error(PIMAGE_BITMAP_STAGE_NONE, S_OK);
    return PIMAGE_OK;
}

extern "C" PIMAGE_API int PImage_EncodeBitmap(PIMAGE_BITMAP handle,
        int format, unsigned char **out_data, int *out_len)
{
    return PImage_EncodeBitmapEx(handle, format, -1, out_data, out_len);
}

extern "C" PIMAGE_API void PImage_FreeBuffer(void *buffer)
{
    free(buffer);
}

extern "C" PIMAGE_API void PImage_BitmapLastError(int *out_stage,
        unsigned long *out_hr)
{
    if (out_stage != NULL) {
        *out_stage = g_w32_last_stage;
    }
    if (out_hr != NULL) {
        *out_hr = (unsigned long) g_w32_last_hr;
    }
}

#endif /* !_WIN32_WCE */
