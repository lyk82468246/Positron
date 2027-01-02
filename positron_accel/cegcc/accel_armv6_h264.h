/* Shared ARM11 integer-only H.264 DSP. Pixel accesses are always bytes;
 * coefficient accesses require only the short alignment of the ABI.
 * Arithmetic and scan dispatch match FFmpeg 3.4.14's 8-bit templates. */
#ifndef POSITRON_ACCEL_ARMV6_H264_H
#define POSITRON_ACCEL_ARMV6_H264_H

static __inline__ unsigned char pacc_v6_h264_clip(int value)
{
    unsigned int out;
    __asm__("usat %0, #8, %1" : "=r"(out) : "r"(value));
    return (unsigned char) out;
}

static void pacc_v6_h264_idct_dc_add(unsigned char *dst, short *block, int stride)
{
    int dc = (block[0] + 32) >> 6;
    int r, c;
    block[0] = 0;
    for (r = 0; r < 4; ++r) {
        for (c = 0; c < 4; ++c) dst[c] = pacc_v6_h264_clip(dst[c] + dc);
        dst += stride;
    }
}

static void pacc_v6_h264_idct_add(unsigned char *dst, short *block, int stride)
{
    int i;
    block[0] = (short) (block[0] + 32);
    for (i = 0; i < 4; ++i) {
        int z0 = block[i] + block[i + 8];
        int z1 = block[i] - block[i + 8];
        int z2 = (block[i + 4] >> 1) - block[i + 12];
        int z3 = block[i + 4] + (block[i + 12] >> 1);
        /* The first pass wraps to signed 16 bits, not saturates. */
        block[i] = (short) (z0 + z3);
        block[i + 4] = (short) (z1 + z2);
        block[i + 8] = (short) (z1 - z2);
        block[i + 12] = (short) (z0 - z3);
    }
    for (i = 0; i < 4; ++i) {
        int z0 = block[4 * i] + block[4 * i + 2];
        int z1 = block[4 * i] - block[4 * i + 2];
        int z2 = (block[4 * i + 1] >> 1) - block[4 * i + 3];
        int z3 = block[4 * i + 1] + (block[4 * i + 3] >> 1);
        dst[i] = pacc_v6_h264_clip(dst[i] + ((z0 + z3) >> 6));
        dst[i + stride] = pacc_v6_h264_clip(dst[i + stride] + ((z1 + z2) >> 6));
        dst[i + 2 * stride] = pacc_v6_h264_clip(dst[i + 2 * stride] + ((z1 - z2) >> 6));
        dst[i + 3 * stride] = pacc_v6_h264_clip(dst[i + 3 * stride] + ((z0 - z3) >> 6));
    }
    for (i = 0; i < 16; ++i) block[i] = 0;
}

static const unsigned char pacc_v6_h264_scan8[48] = {
    12, 13, 20, 21, 14, 15, 22, 23, 28, 29, 36, 37, 30, 31, 38, 39,
    52, 53, 60, 61, 54, 55, 62, 63, 68, 69, 76, 77, 70, 71, 78, 79,
    92, 93, 100, 101, 94, 95, 102, 103, 108, 109, 116, 117, 110, 111, 118, 119
};

static void pacc_v6_h264_idct_add16(unsigned char *dst, const int *block_offset,
        short *block, int stride, const unsigned char *nnzc)
{
    int i;
    for (i = 0; i < 16; ++i) {
        int nnz = nnzc[pacc_v6_h264_scan8[i]];
        if (nnz) {
            if (nnz == 1 && block[i * 16] != 0)
                pacc_v6_h264_idct_dc_add(dst + block_offset[i], block + i * 16, stride);
            else
                pacc_v6_h264_idct_add(dst + block_offset[i], block + i * 16, stride);
        }
    }
}

static void pacc_v6_h264_idct_add16intra(unsigned char *dst, const int *block_offset,
        short *block, int stride, const unsigned char *nnzc)
{
    int i;
    for (i = 0; i < 16; ++i) {
        if (nnzc[pacc_v6_h264_scan8[i]])
            pacc_v6_h264_idct_add(dst + block_offset[i], block + i * 16, stride);
        else if (block[i * 16] != 0)
            pacc_v6_h264_idct_dc_add(dst + block_offset[i], block + i * 16, stride);
    }
}

