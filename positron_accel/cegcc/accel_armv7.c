/*
 * positron_accel/cegcc/accel_armv7.c - CeGCC ARMv7-A (Cortex-A8 / Scorpion) plugin.
 *
 * Targets TI AM3715/OMAP3 Cortex-A8 (PA692), Qualcomm QSD8250 Scorpion (HD2).
 * C translation unit is built with -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp
 * -mno-unaligned-access -mword-relocations -nostdlib; companion hand-written
 * accel_armv7_neon_d16.S supplies d0-d15 (q0-q7) ONLY NEON kernels.
 *
 * STRICT WinCE 5.2 CONTEXT-SWITCH RULE: d0-d15 ONLY (ZERO d16-d31 / q8-q15).
 * Executes ARMv7-only RBIT + NEON q0-q1 probe in self_test() so ARMv6/non-NEON
 * devices reject cleanly via SEH with zero Slot-0 leak.
 */
#include "accel_armv6_core.h"

extern int pacc_v7_neon_probe_asm(void);
extern void pacc_v7_neon_premultiply_rgba_to_bgra_4(unsigned char *dst,
        const unsigned char *src, int count4);
extern void pacc_v7_neon_blend_premul_bgra_over_4(unsigned char *dst,
        const unsigned char *src, int count4);

static void pacc_v7_premultiply_rgba_to_bgra(unsigned char *dst,
        const unsigned char *src, int pixel_count)
{
    int bulk;

    if (dst == NULL || src == NULL || pixel_count <= 0) return;
    bulk = pixel_count & ~3;
    if (bulk != 0) {
        pacc_v7_neon_premultiply_rgba_to_bgra_4(dst, src, bulk / 4);
    }
    if (bulk != pixel_count) {
        pacc_v6_premultiply_rgba_to_bgra(dst + (size_t) bulk * 4U,
                src + (size_t) bulk * 4U, pixel_count - bulk);
    }
}

static void pacc_v7_blend_premul_bgra_over(unsigned char *dst,
        const unsigned char *src, int pixel_count)
{
    int bulk;

    if (dst == NULL || src == NULL || pixel_count <= 0) return;
    bulk = pixel_count & ~3;
    if (bulk != 0) {
        pacc_v7_neon_blend_premul_bgra_over_4(dst, src, bulk / 4);
    }
    if (bulk != pixel_count) {
        pacc_v6_blend_premul_bgra_over(dst + (size_t) bulk * 4U,
                src + (size_t) bulk * 4U, pixel_count - bulk);
    }
}
extern void pacc_v7_neon_pcm_fltp_to_s16le_4(
        short *dst_interleaved,
        const float *left_plane,
        const float *right_plane,
        int count4,
        int channels);
extern void pacc_v7_neon_yuv420_to_rgb565_quads(
        unsigned short *d0,
        unsigned short *d1,
        const unsigned char *y0,
        const unsigned char *y1,
        const unsigned char *up,
        const unsigned char *vp,
        int quads,
        int full_range);

/* Official FFmpeg 3.4.14 ARMv6 integer DSP kernels */
extern void ff_simple_idct_armv6(short *block);
extern void ff_simple_idct_put_armv6(unsigned char *dest, ptrdiff_t line_size, short *block);
extern void ff_simple_idct_add_armv6(unsigned char *dest, ptrdiff_t line_size, short *block);
extern void ff_add_pixels_clamped_armv6(const short *block, unsigned char *pixels, ptrdiff_t line_size);
extern void ff_mpadsp_apply_window_fixed_armv6(int *synth_buf, int *window,
        int *dither_state, short *samples, ptrdiff_t incr);

/* Official FFmpeg 3.4.14 NEON algorithms strictly remapped to q0-q7 (d0-d15) */
extern void pacc_v7_h264_idct_add_neon_d16(unsigned char *dst, short *block, int stride);
extern void pacc_v7_h264_idct_dc_add_neon_d16(unsigned char *dst, short *block, int stride);
extern void pacc_v7_put_h264_chroma_mc8_neon_d16(unsigned char *dst, unsigned char *src,
        ptrdiff_t stride, int h, int x, int y);
