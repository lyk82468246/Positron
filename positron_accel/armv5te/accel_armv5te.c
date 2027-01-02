/*
 * positron_accel/armv5te/accel_armv5te.c - VS2008 ARMv5TE / XScale plugin.
 *
 * Built with /QRarch5t /Ot + armasm.exe -CPU XSCALE -32.
 * Imports COREDLL.dll only, subsystem 5.00.
 */
#include <windows.h>

#include "../../compat/positron_accel_abi.h"
#include "../common/accel_kernels_c.h"

extern int pacc_v5_isa_probe_asm(void);
extern void pacc_v5_mpi_mul_hlp_asm(size_t count, const unsigned int *src,
        unsigned int *dst, unsigned int scalar);
extern void pacc_v5_premultiply_rgba_to_bgra_asm(unsigned char *dst_bgra,
        const unsigned char *src_rgba, int pixel_count);
extern void pacc_v5_blend_premul_bgra_over_asm(unsigned char *dst_bgra,
        const unsigned char *src_bgra, int pixel_count);
extern void pacc_v5_yuv420_to_rgb565_pair_asm(const unsigned char *y0,
        const unsigned char *y1, unsigned short *d0, unsigned short *d1,
        int u, int v, int count, int full_range);
extern void pacc_v5_simple_idct_asm(short *block);
extern void pacc_v5_simple_idct_put_asm(unsigned char *dest,
        ptrdiff_t line_size, short *block);
extern void pacc_v5_simple_idct_add_asm(unsigned char *dest,
        ptrdiff_t line_size, short *block);
extern void pacc_v5_add_pixels_clamped_asm(const short *block,
        unsigned char *dest, ptrdiff_t line_size);

static void pacc_v5_yuv420_to_rgb565(unsigned short *dst_rgb565,
        int dst_stride_pixels, const unsigned char *y_plane, int y_stride,
        const unsigned char *u_plane, int u_stride,
        const unsigned char *v_plane, int v_stride,
        int width, int height, int full_range)
{
    int y;
    int x;

    if (dst_rgb565 == NULL || y_plane == NULL || u_plane == NULL ||
        v_plane == NULL || width <= 0 || height <= 0 ||
        dst_stride_pixels < width) {
        return;
    }
    for (y = 0; y < height; y += 2) {
        const unsigned char *y0 = y_plane + y * y_stride;
        const unsigned char *y1 = (y + 1 < height) ? y0 + y_stride : NULL;
        const unsigned char *up = u_plane + (y >> 1) * u_stride;
        const unsigned char *vp = v_plane + (y >> 1) * v_stride;
        unsigned short *d0 = dst_rgb565 + y * dst_stride_pixels;
        unsigned short *d1 = (y1 != NULL) ? d0 + dst_stride_pixels : NULL;
        for (x = 0; x < width; x += 2) {
            pacc_v5_yuv420_to_rgb565_pair_asm(y0 + x,
                    (y1 != NULL) ? y1 + x : NULL, d0 + x,
                    (d1 != NULL) ? d1 + x : NULL,
                    up[x >> 1], vp[x >> 1], (x + 1 < width) ? 2 : 1,
                    full_range);
        }
    }
}

static PositronAccelMediaDsp g_v5_media_dsp;
static PositronAccelVTable g_v5_vtable;

static int accel_armv5te_self_test(void)
{
    if (!pacc_v5_isa_probe_asm()) {
        return 0;
    }
    return pacc_verify_vtable_golden(&g_v5_vtable);
}

int positron_accel_query(PositronAccelPluginInfo *out_info)
{
    if (out_info == NULL) {
        return 0;
    }
    g_v5_media_dsp.struct_size = (unsigned int) sizeof(PositronAccelMediaDsp);
    g_v5_media_dsp.flags = POSITRON_MEDIA_DSP_FLAG_IDCT_PERM_NONE;
    g_v5_media_dsp.simple_idct = pacc_v5_simple_idct_asm;
    g_v5_media_dsp.simple_idct_put = pacc_v5_simple_idct_put_asm;
    g_v5_media_dsp.simple_idct_add = pacc_v5_simple_idct_add_asm;
    g_v5_media_dsp.add_pixels_clamped = pacc_v5_add_pixels_clamped_asm;
    /* Retain FFmpeg's C window until an ARMv5TE port is bit-exact verified. */
    g_v5_media_dsp.mpadsp_apply_window_fixed = NULL;
    g_v5_vtable.abi_version              = POSITRON_ACCEL_ABI_VERSION;
    g_v5_vtable.struct_size              = (unsigned int) sizeof(PositronAccelVTable);
    g_v5_vtable.mpi_mul_hlp              = pacc_v5_mpi_mul_hlp_asm;
    g_v5_vtable.sha256_process           = pacc_c_sha256_process;
    g_v5_vtable.aes_ecb_encrypt          = pacc_c_aes_ecb_encrypt;
    g_v5_vtable.gcm_mult                 = pacc_c_gcm_mult;
    g_v5_vtable.premultiply_rgba_to_bgra = pacc_v5_premultiply_rgba_to_bgra_asm;
    g_v5_vtable.blend_premul_bgra_over   = pacc_v5_blend_premul_bgra_over_asm;
    g_v5_vtable.crc32_update             = pacc_c_crc32_update;
    g_v5_vtable.adler32_update           = pacc_c_adler32_update;
    g_v5_vtable.pcm_fltp_to_s16le        = pacc_c_pcm_fltp_to_s16le;
    g_v5_vtable.yuv420_to_rgb565         = pacc_v5_yuv420_to_rgb565;
    g_v5_vtable.media_dsp                = &g_v5_media_dsp;

    out_info->abi_version       = POSITRON_ACCEL_ABI_VERSION;
    out_info->struct_size       = (unsigned int) sizeof(PositronAccelPluginInfo);
    out_info->required_features = POSITRON_CPU_FEAT_ARMV5TE;
    out_info->backend_name      = "armv5te_asm";
    out_info->self_test         = accel_armv5te_self_test;
    out_info->vtable            = g_v5_vtable;
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void) instance;
    (void) reason;
    (void) reserved;
    return TRUE;
}
