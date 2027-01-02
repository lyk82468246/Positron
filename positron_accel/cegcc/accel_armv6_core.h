/*
 * positron_accel/cegcc/accel_armv6_core.h - Shared ARMv6/ARMv7 strict-aligned
 * integer SIMD kernels (UMAAL, SMLAD, UXTB16, UQADD8, USAD8, REV, SSAT, CLZ).
 *
 * Compiled with CeGCC -mno-unaligned-access -mword-relocations -nostdlib.
 * All 32-bit loads/stores are explicitly alignment-checked so CP15 A=1
 * (WM6.1 S3C6410 / MSM7225) never faults.
 */
#ifndef POSITRON_ACCEL_ARMV6_CORE_H
#define POSITRON_ACCEL_ARMV6_CORE_H

#include "../../compat/positron_accel_abi.h"
#include "../common/accel_kernels_c.h"

static __inline__ unsigned int pacc_v6_rev(unsigned int x)
{
    unsigned int out;
    __asm__("rev %0, %1" : "=r"(out) : "r"(x));
    return out;
}

static __inline__ unsigned int pacc_v6_uxtb16(unsigned int x)
{
    unsigned int out;
    __asm__("uxtb16 %0, %1" : "=r"(out) : "r"(x));
    return out;
}

static __inline__ unsigned int pacc_v6_smlad(unsigned int a, unsigned int b,
        unsigned int acc)
{
    unsigned int out;
    __asm__("smlad %0, %1, %2, %3" : "=r"(out) : "r"(a), "r"(b), "r"(acc));
    return out;
}

static __inline__ unsigned int pacc_v6_uqadd8(unsigned int a, unsigned int b)
{
    unsigned int out;
    __asm__("uqadd8 %0, %1, %2" : "=r"(out) : "r"(a), "r"(b));
    return out;
}

static __inline__ unsigned int pacc_v6_usad8(unsigned int a, unsigned int b)
{
    unsigned int out;
    __asm__("usad8 %0, %1, %2" : "=r"(out) : "r"(a), "r"(b));
    return out;
}

static __inline__ int pacc_v6_ssat16(int x)
{
    int out;
    __asm__("ssat %0, #16, %1" : "=r"(out) : "r"(x));
    return out;
}

static __inline__ unsigned int pacc_v6_usat8_asr8(int x)
{
    unsigned int out;
    __asm__("usat %0, #8, %1, asr #8" : "=r"(out) : "r"(x));
    return out;
}

static __inline__ unsigned int pacc_v6_clz(unsigned int x)
{
    unsigned int out;
    __asm__("clz %0, %1" : "=r"(out) : "r"(x));
    return out;
}

static __inline__ void pacc_v6_umaal(unsigned int *lo, unsigned int *carry,
        unsigned int s, unsigned int b)
{
    unsigned int r_lo = *lo;
    unsigned int r_hi = *carry;
    __asm__ __volatile__(
        "umaal %0, %1, %2, %3"
        : "+&r"(r_lo), "+&r"(r_hi)
        : "r"(s), "r"(b)
    );
    *lo = r_lo;
    *carry = r_hi;
}

/* ARMv6 ISA self-probe: executes UMAAL, SMLAD, UXTB16, UQADD8, USAD8, REV, SSAT, CLZ.
 * Traps cleanly with EXCEPTION_ILLEGAL_INSTRUCTION on ARMv4I and ARMv5TE. */