extern void pacc_v7_avg_h264_chroma_mc8_neon_d16(unsigned char *dst, unsigned char *src,
        ptrdiff_t stride, int h, int x, int y);
extern void pacc_v7_put_h264_chroma_mc4_neon_d16(unsigned char *dst, unsigned char *src,
        ptrdiff_t stride, int h, int x, int y);
extern void pacc_v7_avg_h264_chroma_mc4_neon_d16(unsigned char *dst, unsigned char *src,
        ptrdiff_t stride, int h, int x, int y);
extern void pacc_v7_vector_fmul_neon_d16(float *dst, const float *src0, const float *src1, int len);
extern void pacc_v7_vector_fmac_scalar_neon_d16(float *dst, const float *src, float mul, int len);
extern void pacc_v7_vector_fmul_scalar_neon_d16(float *dst, const float *src, float mul, int len);
extern void pacc_v7_vector_fmul_window_neon_d16(float *dst, const float *src0, const float *src1,
        const float *win, int len);
extern void pacc_v7_vector_fmul_add_neon_d16(float *dst, const float *src0, const float *src1,
        const float *src2, int len);
extern void pacc_v7_vector_fmul_reverse_neon_d16(float *dst, const float *src0, const float *src1, int len);
extern void pacc_v7_butterflies_float_neon_d16(float *v1, float *v2, int len);

static const unsigned char pacc_h264_scan8[48] = {
    4 +  1 * 8, 5 +  1 * 8, 4 +  2 * 8, 5 +  2 * 8,
    6 +  1 * 8, 7 +  1 * 8, 6 +  2 * 8, 7 +  2 * 8,
    4 +  3 * 8, 5 +  3 * 8, 4 +  4 * 8, 5 +  4 * 8,
    6 +  3 * 8, 7 +  3 * 8, 6 +  4 * 8, 7 +  4 * 8,
    4 +  6 * 8, 5 +  6 * 8, 4 +  7 * 8, 5 +  7 * 8,
    6 +  6 * 8, 7 +  6 * 8, 6 +  7 * 8, 7 +  7 * 8,
    4 +  8 * 8, 5 +  8 * 8, 4 +  9 * 8, 5 +  9 * 8,
    6 +  8 * 8, 7 +  8 * 8, 6 +  9 * 8, 7 +  9 * 8,
    4 + 11 * 8, 5 + 11 * 8, 4 + 12 * 8, 5 + 12 * 8,
    6 + 11 * 8, 7 + 11 * 8, 6 + 12 * 8, 7 + 12 * 8,
    4 + 13 * 8, 5 + 13 * 8, 4 + 14 * 8, 5 + 14 * 8,
    6 + 13 * 8, 7 + 13 * 8, 6 + 14 * 8, 7 + 14 * 8
};

static void pacc_v7_add_pixels_clamped_safe(const short *block,
        unsigned char *pixels, ptrdiff_t line_size)
{
    if ((((size_t) pixels | (size_t) line_size) & 7U) == 0U) {
        ff_add_pixels_clamped_armv6(block, pixels, line_size);
        return;
    }
    {
        int i, j;
        for (i = 0; i < 8; ++i) {
            for (j = 0; j < 8; ++j) {
                int v = (int) pixels[j] + (int) block[j];
                if (v < 0) v = 0;
                else if (v > 255) v = 255;
                pixels[j] = (unsigned char) v;
            }
            pixels += line_size;
            block += 8;
        }
    }
}

