/*
 * positron_accel/cegcc/accel_armv6_vfp.c - CeGCC ARMv6 + VFPv2 (VFP11) plugin.
 *
 * Targets ARM1176JZF-S / ARM1136JF-S with hardware VFPv2/VFP11 (e.g. Samsung
 * S3C6410 on Huawei EC T820, Qualcomm MSM7201A).
 *
 * Built with:
 *   -march=armv6 -mfpu=vfp -mfloat-abi=softfp -mno-unaligned-access
 *   -mword-relocations -nostdlib
 *
 * Combines:
 *   1. All ARMv6 pure-integer SIMD kernels (accel_armv6_core.h) + official
 *      FFmpeg 3.4.14 ARMv6 integer DSP (simple_idct_armv6, mpadsp_armv6).
 *   2. Hardware VFPv2 (d0-d15 / s0-s31 ONLY) pcm_fltp_to_s16le + official
 *      FFmpeg 3.4.14 VFPv2 float DSP (float_dsp_vfp.S) + 4x-unrolled VFPv2
 *      scalar AAC-LC float kernels.
 *
 * STRICT WinCE 5.2 / ARM11 VFP11 RULES:
 *   - d0-d15 (s0-s31) ONLY, ZERO d16-d31, ZERO RBIT, ZERO NEON, ZERO setend,
 *     ZERO external DLL imports.
 *   - ARM11 VFP11 bounces NaN/subnormal operations to OS support code unless
 *     FPSCR RunFast mode (DN=1, FZ=1 = 0x03000000) is active; some WM6.1 OEM
 *     ROMs (e.g. S3C6410) do not install a VFP11 bounce handler. Every VFP11
 *     entry point saves FPSCR, enables RunFast mode (DN|FZ), and restores
 *     FPSCR before returning; pcm_fltp_to_s16le also pre-screens NaN, Inf,
 *     subnormals, and |x| >= 1.0f in integer registers before touching VFP.
 */
#include "accel_armv6_core.h"

/* Official FFmpeg 3.4.14 ARMv6 integer DSP kernels */
extern void ff_simple_idct_armv6(short *block);
extern void ff_simple_idct_put_armv6(unsigned char *dest, ptrdiff_t line_size, short *block);
extern void ff_simple_idct_add_armv6(unsigned char *dest, ptrdiff_t line_size, short *block);
extern void ff_add_pixels_clamped_armv6(const short *block, unsigned char *pixels, ptrdiff_t line_size);
extern void ff_mpadsp_apply_window_fixed_armv6(int *synth_buf, int *window,
        int *dither_state, short *samples, ptrdiff_t incr);

/* Official FFmpeg 3.4.14 VFPv2/VFP11 float DSP kernels (d0-d15 / s0-s31 ONLY) */
extern void ff_vector_fmul_vfp(float *dst, const float *src0, const float *src1, int len);
extern void ff_vector_fmul_window_vfp(float *dst, const float *src0,
        const float *src1, const float *win, int len);
extern void ff_vector_fmul_reverse_vfp(float *dst, const float *src0,
        const float *src1, int len);
extern void ff_butterflies_float_vfp(float *v1, float *v2, int len);

static __inline__ unsigned int pacc_vfp_enter_runfast(void)
{
    unsigned int old_fpscr;
    unsigned int rf_fpscr;

    __asm__ __volatile__("fmrx %0, fpscr" : "=r"(old_fpscr));
    /* DN=1 (bit 25), FZ=1 (bit 24), scalar LEN=0 (bits 18:16), STRIDE=0 (bits 21:20),
     * all exception trap enables cleared (bits 12:8). */
    rf_fpscr = (old_fpscr | 0x03000000U) & ~0x00371F00U;
    __asm__ __volatile__("fmxr fpscr, %0" : : "r"(rf_fpscr));
    return old_fpscr;
}

static __inline__ void pacc_vfp_leave_runfast(unsigned int old_fpscr)
{
    __asm__ __volatile__("fmxr fpscr, %0" : : "r"(old_fpscr));
}