static int pacc_v6_isa_probe(void)
{
    unsigned int lo = 0xFFFFFFFFU;
    unsigned int hi = 0x00000001U;
    unsigned int r;

    pacc_v6_umaal(&lo, &hi, 0x10000000U, 0x00000010U);
    /* 0x10000000 * 0x10 = 0x1_00000000; + 0xFFFFFFFF + 1 = 0x2_00000000 */
    if (lo != 0U || hi != 2U) {
        return 0;
    }
    if (pacc_v6_rev(0x12345678U) != 0x78563412U) {
        return 0;
    }
    if (pacc_v6_uxtb16(0xAABBCCDDU) != 0x00BB00DDU) {
        return 0;
    }
    if (pacc_v6_usad8(0x04030201U, 0U) != 10U) {
        return 0;
    }
    r = pacc_v6_smlad(0x00030001U, 0x00020004U, 0U); /* 3*2 + 1*4 = 10 */
    if (r != 10U) {
        return 0;
    }
    if (pacc_v6_uqadd8(0xF0801020U, 0x30902030U) != 0xFFFF3050U) {
        return 0;
    }
    if (pacc_v6_ssat16(50000) != 32767 || pacc_v6_ssat16(-50000) != -32768) {
        return 0;
    }
    if (pacc_v6_usat8_asr8(-500) != 0U || pacc_v6_usat8_asr8(70000) != 255U ||
        pacc_v6_usat8_asr8(128 * 256) != 128U) {
        return 0;
    }
    if (pacc_v6_clz(0x00100000U) != 11U) {
        return 0;
    }
    return 1;
}

/* Domain A1: ARMv6/v7 4-way unrolled UMAAL multiply-accumulate for Mbed TLS */
static void pacc_v6_mpi_mul_hlp(size_t count, const unsigned int *src,
        unsigned int *dst, unsigned int scalar)
{
    unsigned int carry = 0U;
    size_t i = 0U;

    while (i + 4U <= count) {
        unsigned int d0 = dst[i];
        unsigned int d1 = dst[i + 1U];
        unsigned int d2 = dst[i + 2U];
        unsigned int d3 = dst[i + 3U];
        pacc_v6_umaal(&d0, &carry, src[i], scalar);
        dst[i] = d0;
        pacc_v6_umaal(&d1, &carry, src[i + 1U], scalar);
        dst[i + 1U] = d1;
        pacc_v6_umaal(&d2, &carry, src[i + 2U], scalar);
        dst[i + 2U] = d2;
        pacc_v6_umaal(&d3, &carry, src[i + 3U], scalar);
        dst[i + 3U] = d3;
        i += 4U;
    }
    while (i < count) {
        unsigned int di = dst[i];
        pacc_v6_umaal(&di, &carry, src[i], scalar);
        dst[i] = di;
        ++i;
    }
    while (carry != 0U) {
        unsigned int d = dst[i] + carry;
        carry = (d < carry) ? 1U : 0U;
        dst[i] = d;
        ++i;
    }
}

