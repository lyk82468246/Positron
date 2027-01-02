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
    g_v5_vtable.yuv420_to_rgb565         = pacc_c_yuv420_to_rgb565;
    g_v5_vtable.media_dsp                = NULL;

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
