/*
 * positron_accel/cegcc/accel_armv6.c - CeGCC ARMv6 (ARM11) pure-integer SIMD plugin.
 *
 * Targets Samsung S3C6410 (ARM1176JZF-S), Qualcomm MSM7201A/7225/7625 (ARM1136EJ-S).
 * Strictly vfp=0, rbit=0, -mno-unaligned-access, 0 external DLL imports.
 */
#include "accel_armv6_core.h"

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
