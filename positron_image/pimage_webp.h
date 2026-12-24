/*
 * pimage_webp.h - bounded WebP decoder bridge for positron_image.
 *
 * Internal to positron_image.dll; supports lossy VP8, lossless VP8L, alpha
 * ALPH, extended VP8X, and first-frame animated WebP (ANMF). Output BGRA32
 * buffers are allocated via pimage_large_alloc() to stay off WinCE Slot 0.
 */

#ifndef POSITRON_IMAGE_PIMAGE_WEBP_H
#define POSITRON_IMAGE_PIMAGE_WEBP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int pimage_webp_is_webp(const unsigned char *data, size_t len);

/* Decode WebP bytes into a newly allocated BGRA32 buffer (stride = width * 4).
 * Caller frees *out_bgra with pimage_large_free(). Returns PIMAGE_OK on
 * success or a PIMAGE_ERROR_* code on failure. */
int pimage_webp_decode_bgra(const unsigned char *data, size_t len,
        unsigned char **out_bgra, int *out_width, int *out_height);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_IMAGE_PIMAGE_WEBP_H */