static void pacc_v7_h264_idct_add16(unsigned char *dst, const int *block_offset,
        short *block, int stride, const unsigned char *nnzc)
{
    int i;
    for (i = 0; i < 16; ++i) {
        int nnz = (int) nnzc[pacc_h264_scan8[i]];
        if (nnz) {
            if (nnz == 1 && block[i * 16] != 0) {
                pacc_v7_h264_idct_dc_add_neon_d16(dst + block_offset[i], block + i * 16, stride);
            } else {
                pacc_v7_h264_idct_add_neon_d16(dst + block_offset[i], block + i * 16, stride);
            }
        }
    }
}

static void pacc_v7_h264_idct_add16intra(unsigned char *dst, const int *block_offset,
        short *block, int stride, const unsigned char *nnzc)
{
    int i;
    for (i = 0; i < 16; ++i) {
        if (nnzc[pacc_h264_scan8[i]]) {
            pacc_v7_h264_idct_add_neon_d16(dst + block_offset[i], block + i * 16, stride);
        } else if (block[i * 16] != 0) {
            pacc_v7_h264_idct_dc_add_neon_d16(dst + block_offset[i], block + i * 16, stride);
        }
    }
}

static void pacc_v7_h264_idct_add8(unsigned char **dest, const int *block_offset,
        short *block, int stride, const unsigned char *nnzc)
{
    int i, j;
    for (j = 1; j < 3; ++j) {
        for (i = j * 16; i < j * 16 + 4; ++i) {
            if (nnzc[pacc_h264_scan8[i]]) {
                pacc_v7_h264_idct_add_neon_d16(dest[j - 1] + block_offset[i], block + i * 16, stride);
            } else if (block[i * 16] != 0) {
                pacc_v7_h264_idct_dc_add_neon_d16(dest[j - 1] + block_offset[i], block + i * 16, stride);
            }
        }
    }
}

static __inline__ unsigned int pacc_v7_rbit(unsigned int x)
{
    unsigned int out;
    __asm__("rbit %0, %1" : "=r"(out) : "r"(x));
    return out;
}

static __inline__ short pacc_v7_vfp_float_to_s16(float x)
{
    int iv;
    float scaled;

    /* Clamp NaN/range using VFPv3-D16 single-precision (s0-s31 = d0-d15 only). */
    if (x != x) {
        return 0;
    }
    if (x <= -1.0f) {
        return (short) -32768;
    }
    if (x >= 1.0f) {
        return (short) 32767;
    }
    scaled = x * 32767.0f;
    iv = (int) scaled;
    return (short) pacc_v6_ssat16(iv);
}

static void pacc_v7_pcm_fltp_to_s16le(short *dst_interleaved,
        const float *left_plane, const float *right_plane,
        int samples, int channels)
{
    int i;
    int bulk;

    if (dst_interleaved == NULL || left_plane == NULL || samples <= 0) {
        return;
    }
    if (channels != 1 && channels != 2) {
        return;
    }
    if (channels == 2 && right_plane == NULL) {
        return;
    }

    i = 0;
    if (samples >= 4 &&
        ((((size_t) left_plane) & 3U) == 0U) &&
        (channels == 1 || (((size_t) right_plane) & 3U) == 0U)) {
        bulk = samples & ~3;
        pacc_v7_neon_pcm_fltp_to_s16le_4(dst_interleaved,
                left_plane, right_plane, bulk >> 2, channels);
        i = bulk;
    }
    if (channels == 1) {
        for (; i < samples; ++i) {
            dst_interleaved[i] = pacc_v7_vfp_float_to_s16(left_plane[i]);
        }
    } else {
        for (; i < samples; ++i) {
            dst_interleaved[i * 2]     = pacc_v7_vfp_float_to_s16(left_plane[i]);
            dst_interleaved[i * 2 + 1] = pacc_v7_vfp_float_to_s16(right_plane[i]);
        }
    }
}

