/*
 * positron_accel/cegcc/accel_armv7.c - CeGCC ARMv7-A (Cortex-A8 / Scorpion) plugin.
 *
 * Targets TI AM3715/OMAP3 Cortex-A8 (PA692), Qualcomm QSD8250 Scorpion (HD2).
 * Built with -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mno-unaligned-access
 * -mword-relocations -nostdlib.
 *
 * STRICT WinCE 5.2 CONTEXT-SWITCH RULE: d0-d15 ONLY (ZERO d16-d31 / q8-q15).
 * Executes ARMv7-only RBIT in self_test() so ARMv6 devices reject cleanly via SEH.
 */
#include "accel_armv6_core.h"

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

    if (channels == 1) {
        for (i = 0; i < samples; ++i) {
            dst_interleaved[i] = pacc_v7_vfp_float_to_s16(left_plane[i]);
        }
    } else if (channels == 2) {
        for (i = 0; i < samples; ++i) {
            dst_interleaved[i * 2]     = pacc_v7_vfp_float_to_s16(left_plane[i]);
            dst_interleaved[i * 2 + 1] = pacc_v7_vfp_float_to_s16(right_plane[i]);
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
    return 1;
}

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
    g_v7_vtable.abi_version              = POSITRON_ACCEL_ABI_VERSION;
    g_v7_vtable.struct_size              = (unsigned int) sizeof(PositronAccelVTable);
    g_v7_vtable.mpi_mul_hlp              = pacc_v6_mpi_mul_hlp;
    g_v7_vtable.sha256_process           = pacc_v6_sha256_process;
    g_v7_vtable.aes_ecb_encrypt          = pacc_c_aes_ecb_encrypt;
    g_v7_vtable.gcm_mult                 = pacc_v6_gcm_mult;
    g_v7_vtable.premultiply_rgba_to_bgra = pacc_v6_premultiply_rgba_to_bgra;
    g_v7_vtable.blend_premul_bgra_over   = pacc_v6_blend_premul_bgra_over;
    g_v7_vtable.crc32_update             = pacc_c_crc32_update;
    g_v7_vtable.adler32_update           = pacc_v6_adler32_update;
    g_v7_vtable.pcm_fltp_to_s16le        = pacc_v7_pcm_fltp_to_s16le;

    out_info->abi_version       = POSITRON_ACCEL_ABI_VERSION;
    out_info->struct_size       = (unsigned int) sizeof(PositronAccelPluginInfo);
    out_info->required_features = POSITRON_CPU_FEAT_ARMV5TE |
                                  POSITRON_CPU_FEAT_ARMV6 |
                                  POSITRON_CPU_FEAT_ARMV7 |
                                  POSITRON_CPU_FEAT_VFPV3_D16;
    out_info->backend_name      = "armv7_simd_vfp3d16";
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