static void pacc_v6vfp_add_pixels_clamped_safe(const short *block,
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

static __inline__ short pacc_v6vfp_bits_to_s16(unsigned int bits)
{
    unsigned int mag = bits & 0x7FFFFFFFU;
    union {
        unsigned int u;
        float f;
    } uf;
    float scaled;
    int iv;

    /* Pre-screen NaN, Inf, |x| >= 1.0f, zero, and subnormals in pure integer
     * registers so VFP11 only executes on finite normal values in (-1, +1). */
    if (mag >= 0x3F800000U) {
        if (mag > 0x7F800000U) {
            return 0; /* NaN */
        }
        return (bits & 0x80000000U) ? (short) -32768 : (short) 32767;
    }
    if (mag < 0x00800000U) {
        return 0; /* +/-0.0f or subnormal */
    }
    uf.u = bits;
    scaled = uf.f * 32767.0f;
    iv = (int) scaled;
    return (short) pacc_v6_ssat16(iv);
}

static void pacc_v6vfp_pcm_fltp_to_s16le(short *dst_interleaved,
        const float *left_plane, const float *right_plane,
        int samples, int channels)
{
    const unsigned int *lbits = (const unsigned int *) (const void *) left_plane;
    const unsigned int *rbits = (const unsigned int *) (const void *) right_plane;
    unsigned int old_fpscr;
    int i;

    if (dst_interleaved == NULL || left_plane == NULL || samples <= 0) {
        return;
    }
    if (channels != 1 && (channels != 2 || right_plane == NULL)) {
        return;
    }
    old_fpscr = pacc_vfp_enter_runfast();
    if (channels == 1) {
        for (i = 0; i + 4 <= samples; i += 4) {
            dst_interleaved[i]     = pacc_v6vfp_bits_to_s16(lbits[i]);
            dst_interleaved[i + 1] = pacc_v6vfp_bits_to_s16(lbits[i + 1]);
            dst_interleaved[i + 2] = pacc_v6vfp_bits_to_s16(lbits[i + 2]);
            dst_interleaved[i + 3] = pacc_v6vfp_bits_to_s16(lbits[i + 3]);
        }
        for (; i < samples; ++i) {
            dst_interleaved[i] = pacc_v6vfp_bits_to_s16(lbits[i]);
        }
    } else {
        for (i = 0; i + 2 <= samples; i += 2) {
            dst_interleaved[i * 2]     = pacc_v6vfp_bits_to_s16(lbits[i]);
            dst_interleaved[i * 2 + 1] = pacc_v6vfp_bits_to_s16(rbits[i]);
            dst_interleaved[i * 2 + 2] = pacc_v6vfp_bits_to_s16(lbits[i + 1]);
            dst_interleaved[i * 2 + 3] = pacc_v6vfp_bits_to_s16(rbits[i + 1]);
        }
        for (; i < samples; ++i) {
            dst_interleaved[i * 2]     = pacc_v6vfp_bits_to_s16(lbits[i]);
            dst_interleaved[i * 2 + 1] = pacc_v6vfp_bits_to_s16(rbits[i]);
        }
    }
    pacc_vfp_leave_runfast(old_fpscr);
}

static void pacc_v6vfp_vector_fmul(float *dst, const float *src0,
        const float *src1, int len)
{
    unsigned int old_fpscr;
    int bulk;
    int i;

    if (len <= 0) {
        return;
    }
    old_fpscr = pacc_vfp_enter_runfast();
    bulk = len & ~7;
    if (bulk > 0) {
        ff_vector_fmul_vfp(dst, src0, src1, bulk);
    }
    for (i = bulk; i < len; ++i) {
        dst[i] = src0[i] * src1[i];
    }
    pacc_vfp_leave_runfast(old_fpscr);
}

static void pacc_v6vfp_vector_fmac_scalar(float *dst, const float *src,
        float mul, int len)
{
    unsigned int old_fpscr;
    int i;

    if (len <= 0) {
        return;
    }
    old_fpscr = pacc_vfp_enter_runfast();
    for (i = 0; i + 4 <= len; i += 4) {
        float a0 = dst[i];
        float a1 = dst[i + 1];
        float a2 = dst[i + 2];
        float a3 = dst[i + 3];
        float b0 = src[i];
        float b1 = src[i + 1];
        float b2 = src[i + 2];
        float b3 = src[i + 3];
        dst[i]     = a0 + b0 * mul;
        dst[i + 1] = a1 + b1 * mul;
        dst[i + 2] = a2 + b2 * mul;
        dst[i + 3] = a3 + b3 * mul;
    }
    for (; i < len; ++i) {
        dst[i] += src[i] * mul;
    }
    pacc_vfp_leave_runfast(old_fpscr);
}

static void pacc_v6vfp_vector_fmul_scalar(float *dst, const float *src,
        float mul, int len)
{
    unsigned int old_fpscr;
    int i;

    if (len <= 0) {
        return;
    }
    old_fpscr = pacc_vfp_enter_runfast();
    for (i = 0; i + 4 <= len; i += 4) {
        float b0 = src[i];
        float b1 = src[i + 1];
        float b2 = src[i + 2];
        float b3 = src[i + 3];
        dst[i]     = b0 * mul;
        dst[i + 1] = b1 * mul;
        dst[i + 2] = b2 * mul;
        dst[i + 3] = b3 * mul;
    }
    for (; i < len; ++i) {
        dst[i] = src[i] * mul;
    }
    pacc_vfp_leave_runfast(old_fpscr);
}

static void pacc_v6vfp_vector_fmul_window(float *dst, const float *src0,
        const float *src1, const float *win, int len)
{
    if (len <= 0) {
        return;
    }
    /* ff_vector_fmul_window_vfp saves FPSCR, sets RunFast 0x03000000/0x03030000,
     * and restores FPSCR before returning. */
    ff_vector_fmul_window_vfp(dst, src0, src1, win, len);
}

static void pacc_v6vfp_vector_fmul_add(float *dst, const float *src0,
        const float *src1, const float *src2, int len)
{
    unsigned int old_fpscr;
    int i;

    if (len <= 0) {
        return;
    }
    old_fpscr = pacc_vfp_enter_runfast();
    for (i = 0; i + 4 <= len; i += 4) {
        float a0 = src0[i];     float b0 = src1[i];     float c0 = src2[i];
        float a1 = src0[i + 1]; float b1 = src1[i + 1]; float c1 = src2[i + 1];
        float a2 = src0[i + 2]; float b2 = src1[i + 2]; float c2 = src2[i + 2];
        float a3 = src0[i + 3]; float b3 = src1[i + 3]; float c3 = src2[i + 3];
        dst[i]     = a0 * b0 + c0;
        dst[i + 1] = a1 * b1 + c1;
        dst[i + 2] = a2 * b2 + c2;
        dst[i + 3] = a3 * b3 + c3;
    }
    for (; i < len; ++i) {
        dst[i] = src0[i] * src1[i] + src2[i];
    }
    pacc_vfp_leave_runfast(old_fpscr);
}

static void pacc_v6vfp_vector_fmul_reverse(float *dst, const float *src0,
        const float *src1, int len)
{
    unsigned int old_fpscr;

    if (len <= 0) {
        return;
    }
    old_fpscr = pacc_vfp_enter_runfast();
    if ((len & 7) == 0) {
        ff_vector_fmul_reverse_vfp(dst, src0, src1, len);
    } else {
        int i;
        src1 += len - 1;
        for (i = 0; i < len; ++i) {
            dst[i] = src0[i] * src1[-i];
        }
    }
    pacc_vfp_leave_runfast(old_fpscr);
}

static void pacc_v6vfp_butterflies_float(float *v1, float *v2, int len)
{
    if (len <= 0) {
        return;
    }
    /* ff_butterflies_float_vfp saves FPSCR, sets RunFast 0x03000000/0x03030000,
     * and restores FPSCR before returning. */
    ff_butterflies_float_vfp(v1, v2, len);
}

static int pacc_v6vfp_isa_probe(void)
{
    if (!pacc_v6_isa_probe()) {
        return 0;
    }
    /* 1. Exercise VFPv2 RunFast scalar path, NaN, and subnormal safety.
     *    Use volatile so GCC -O3 cannot constant-fold away the VFP probe. */
    {
        volatile unsigned int v_half = 0x3F000000U; /* +0.5f */
        volatile unsigned int v_qnan = 0x7FC00000U; /* qNaN */
        volatile unsigned int v_sub  = 0x00000001U; /* min subnormal */
        unsigned int old_fpscr = pacc_vfp_enter_runfast();
        short s_half = pacc_v6vfp_bits_to_s16(v_half);
        short s_qnan = pacc_v6vfp_bits_to_s16(v_qnan);
        short s_sub  = pacc_v6vfp_bits_to_s16(v_sub);
        pacc_vfp_leave_runfast(old_fpscr);
        if (s_half < 16382 || s_half > 16384 || s_qnan != 0 || s_sub != 0) {
            return 0;
        }
    }
    /* 2. Exercise FFmpeg VFP11 short-vector mode (len=16 -> FPSCR LEN=4) at
     *    BOTH buf[0] and buf[1] (guaranteed to hit addr%8==0 and addr%8==4)
     *    including a subnormal input under RunFast mode inside SEH probe. */
    {
        float buf_a[17];
        float buf_b[17];
        float buf_w[33];
        float buf_out[33];
        union { unsigned int u; float f; } sub;
        int off;

        sub.u = 0x00000001U;
        for (off = 0; off < 2; ++off) {
            float *a = &buf_a[off];
            float *b = &buf_b[off];
            float *w = &buf_w[off];
            float *o = &buf_out[off];
            int i;

            for (i = 0; i < 16; ++i) {
                a[i] = (float) (i + 1);
                b[i] = 2.0f;
                w[i] = 1.0f;
                w[16 + i] = 0.5f;
            }
            a[1] = sub.f;
            pacc_v6vfp_vector_fmul(o, a, b, 16);
            if (o[0] != 2.0f || o[15] != 32.0f) {
                return 0;
            }
            a[1] = 2.0f;
            pacc_v6vfp_vector_fmul_reverse(o, a, b, 16);
            if (o[0] != 2.0f || o[15] != 32.0f) {
                return 0;
            }
            pacc_v6vfp_vector_fmul_window(o, a, b, w, 16);
            if (o[0] != -1.5f || o[31] != 2.0f) {
                return 0;
            }
            pacc_v6vfp_butterflies_float(a, b, 16);
            if (a[0] != 3.0f || b[0] != -1.0f || a[15] != 18.0f || b[15] != 14.0f) {
                return 0;
            }
        }
    }
    return 1;
}

static PositronAccelMediaDsp g_v6vfp_media_dsp;
static PositronAccelVTable g_v6vfp_vtable;

static int accel_armv6_vfp_self_test(void)
{
    if (!pacc_v6vfp_isa_probe()) {
        return 0;
    }
    return pacc_verify_vtable_golden(&g_v6vfp_vtable);
}

int positron_accel_query(PositronAccelPluginInfo *out_info)
{
    if (out_info == NULL) {
        return 0;
    }
    g_v6vfp_media_dsp.struct_size               = (unsigned int) sizeof(PositronAccelMediaDsp);
    g_v6vfp_media_dsp.flags                     = 0U;
    g_v6vfp_media_dsp.simple_idct               = ff_simple_idct_armv6;
    g_v6vfp_media_dsp.simple_idct_put           = ff_simple_idct_put_armv6;
    g_v6vfp_media_dsp.simple_idct_add           = ff_simple_idct_add_armv6;
    g_v6vfp_media_dsp.add_pixels_clamped        = pacc_v6vfp_add_pixels_clamped_safe;
    g_v6vfp_media_dsp.mpadsp_apply_window_fixed = ff_mpadsp_apply_window_fixed_armv6;
    g_v6vfp_media_dsp.h264_idct_add             = pacc_v6_h264_idct_add;
    g_v6vfp_media_dsp.h264_idct_dc_add          = pacc_v6_h264_idct_dc_add;
    g_v6vfp_media_dsp.h264_idct_add16           = pacc_v6_h264_idct_add16;
    g_v6vfp_media_dsp.h264_idct_add16intra      = pacc_v6_h264_idct_add16intra;
    g_v6vfp_media_dsp.h264_idct_add8            = pacc_v6_h264_idct_add8;
    g_v6vfp_media_dsp.put_h264_chroma_mc8       = pacc_v6_put_h264_chroma_mc8;
    g_v6vfp_media_dsp.avg_h264_chroma_mc8       = pacc_v6_avg_h264_chroma_mc8;
    g_v6vfp_media_dsp.put_h264_chroma_mc4       = pacc_v6_put_h264_chroma_mc4;
    g_v6vfp_media_dsp.avg_h264_chroma_mc4       = pacc_v6_avg_h264_chroma_mc4;
    g_v6vfp_media_dsp.vector_fmul               = pacc_v6vfp_vector_fmul;
    g_v6vfp_media_dsp.vector_fmac_scalar        = pacc_v6vfp_vector_fmac_scalar;
    g_v6vfp_media_dsp.vector_fmul_scalar        = pacc_v6vfp_vector_fmul_scalar;
    g_v6vfp_media_dsp.vector_fmul_window        = pacc_v6vfp_vector_fmul_window;
    g_v6vfp_media_dsp.vector_fmul_add           = pacc_v6vfp_vector_fmul_add;
    g_v6vfp_media_dsp.vector_fmul_reverse       = pacc_v6vfp_vector_fmul_reverse;
    g_v6vfp_media_dsp.butterflies_float         = pacc_v6vfp_butterflies_float;

    g_v6vfp_vtable.abi_version              = POSITRON_ACCEL_ABI_VERSION;
    g_v6vfp_vtable.struct_size              = (unsigned int) sizeof(PositronAccelVTable);
    g_v6vfp_vtable.mpi_mul_hlp              = pacc_v6_mpi_mul_hlp;
    g_v6vfp_vtable.sha256_process           = pacc_v6_sha256_process;
    g_v6vfp_vtable.aes_ecb_encrypt          = pacc_c_aes_ecb_encrypt;
    g_v6vfp_vtable.gcm_mult                 = pacc_v6_gcm_mult;
    g_v6vfp_vtable.premultiply_rgba_to_bgra = pacc_v6_premultiply_rgba_to_bgra;
    g_v6vfp_vtable.blend_premul_bgra_over   = pacc_v6_blend_premul_bgra_over;
    g_v6vfp_vtable.crc32_update             = pacc_c_crc32_update;
    g_v6vfp_vtable.adler32_update           = pacc_v6_adler32_update;
    g_v6vfp_vtable.pcm_fltp_to_s16le        = pacc_v6vfp_pcm_fltp_to_s16le;
    g_v6vfp_vtable.yuv420_to_rgb565         = pacc_v6_yuv420_to_rgb565;
    g_v6vfp_vtable.media_dsp                = &g_v6vfp_media_dsp;

    out_info->abi_version       = POSITRON_ACCEL_ABI_VERSION;
    out_info->struct_size       = (unsigned int) sizeof(PositronAccelPluginInfo);
    out_info->required_features = POSITRON_CPU_FEAT_ARMV5TE |
                                  POSITRON_CPU_FEAT_ARMV6 |
                                  POSITRON_CPU_FEAT_VFPV2;
    out_info->backend_name      = "armv6_vfp";
    out_info->self_test         = accel_armv6_vfp_self_test;
    out_info->vtable            = g_v6vfp_vtable;
    return 1;
}

int __stdcall DllMain(void *instance, unsigned long reason, void *reserved)
{
    (void) instance;
    (void) reason;
    (void) reserved;
    return 1;
}