static void pacc_v7_yuv420_to_rgb565(unsigned short *dst_rgb565,
        int dst_stride_pixels,
        const unsigned char *y_plane, int y_stride,
        const unsigned char *u_plane, int u_stride,
        const unsigned char *v_plane, int v_stride,
        int width, int height, int full_range)
{
    int y;
    int quads;
    int tail_x;

    if (dst_rgb565 == NULL || y_plane == NULL || u_plane == NULL || v_plane == NULL ||
        width <= 0 || height <= 0 || dst_stride_pixels < width) {
        return;
    }
    quads = width >> 2;
    tail_x = quads << 2;
    if (quads <= 0) {
        pacc_v6_yuv420_to_rgb565(dst_rgb565, dst_stride_pixels,
                y_plane, y_stride, u_plane, u_stride, v_plane, v_stride,
                width, height, full_range);
        return;
    }

    for (y = 0; y < height; y += 2) {
        const unsigned char *y0 = y_plane + y * y_stride;
        const unsigned char *y1 = (y + 1 < height) ? (y0 + y_stride) : NULL;
        const unsigned char *up = u_plane + (y >> 1) * u_stride;
        const unsigned char *vp = v_plane + (y >> 1) * v_stride;
        unsigned short *d0 = dst_rgb565 + y * dst_stride_pixels;
        unsigned short *d1 = (y1 != NULL) ? (d0 + dst_stride_pixels) : NULL;

        pacc_v7_neon_yuv420_to_rgb565_quads(d0, d1, y0, y1, up, vp,
                quads, full_range);

        if (tail_x < width) {
            pacc_v6_yuv420_to_rgb565(d0 + tail_x, dst_stride_pixels,
                    y0 + tail_x, y_stride,
                    up + (tail_x >> 1), u_stride,
                    vp + (tail_x >> 1), v_stride,
                    width - tail_x, (y1 != NULL) ? 2 : 1, full_range);
        }
    }
}

static int pacc_v7_isa_probe(void)
{
    /* RBIT is ARMv6T2/ARMv7-only: traps on ARMv6 (S3C6410/MSM7225) & older. */
    if (pacc_v7_rbit(0x80000001U) != 0x80000001U) {
        return 0;
    }
    if (pacc_v7_rbit(0x12345678U) != 0x1E6A2C48U) {
        return 0;
    }
    if (!pacc_v6_isa_probe()) {
        return 0;
    }
    /* Exercise VFPv3-D16 single-precision hardware path (d0-d15 only).
     * Use volatile so GCC -O3 cannot constant-fold away the VFP probe. */
    {
        volatile float vf = 0.5f;
        short sv = pacc_v7_vfp_float_to_s16(vf);
        if (sv < 16382 || sv > 16384) {
            return 0;
        }
    }
    /* Exercise NEON q0-q1 (d0-d3 only) hardware path via SEH-guarded probe. */
    if (!pacc_v7_neon_probe_asm()) {
        return 0;
    }
    return 1;
}

static PositronAccelMediaDsp g_v7_media_dsp;
static PositronAccelVTable g_v7_vtable;

static int accel_armv7_self_test(void)
{
    if (!pacc_v7_isa_probe()) {
        return 0;
    }
    return pacc_verify_vtable_golden(&g_v7_vtable);
}