/* Domain A2: ARMv6/v7 SHA-256 with REV aligned word load & unrolled rounds */
static void pacc_v6_sha256_process(unsigned int state[8],
        const unsigned char block[64])
{
    unsigned int w[64];
    unsigned int a, b, c, d, e, f, g, h;
    int i;

    if ((((size_t) block) & 3U) == 0U) {
        const unsigned int *words = (const unsigned int *) (const void *) block;
        for (i = 0; i < 16; ++i) {
            w[i] = pacc_v6_rev(words[i]);
        }
    } else {
        for (i = 0; i < 16; ++i) {
            w[i] = ((unsigned int) block[i * 4] << 24) |
                   ((unsigned int) block[i * 4 + 1] << 16) |
                   ((unsigned int) block[i * 4 + 2] << 8) |
                   ((unsigned int) block[i * 4 + 3]);
        }
    }
    for (i = 16; i < 64; ++i) {
        unsigned int s0 = PACC_ROTR32(w[i - 15], 7) ^
                PACC_ROTR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        unsigned int s1 = PACC_ROTR32(w[i - 2], 17) ^
                PACC_ROTR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (i = 0; i < 64; ++i) {
        unsigned int s1 = PACC_ROTR32(e, 6) ^ PACC_ROTR32(e, 11) ^
                PACC_ROTR32(e, 25);
        unsigned int ch = (e & f) ^ ((~e) & g);
        unsigned int t1 = h + s1 + ch + pacc_sha256_k[i] + w[i];
        unsigned int s0 = PACC_ROTR32(a, 2) ^ PACC_ROTR32(a, 13) ^
                PACC_ROTR32(a, 22);
        unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
        unsigned int t2 = s0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

/* Domain B1: ARMv6/v7 strict-aligned RGBA -> premultiplied BGRA using REV/UXTB16 */
static void pacc_v6_premultiply_rgba_to_bgra(unsigned char *dst_bgra,
        const unsigned char *src_rgba, int pixel_count)
{
    int i;

    if (pixel_count <= 0) {
        return;
    }
    if ((((size_t) src_rgba) & 3U) != 0U || (((size_t) dst_bgra) & 3U) != 0U) {
        pacc_c_premultiply_rgba_to_bgra(dst_bgra, src_rgba, pixel_count);
        return;
    }
    {
        const unsigned int *sp = (const unsigned int *) (const void *) src_rgba;
        unsigned int *dp = (unsigned int *) (void *) dst_bgra;

        for (i = 0; i < pixel_count; ++i) {
            unsigned int px = sp[i];
            unsigned int a = px >> 24;
            if (a == 0U) {
                dp[i] = 0U;
            } else if (a == 255U) {
                /* Swap R (byte 0) and B (byte 2) via REV + ROR #8 in 2 cycles! */
                unsigned int swapped = pacc_v6_rev(px);
                dp[i] = PACC_ROTR32(swapped, 8);
            } else {
                unsigned int rb = pacc_v6_uxtb16(px); /* (B << 16) | R */
                unsigned int tb = (rb >> 16) * a + 128U;
                unsigned int tr = (rb & 0xFFU) * a + 128U;
                unsigned int tg = ((px >> 8) & 0xFFU) * a + 128U;
                tb = (tb + (tb >> 8)) >> 8;
                tg = (tg + (tg >> 8)) >> 8;
                tr = (tr + (tr >> 8)) >> 8;
                dp[i] = (a << 24) | (tr << 16) | (tg << 8) | tb;
            }
        }
    }
}

/* Domain B2: ARMv6/v7 strict-aligned premul BGRA AC_SRC_OVER using UXTB16 + UQADD8 */
static void pacc_v6_blend_premul_bgra_over(unsigned char *dst_bgra,
        const unsigned char *src_bgra, int pixel_count)
{
    int i;

    if (pixel_count <= 0) {
        return;
    }
    if ((((size_t) src_bgra) & 3U) != 0U || (((size_t) dst_bgra) & 3U) != 0U) {
        pacc_c_blend_premul_bgra_over(dst_bgra, src_bgra, pixel_count);
        return;
    }
    {
        const unsigned int *sp = (const unsigned int *) (const void *) src_bgra;
        unsigned int *dp = (unsigned int *) (void *) dst_bgra;

        for (i = 0; i < pixel_count; ++i) {
            unsigned int s = sp[i];
            unsigned int sa = s >> 24;
            if (sa == 0U) {
                continue;
            }
            if (sa == 255U) {
                dp[i] = s;
            } else {
                unsigned int inv = 255U - sa;
                unsigned int d = dp[i];
                unsigned int rb = pacc_v6_uxtb16(d); /* (R << 16) | B */
                unsigned int db = (rb & 0xFFU) * inv + 128U;
                unsigned int dr = (rb >> 16) * inv + 128U;
                unsigned int dg = ((d >> 8) & 0xFFU) * inv + 128U;
                unsigned int scaled;

                db = (db + (db >> 8)) >> 8;
                dg = (dg + (dg >> 8)) >> 8;
                dr = (dr + (dr >> 8)) >> 8;
                scaled = 0xFF000000U | (dr << 16) | (dg << 8) | db;
                /* Hardware 4x8-bit saturating add clamps B, G, R to 255! */
                dp[i] = pacc_v6_uqadd8(s & 0x00FFFFFFU, scaled);
            }
        }
    }
}

/* Domain C2: ARMv6/v7 Adler-32 using USAD8 + UXTB16 + SMLAD (4 bytes/step) */
static unsigned int pacc_v6_adler32_update(unsigned int adler,
        const unsigned char *buf, size_t len)
{
    unsigned int s1;
    unsigned int s2;
    const unsigned int w_even = (2U << 16) | 4U;
    const unsigned int w_odd  = (1U << 16) | 3U;

    if (buf == NULL) {
        return 1U;
    }
    s1 = adler & 0xFFFFU;
    s2 = (adler >> 16) & 0xFFFFU;
    while (len > 0U) {
        size_t chunk = (len > 5552U) ? 5552U : len;
        len -= chunk;
        while (chunk > 0U && (((size_t) buf) & 3U) != 0U) {
            s1 += *buf++;
            s2 += s1;
            --chunk;
        }
        while (chunk >= 4U) {
            unsigned int word = *(const unsigned int *) (const void *) buf;
            unsigned int even = pacc_v6_uxtb16(word);
            unsigned int odd  = pacc_v6_uxtb16(word >> 8);
            unsigned int acc  = pacc_v6_smlad(even, w_even, 0U);
            acc = pacc_v6_smlad(odd, w_odd, acc);
            s2 += (s1 << 2) + acc;
            s1 += pacc_v6_usad8(word, 0U);
            buf += 4;
            chunk -= 4U;
        }
        while (chunk > 0U) {
            s1 += *buf++;
            s2 += s1;
            --chunk;
        }
        s1 %= 65521U;
        s2 %= 65521U;
    }
    return (s2 << 16) | s1;
}

/* Domain D: ARMv6 pure-integer FLTP -> S16LE using hardware SSAT #16 */
static void pacc_v6_pcm_fltp_to_s16le(short *dst_interleaved,
        const float *left_plane, const float *right_plane,
        int samples, int channels)
{
    const unsigned int *lbits = (const unsigned int *) (const void *) left_plane;
    const unsigned int *rbits = (const unsigned int *) (const void *) right_plane;
    int i;

    if (channels == 1) {
        for (i = 0; i < samples; ++i) {
            dst_interleaved[i] = (short) pacc_v6_ssat16(
                    (int) pacc_ieee754_float_to_s16(lbits[i]));
        }
    } else if (channels == 2) {
        for (i = 0; i < samples; ++i) {
            dst_interleaved[i * 2] = (short) pacc_v6_ssat16(
                    (int) pacc_ieee754_float_to_s16(lbits[i]));
            dst_interleaved[i * 2 + 1] = (short) pacc_v6_ssat16(
                    (int) pacc_ieee754_float_to_s16(rbits[i]));
        }
    }
}

/* Domain A4: ARMv6/v7 4x32-bit GCM GHASH with REV big-endian aligned store */
static void pacc_v6_gcm_mult(const unsigned int hh_u32[32],
        const unsigned int hl_u32[32], const unsigned char x[16],
        unsigned char output[16])
{
    unsigned int zh_hi, zh_lo, zl_hi, zl_lo;
    unsigned int idx, rem;
    int i;

    if (hh_u32 == NULL || hl_u32 == NULL || x == NULL || output == NULL) {
        return;
    }

    idx = (unsigned int) (x[15] & 0x0FU) << 1;
    zh_lo = hh_u32[idx];
    zh_hi = hh_u32[idx + 1U];
    zl_lo = hl_u32[idx];
    zl_hi = hl_u32[idx + 1U];

    idx = (unsigned int) (x[15] >> 4) << 1;
    rem = zl_lo & 0x0FU;
    zl_lo = (zl_lo >> 4) | (zl_hi << 28);
    zl_hi = (zl_hi >> 4) | (zh_lo << 28);
    zh_lo = (zh_lo >> 4) | (zh_hi << 28);
    zh_hi = (zh_hi >> 4) ^ ((unsigned int) pacc_gcm_last4[rem] << 16);
    zh_lo ^= hh_u32[idx];
    zh_hi ^= hh_u32[idx + 1U];
    zl_lo ^= hl_u32[idx];
    zl_hi ^= hl_u32[idx + 1U];

    for (i = 14; i >= 0; --i) {
        unsigned int b = (unsigned int) x[i];

        idx = (b & 0x0FU) << 1;
        rem = zl_lo & 0x0FU;
        zl_lo = (zl_lo >> 4) | (zl_hi << 28);
        zl_hi = (zl_hi >> 4) | (zh_lo << 28);
        zh_lo = (zh_lo >> 4) | (zh_hi << 28);
        zh_hi = (zh_hi >> 4) ^ ((unsigned int) pacc_gcm_last4[rem] << 16);
        zh_lo ^= hh_u32[idx];
        zh_hi ^= hh_u32[idx + 1U];
        zl_lo ^= hl_u32[idx];
        zl_hi ^= hl_u32[idx + 1U];

        idx = (b >> 4) << 1;
        rem = zl_lo & 0x0FU;
        zl_lo = (zl_lo >> 4) | (zl_hi << 28);
        zl_hi = (zl_hi >> 4) | (zh_lo << 28);
        zh_lo = (zh_lo >> 4) | (zh_hi << 28);
        zh_hi = (zh_hi >> 4) ^ ((unsigned int) pacc_gcm_last4[rem] << 16);
        zh_lo ^= hh_u32[idx];
        zh_hi ^= hh_u32[idx + 1U];
        zl_lo ^= hl_u32[idx];
        zl_hi ^= hl_u32[idx + 1U];
    }

    if ((((size_t) output) & 3U) == 0U) {
        unsigned int *outw = (unsigned int *) (void *) output;
        outw[0] = pacc_v6_rev(zh_hi);
        outw[1] = pacc_v6_rev(zh_lo);
        outw[2] = pacc_v6_rev(zl_hi);
        outw[3] = pacc_v6_rev(zl_lo);
    } else {
        output[0]  = (unsigned char) (zh_hi >> 24);
        output[1]  = (unsigned char) ((zh_hi >> 16) & 0xFFU);
        output[2]  = (unsigned char) ((zh_hi >> 8) & 0xFFU);
        output[3]  = (unsigned char) (zh_hi & 0xFFU);
        output[4]  = (unsigned char) (zh_lo >> 24);
        output[5]  = (unsigned char) ((zh_lo >> 16) & 0xFFU);
        output[6]  = (unsigned char) ((zh_lo >> 8) & 0xFFU);
        output[7]  = (unsigned char) (zh_lo & 0xFFU);
        output[8]  = (unsigned char) (zl_hi >> 24);
        output[9]  = (unsigned char) ((zl_hi >> 16) & 0xFFU);
        output[10] = (unsigned char) ((zl_hi >> 8) & 0xFFU);
        output[11] = (unsigned char) (zl_hi & 0xFFU);
        output[12] = (unsigned char) (zl_lo >> 24);
        output[13] = (unsigned char) ((zl_lo >> 16) & 0xFFU);
        output[14] = (unsigned char) ((zl_lo >> 8) & 0xFFU);
        output[15] = (unsigned char) (zl_lo & 0xFFU);
    }
}

/* Domain D2: ARMv6/ARMv7 branchless USAT8_ASR8 I420 -> RGB565 kernel.
 * Uses 2x2 chroma reuse and aligned 32-bit dual-pixel stores when safe. */
static __inline__ unsigned int pacc_v6_pack_rgb565(int yv, int r_off, int g_off, int b_off)
{
    unsigned int r = pacc_v6_usat8_asr8(yv + r_off);
    unsigned int g = pacc_v6_usat8_asr8(yv + g_off);
    unsigned int b = pacc_v6_usat8_asr8(yv + b_off);
    return ((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3);
}

static void pacc_v6_yuv420_to_rgb565(unsigned short *dst_rgb565,
        int dst_stride_pixels,
        const unsigned char *y_plane, int y_stride,
        const unsigned char *u_plane, int u_stride,
        const unsigned char *v_plane, int v_stride,
        int width, int height, int full_range)
{
    int y;
    int x;
    int even_w;

    if (dst_rgb565 == NULL || y_plane == NULL || u_plane == NULL || v_plane == NULL ||
        width <= 0 || height <= 0 || dst_stride_pixels < width) {
        return;
    }
    even_w = width & ~1;

    for (y = 0; y < height; y += 2) {
        const unsigned char *y0 = y_plane + y * y_stride;
        const unsigned char *y1 = (y + 1 < height) ? (y0 + y_stride) : NULL;
        const unsigned char *up = u_plane + (y >> 1) * u_stride;
        const unsigned char *vp = v_plane + (y >> 1) * v_stride;
        unsigned short *d0 = dst_rgb565 + y * dst_stride_pixels;
        unsigned short *d1 = (y1 != NULL) ? (d0 + dst_stride_pixels) : NULL;
        int d0_aligned = ((((size_t) d0) & 3U) == 0U);
        int d1_aligned = (d1 != NULL && ((((size_t) d1) & 3U) == 0U));

        for (x = 0; x < even_w; x += 2) {
            int d = (int) up[x >> 1] - 128;
            int e = (int) vp[x >> 1] - 128;
            int r_off, g_off, b_off;
            int yv0, yv1;
            unsigned int p0, p1;

            if (full_range) {
                r_off = 359 * e;
                g_off = -88 * d - 183 * e;
                b_off = 454 * d;
                yv0 = ((int) y0[x] << 8) + 128;
                yv1 = ((int) y0[x + 1] << 8) + 128;
            } else {
                r_off = 409 * e;
                g_off = -100 * d - 208 * e;
                b_off = 516 * d;
                yv0 = 298 * ((int) y0[x] - 16) + 128;
                yv1 = 298 * ((int) y0[x + 1] - 16) + 128;
            }
            p0 = pacc_v6_pack_rgb565(yv0, r_off, g_off, b_off);
            p1 = pacc_v6_pack_rgb565(yv1, r_off, g_off, b_off);
            if (d0_aligned) {
                ((unsigned int *) (void *) (d0 + x))[0] = p0 | (p1 << 16);
            } else {
                d0[x] = (unsigned short) p0;
                d0[x + 1] = (unsigned short) p1;
            }

            if (y1 != NULL) {
                if (full_range) {
                    yv0 = ((int) y1[x] << 8) + 128;
                    yv1 = ((int) y1[x + 1] << 8) + 128;
                } else {
                    yv0 = 298 * ((int) y1[x] - 16) + 128;
                    yv1 = 298 * ((int) y1[x + 1] - 16) + 128;
                }
                p0 = pacc_v6_pack_rgb565(yv0, r_off, g_off, b_off);
                p1 = pacc_v6_pack_rgb565(yv1, r_off, g_off, b_off);
                if (d1_aligned) {
                    ((unsigned int *) (void *) (d1 + x))[0] = p0 | (p1 << 16);
                } else {
                    d1[x] = (unsigned short) p0;
                    d1[x + 1] = (unsigned short) p1;
                }
            }
        }

        if (even_w < width) {
            int d = (int) up[even_w >> 1] - 128;
            int e = (int) vp[even_w >> 1] - 128;
            int r_off = full_range ? (359 * e) : (409 * e);
            int g_off = full_range ? (-88 * d - 183 * e) : (-100 * d - 208 * e);
            int b_off = full_range ? (454 * d) : (516 * d);
            int yv = full_range ? (((int) y0[even_w] << 8) + 128)
                                : (298 * ((int) y0[even_w] - 16) + 128);
            d0[even_w] = (unsigned short) pacc_v6_pack_rgb565(yv, r_off, g_off, b_off);
            if (y1 != NULL) {
                yv = full_range ? (((int) y1[even_w] << 8) + 128)
                                : (298 * ((int) y1[even_w] - 16) + 128);
                d1[even_w] = (unsigned short) pacc_v6_pack_rgb565(yv, r_off, g_off, b_off);
            }
        }
    }
}

#include "accel_armv6_h264.h"

#endif /* POSITRON_ACCEL_ARMV6_CORE_H */
