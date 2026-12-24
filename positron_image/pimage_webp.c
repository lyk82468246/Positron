/*
 * pimage_webp.c - bounded WebP decoder adapter backed by pinned libwebp 1.4.0.
 */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "src/webp/decode.h"

#include "pimage_arena.h"
#include "pimage_webp.h"
#include "positron_image.h"

#define PIMAGE_WEBP_MAX_DIM 4096
#ifdef _WIN32_WCE
#define PIMAGE_WEBP_MAX_PIXELS 2097152UL /* 8 MiB BGRA ceiling matching pool */
#else
#define PIMAGE_WEBP_MAX_PIXELS 8388608UL /* 32 MiB BGRA ceiling */
#endif

static unsigned long pimage_webp_le32(const unsigned char *p)
{
    return (unsigned long) p[0] |
           ((unsigned long) p[1] << 8) |
           ((unsigned long) p[2] << 16) |
           ((unsigned long) p[3] << 24);
}

static void pimage_webp_put_le32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char) (v & 0xffUL);
    p[1] = (unsigned char) ((v >> 8) & 0xffUL);
    p[2] = (unsigned char) ((v >> 16) & 0xffUL);
    p[3] = (unsigned char) ((v >> 24) & 0xffUL);
}

static void pimage_webp_put_le24(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char) (v & 0xffUL);
    p[1] = (unsigned char) ((v >> 8) & 0xffUL);
    p[2] = (unsigned char) ((v >> 16) & 0xffUL);
}

int pimage_webp_is_webp(const unsigned char *data, size_t len)
{
    if (data == NULL || len < 12U) {
        return 0;
    }
    return memcmp(data, "RIFF", 4U) == 0 &&
           memcmp(data + 8U, "WEBP", 4U) == 0;
}

/* Extract the first ANMF frame payload of an animated WebP into a standalone
 * single-frame RIFF/WEBP container so WebPDecodeBGRAInto can decode it without
 * requiring libwebpdemux. Returns newly allocated buffer (caller frees with
 * pimage_large_free) or NULL on failure. */
static unsigned char *pimage_webp_extract_first_frame(
        const unsigned char *data, size_t len, size_t *out_len)
{
    size_t pos = 12U;

    if (out_len != NULL) {
        *out_len = 0U;
    }
    while (pos + 8U <= len) {
        const unsigned char *hdr = data + pos;
        unsigned long chunk_size = pimage_webp_le32(hdr + 4U);
        size_t padded;
        if (chunk_size > len - (pos + 8U)) {
            break;
        }
        padded = (size_t) chunk_size + ((size_t) chunk_size & 1U);
        if (memcmp(hdr, "ANMF", 4U) == 0 && chunk_size > 24UL) {
            const unsigned char *anmf = hdr + 8U;
            unsigned long fw = ((unsigned long) anmf[6] |
                    ((unsigned long) anmf[7] << 8) |
                    ((unsigned long) anmf[8] << 16)) + 1UL;
            unsigned long fh = ((unsigned long) anmf[9] |
                    ((unsigned long) anmf[10] << 8) |
                    ((unsigned long) anmf[11] << 16)) + 1UL;
            const unsigned char *sub = anmf + 16U;
            size_t sub_len = (size_t) chunk_size - 16U;
            int has_alpha = 0;
            size_t sp = 0U;
            size_t total;
            unsigned char *buf;

            if (fw == 0UL || fh == 0UL || fw > PIMAGE_WEBP_MAX_DIM ||
                    fh > PIMAGE_WEBP_MAX_DIM) {
                return NULL;
            }
            while (sp + 8U <= sub_len) {
                unsigned long sc = pimage_webp_le32(sub + sp + 4U);
                if (sc > sub_len - (sp + 8U)) {
                    break;
                }
                if (memcmp(sub + sp, "ALPH", 4U) == 0) {
                    has_alpha = 1;
                }
                sp += 8U + (size_t) sc + ((size_t) sc & 1U);
            }
            total = 12U + (has_alpha ? 18U : 0U) + sub_len;
            buf = (unsigned char *) pimage_large_alloc(total);
            if (buf == NULL) {
                return NULL;
            }
            memcpy(buf, "RIFF", 4U);
            pimage_webp_put_le32(buf + 4U, (unsigned long) (total - 8U));
            memcpy(buf + 8U, "WEBP", 4U);
            if (has_alpha) {
                memcpy(buf + 12U, "VP8X", 4U);
                pimage_webp_put_le32(buf + 16U, 10UL);
                buf[20U] = 0x10U; /* Alpha flag */
                buf[21U] = 0U;
                buf[22U] = 0U;
                buf[23U] = 0U;
                pimage_webp_put_le24(buf + 24U, fw - 1UL);
                pimage_webp_put_le24(buf + 27U, fh - 1UL);
                memcpy(buf + 30U, sub, sub_len);
            } else {
                memcpy(buf + 12U, sub, sub_len);
            }
            if (out_len != NULL) {
                *out_len = total;
            }
            return buf;
        }
        if (padded > len - (pos + 8U)) {
            break;
        }
        pos += 8U + padded;
    }
    return NULL;
}