int positron_accel_query(PositronAccelPluginInfo *out_info)
{
    if (out_info == NULL) {
        return 0;
    }
    g_v7_media_dsp.struct_size               = (unsigned int) sizeof(PositronAccelMediaDsp);
    g_v7_media_dsp.flags                     = 0U;
    g_v7_media_dsp.simple_idct               = ff_simple_idct_armv6;
    g_v7_media_dsp.simple_idct_put           = ff_simple_idct_put_armv6;
    g_v7_media_dsp.simple_idct_add           = ff_simple_idct_add_armv6;
    g_v7_media_dsp.add_pixels_clamped        = pacc_v7_add_pixels_clamped_safe;
    g_v7_media_dsp.mpadsp_apply_window_fixed = ff_mpadsp_apply_window_fixed_armv6;
    g_v7_media_dsp.h264_idct_add             = pacc_v7_h264_idct_add_neon_d16;
    g_v7_media_dsp.h264_idct_dc_add          = pacc_v7_h264_idct_dc_add_neon_d16;
    g_v7_media_dsp.h264_idct_add16           = pacc_v7_h264_idct_add16;
    g_v7_media_dsp.h264_idct_add16intra      = pacc_v7_h264_idct_add16intra;
    g_v7_media_dsp.h264_idct_add8            = pacc_v7_h264_idct_add8;
    g_v7_media_dsp.put_h264_chroma_mc8       = pacc_v7_put_h264_chroma_mc8_neon_d16;
    g_v7_media_dsp.avg_h264_chroma_mc8       = pacc_v7_avg_h264_chroma_mc8_neon_d16;
    g_v7_media_dsp.put_h264_chroma_mc4       = pacc_v7_put_h264_chroma_mc4_neon_d16;
    g_v7_media_dsp.avg_h264_chroma_mc4       = pacc_v7_avg_h264_chroma_mc4_neon_d16;
    g_v7_media_dsp.vector_fmul               = pacc_v7_vector_fmul_neon_d16;
    g_v7_media_dsp.vector_fmac_scalar        = pacc_v7_vector_fmac_scalar_neon_d16;
    g_v7_media_dsp.vector_fmul_scalar        = pacc_v7_vector_fmul_scalar_neon_d16;
    g_v7_media_dsp.vector_fmul_window        = pacc_v7_vector_fmul_window_neon_d16;
    g_v7_media_dsp.vector_fmul_add           = pacc_v7_vector_fmul_add_neon_d16;
    g_v7_media_dsp.vector_fmul_reverse       = pacc_v7_vector_fmul_reverse_neon_d16;
    g_v7_media_dsp.butterflies_float         = pacc_v7_butterflies_float_neon_d16;

    g_v7_vtable.abi_version              = POSITRON_ACCEL_ABI_VERSION;
    g_v7_vtable.struct_size              = (unsigned int) sizeof(PositronAccelVTable);
    g_v7_vtable.mpi_mul_hlp              = pacc_v6_mpi_mul_hlp;
    g_v7_vtable.sha256_process           = pacc_v6_sha256_process;
    g_v7_vtable.aes_ecb_encrypt          = pacc_c_aes_ecb_encrypt;
    g_v7_vtable.gcm_mult                 = pacc_v6_gcm_mult;
    g_v7_vtable.premultiply_rgba_to_bgra = pacc_v7_premultiply_rgba_to_bgra;
    g_v7_vtable.blend_premul_bgra_over   = pacc_v7_blend_premul_bgra_over;
    g_v7_vtable.crc32_update             = pacc_c_crc32_update;
    g_v7_vtable.adler32_update           = pacc_v6_adler32_update;
    g_v7_vtable.pcm_fltp_to_s16le        = pacc_v7_pcm_fltp_to_s16le;
    g_v7_vtable.yuv420_to_rgb565         = pacc_v7_yuv420_to_rgb565;
    g_v7_vtable.media_dsp                = &g_v7_media_dsp;

    out_info->abi_version       = POSITRON_ACCEL_ABI_VERSION;
    out_info->struct_size       = (unsigned int) sizeof(PositronAccelPluginInfo);
    out_info->required_features = POSITRON_CPU_FEAT_ARMV5TE |
                                  POSITRON_CPU_FEAT_ARMV6 |
                                  POSITRON_CPU_FEAT_ARMV7 |
                                  POSITRON_CPU_FEAT_VFPV3_D16 |
                                  POSITRON_CPU_FEAT_NEON_D16;
    out_info->backend_name      = "armv7_neon_d16";
    out_info->self_test         = accel_armv7_self_test;
    out_info->vtable            = g_v7_vtable;
    return 1;
}

int __stdcall DllMain(void *instance, unsigned long reason, void *reserved)
{
    (void) instance;
    (void) reason;
    (void) reserved;
    return 1;
}