static void pacc_v6_h264_idct_add8(unsigned char **dest, const int *block_offset,
        short *block, int stride, const unsigned char *nnzc)
{
    int i, j;
    for (j = 1; j < 3; ++j) {
        for (i = j * 16; i < j * 16 + 4; ++i) {
            if (nnzc[pacc_v6_h264_scan8[i]])
                pacc_v6_h264_idct_add(dest[j - 1] + block_offset[i], block + i * 16, stride);
            else if (block[i * 16] != 0)
                pacc_v6_h264_idct_dc_add(dest[j - 1] + block_offset[i], block + i * 16, stride);
        }
    }
}

/* Pack two byte samples into signed-positive halfwords without word loads.
 * CeGCC compiles with -mno-unaligned-access so plain byte loads are always
 * strict-alignment safe and allow adjacent-byte register reuse across pixels. */
static __inline__ unsigned int pacc_v6_h264_pair(const unsigned char *src,
        ptrdiff_t step)
{
    return (unsigned int) src[0] | ((unsigned int) src[step] << 16);
}

static __inline__ int pacc_v6_h264_dot(unsigned int pair, int a, int b, int acc)
{
    int out;
    __asm__("smlabb %0, %1, %2, %3" : "=r"(out) : "r"(pair), "r"(a), "r"(acc));
    __asm__("smlatb %0, %1, %2, %3" : "=r"(out) : "r"(pair), "r"(b), "r"(out));
    return out;
}

static __inline__ unsigned int pacc_v6_h264_avg4(unsigned int a, unsigned int b)
{
    unsigned int out;
    unsigned int round = (a ^ b) & 0x01010101U;
    __asm__("uhadd8 %0, %1, %2" : "=r"(out) : "r"(a), "r"(b));
    __asm__("uadd8 %0, %1, %2" : "=r"(out) : "r"(out), "r"(round));
    return out;
}

static void pacc_v6_h264_chroma(unsigned char *dst, unsigned char *src,
        ptrdiff_t stride, int h, int x, int y, int width, int avg)
{
    int a = (8 - x) * (8 - y);
    int b = x * (8 - y);
    int c = (8 - x) * y;
    int d = x * y;
    int r, col, k;
    for (r = 0; r < h; ++r) {
        for (col = 0; col < width; col += 4) {
            unsigned int pred = 0U;
            volatile unsigned char *out = dst + col;
            if (x == 0 && y == 0) {
                const volatile unsigned char *s = src + col;
                for (k = 0; k < 4; ++k) pred |= (unsigned int) s[k] << (8 * k);
            } else if (y == 0) {
                for (k = 0; k < 4; ++k) {
                    int v = pacc_v6_h264_dot(pacc_v6_h264_pair(src + col + k, 1), a, b, 32);
                    pred |= (unsigned int) (v >> 6) << (8 * k);
                }
            } else if (x == 0) {
                for (k = 0; k < 4; ++k) {
                    int v = pacc_v6_h264_dot(pacc_v6_h264_pair(src + col + k, stride), a, c, 32);
                    pred |= (unsigned int) (v >> 6) << (8 * k);
                }
            } else {
                for (k = 0; k < 4; ++k) {
                    int v = pacc_v6_h264_dot(pacc_v6_h264_pair(src + col + k, 1), a, b, 32);
                    v = pacc_v6_h264_dot(pacc_v6_h264_pair(src + col + k + stride, 1), c, d, v);
                    pred |= (unsigned int) (v >> 6) << (8 * k);
                }
            }
            if (avg) {
                unsigned int old = 0U;
                for (k = 0; k < 4; ++k) old |= (unsigned int) out[k] << (8 * k);
                pred = pacc_v6_h264_avg4(old, pred);
            }
            for (k = 0; k < 4; ++k) out[k] = (unsigned char) (pred >> (8 * k));
        }
        dst += stride;
        src += stride;
    }
}

#define PACC_V6_CHROMA(name, width, avg) \
static void pacc_v6_##name(unsigned char *dst, unsigned char *src, \
        ptrdiff_t stride, int h, int x, int y) \
{ \
    pacc_v6_h264_chroma(dst, src, stride, h, x, y, width, avg); \
}
PACC_V6_CHROMA(put_h264_chroma_mc8, 8, 0)
PACC_V6_CHROMA(avg_h264_chroma_mc8, 8, 1)
PACC_V6_CHROMA(put_h264_chroma_mc4, 4, 0)
PACC_V6_CHROMA(avg_h264_chroma_mc4, 4, 1)
#undef PACC_V6_CHROMA

#endif /* POSITRON_ACCEL_ARMV6_H264_H */