int pimage_webp_decode_bgra(const unsigned char *data, size_t len,
        unsigned char **out_bgra, int *out_width, int *out_height)
{
    WebPBitstreamFeatures features;
    VP8StatusCode status;
    unsigned char *frame_buf = NULL;
    size_t frame_len = 0U;
    const unsigned char *decode_src = data;
    size_t decode_len = len;
    unsigned long pixels;
    size_t stride;
    size_t buf_size;
    unsigned char *bgra;

    if (out_bgra != NULL) { *out_bgra = NULL; }
    if (out_width != NULL) { *out_width = 0; }
    if (out_height != NULL) { *out_height = 0; }
    if (!pimage_webp_is_webp(data, len) || out_bgra == NULL ||
            out_width == NULL || out_height == NULL) {
        return PIMAGE_ERROR_ARGUMENT;
    }

    status = WebPGetFeatures(data, len, &features);
    if (status != VP8_STATUS_OK) {
        return PIMAGE_ERROR_PLATFORM;
    }
    if (features.has_animation) {
        frame_buf = pimage_webp_extract_first_frame(data, len, &frame_len);
        if (frame_buf == NULL || frame_len < 12U) {
            pimage_large_free(frame_buf);
            return PIMAGE_ERROR_PLATFORM;
        }
        status = WebPGetFeatures(frame_buf, frame_len, &features);
        if (status != VP8_STATUS_OK) {
            pimage_large_free(frame_buf);
            return PIMAGE_ERROR_PLATFORM;
        }
        decode_src = frame_buf;
        decode_len = frame_len;
    }

    if (features.width <= 0 || features.height <= 0 ||
            features.width > PIMAGE_WEBP_MAX_DIM ||
            features.height > PIMAGE_WEBP_MAX_DIM) {
        pimage_large_free(frame_buf);
        return PIMAGE_ERROR_PLATFORM;
    }
    pixels = (unsigned long) features.width * (unsigned long) features.height;
    if (pixels == 0UL || pixels > PIMAGE_WEBP_MAX_PIXELS) {
        pimage_large_free(frame_buf);
        return PIMAGE_ERROR_MEMORY;
    }
    stride = (size_t) features.width * 4U;
    buf_size = stride * (size_t) features.height;
    bgra = (unsigned char *) pimage_large_alloc(buf_size);
    if (bgra == NULL) {
        pimage_large_free(frame_buf);
        return PIMAGE_ERROR_MEMORY;
    }

    if (WebPDecodeBGRAInto(decode_src, decode_len, bgra, buf_size,
            (int) stride) == NULL) {
        pimage_large_free(bgra);
        pimage_large_free(frame_buf);
        return PIMAGE_ERROR_PLATFORM;
    }

    pimage_large_free(frame_buf);
    *out_bgra = bgra;
    *out_width = features.width;
    *out_height = features.height;
    return PIMAGE_OK;
}
