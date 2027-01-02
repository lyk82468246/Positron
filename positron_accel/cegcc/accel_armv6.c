/*
 * positron_accel/cegcc/accel_armv6.c - CeGCC ARMv6 (ARM11) pure-integer SIMD plugin.
 *
 * Targets Samsung S3C6410 (ARM1176JZF-S), Qualcomm MSM7201A/7225/7625 (ARM1136EJ-S).
 * Strictly vfp=0, rbit=0, -mno-unaligned-access, 0 external DLL imports.
 */
#include "accel_armv6_core.h"

extern void ff_simple_idct_armv6(short *block);
extern void ff_simple_idct_put_armv6(unsigned char *dest, ptrdiff_t line_size, short *block);
extern void ff_simple_idct_add_armv6(unsigned char *dest, ptrdiff_t line_size, short *block);
extern void ff_add_pixels_clamped_armv6(const short *block, unsigned char *pixels, ptrdiff_t line_size);
extern void ff_mpadsp_apply_window_fixed_armv6(int *synth_buf, int *window,
        int *dither_state, short *samples, ptrdiff_t incr);

static void pacc_v6_add_pixels_clamped_safe(const short *block,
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

static PositronAccelMediaDsp g_v6_media_dsp;
static PositronAccelVTable g_v6_vtable;

static int accel_armv6_self_test(void)
{
    if (!pacc_v6_isa_probe()) {
        return 0;
    }
    return pacc_verify_vtable_golden(&g_v6_vtable);
}

int positron_accel_query(PositronAccelPluginInfo *out_info)
{
    if (out_info == NULL) {
        return 0;
    }
    g_v6_media_dsp.struct_size               = (unsigned int) sizeof(PositronAccelMediaDsp);
    g_v6_media_dsp.flags                     = 0U;
    g_v6_media_dsp.simple_idct               = ff_simple_idct_armv6;
    g_v6_media_dsp.simple_idct_put           = ff_simple_idct_put_armv6;
    g_v6_media_dsp.simple_idct_add           = ff_simple_idct_add_armv6;
    g_v6_media_dsp.add_pixels_clamped        = pacc_v6_add_pixels_clamped_safe;
    g_v6_media_dsp.mpadsp_apply_window_fixed = ff_mpadsp_apply_window_fixed_armv6;
    g_v6_media_dsp.h264_idct_add             = pacc_v6_h264_idct_add;
    g_v6_media_dsp.h264_idct_dc_add          = pacc_v6_h264_idct_dc_add;
    g_v6_media_dsp.h264_idct_add16           = pacc_v6_h264_idct_add16;
    g_v6_media_dsp.h264_idct_add16intra      = pacc_v6_h264_idct_add16intra;
    g_v6_media_dsp.h264_idct_add8            = pacc_v6_h264_idct_add8;
    g_v6_media_dsp.put_h264_chroma_mc8       = pacc_v6_put_h264_chroma_mc8;
    g_v6_media_dsp.avg_h264_chroma_mc8       = pacc_v6_avg_h264_chroma_mc8;
    g_v6_media_dsp.put_h264_chroma_mc4       = pacc_v6_put_h264_chroma_mc4;
    g_v6_media_dsp.avg_h264_chroma_mc4       = pacc_v6_avg_h264_chroma_mc4;

    g_v6_vtable.abi_version              = POSITRON_ACCEL_ABI_VERSION;
    g_v6_vtable.struct_size              = (unsigned int) sizeof(PositronAccelVTable);
    g_v6_vtable.mpi_mul_hlp              = pacc_v6_mpi_mul_hlp;
    g_v6_vtable.sha256_process           = pacc_v6_sha256_process;
    g_v6_vtable.aes_ecb_encrypt          = pacc_c_aes_ecb_encrypt;
    g_v6_vtable.gcm_mult                 = pacc_v6_gcm_mult;
    g_v6_vtable.premultiply_rgba_to_bgra = pacc_v6_premultiply_rgba_to_bgra;
    g_v6_vtable.blend_premul_bgra_over   = pacc_v6_blend_premul_bgra_over;
    g_v6_vtable.crc32_update             = pacc_c_crc32_update;
    g_v6_vtable.adler32_update           = pacc_v6_adler32_update;
    g_v6_vtable.pcm_fltp_to_s16le        = pacc_v6_pcm_fltp_to_s16le;
    g_v6_vtable.yuv420_to_rgb565         = pacc_v6_yuv420_to_rgb565;
    g_v6_vtable.media_dsp                = &g_v6_media_dsp;

    out_info->abi_version       = POSITRON_ACCEL_ABI_VERSION;
    out_info->struct_size       = (unsigned int) sizeof(PositronAccelPluginInfo);
    out_info->required_features = POSITRON_CPU_FEAT_ARMV5TE | POSITRON_CPU_FEAT_ARMV6;
    out_info->backend_name      = "armv6_simd";
    out_info->self_test         = accel_armv6_self_test;
    out_info->vtable            = g_v6_vtable;
    return 1;
}

int __stdcall DllMain(void *instance, unsigned long reason, void *reserved)
{
    (void) instance;
    (void) reason;
    (void) reserved;
    return 1;
}
