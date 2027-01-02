/*
 * positron_accel/x86/accel_x86.c - Win32 x86 host test/reference plugin.
 *
 * Exercises the exact PositronAccel ABI v1, loader, SEH self-test, and
 * consumer DLL hooks on the Win32 development host.
 */
#include <windows.h>

#include "../../compat/positron_accel_abi.h"
#include "../common/accel_kernels_c.h"

static PositronAccelVTable g_x86_vtable;

static int accel_x86_self_test(void)
{
    return pacc_verify_vtable_golden(&g_x86_vtable);
}

int positron_accel_query(PositronAccelPluginInfo *out_info)
{
    if (out_info == NULL) {
        return 0;
    }
    g_x86_vtable.abi_version              = POSITRON_ACCEL_ABI_VERSION;
    g_x86_vtable.struct_size              = (unsigned int) sizeof(PositronAccelVTable);
    g_x86_vtable.mpi_mul_hlp              = pacc_c_mpi_mul_hlp;
    g_x86_vtable.sha256_process           = pacc_c_sha256_process;
    g_x86_vtable.aes_ecb_encrypt          = pacc_c_aes_ecb_encrypt;
    g_x86_vtable.gcm_mult                 = pacc_c_gcm_mult;
    g_x86_vtable.premultiply_rgba_to_bgra = pacc_c_premultiply_rgba_to_bgra;
    g_x86_vtable.blend_premul_bgra_over   = pacc_c_blend_premul_bgra_over;
    g_x86_vtable.crc32_update             = pacc_c_crc32_update;
    g_x86_vtable.adler32_update           = pacc_c_adler32_update;
    g_x86_vtable.pcm_fltp_to_s16le        = pacc_c_pcm_fltp_to_s16le;
    g_x86_vtable.yuv420_to_rgb565         = pacc_c_yuv420_to_rgb565;
    g_x86_vtable.media_dsp                = NULL;

    out_info->abi_version       = POSITRON_ACCEL_ABI_VERSION;
    out_info->struct_size       = (unsigned int) sizeof(PositronAccelPluginInfo);
    out_info->required_features = POSITRON_CPU_FEAT_X86_SSE2;
    out_info->backend_name      = "x86_host_accel";
    out_info->self_test         = accel_x86_self_test;
    out_info->vtable            = g_x86_vtable;
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void) instance;
    (void) reason;
    (void) reserved;
    return TRUE;
}
