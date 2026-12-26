/*
 * compat/positron_accel_abi.h - Pure C89 multi-ISA acceleration plugin ABI v1.
 *
 * Shared across VS2008 MSVC (ARMV4I / Win32) and CeGCC (ARMv6 / ARMv7-A).
 * Rules:
 *   - Zero <windows.h> dependency so CeGCC -nostdlib builds stay clean.
 *   - All kernel arguments across the DLL boundary MUST be integers or raw
 *     pointers (NEVER pass float/double or C++ objects by value).
 *   - Any kernel pointer in PositronAccelVTable may be NULL; consumers fall
 *     back transparently to their built-in ARMV4I C baseline.
 */
#ifndef POSITRON_ACCEL_ABI_H
#define POSITRON_ACCEL_ABI_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define POSITRON_ACCEL_ABI_VERSION 1U
#define POSITRON_ACCEL_QUERY_EXPORT "positron_accel_query"

/* CPU / ISA feature bitmask (OS-reported and SEH-verified tracked separately). */
#define POSITRON_CPU_FEAT_ARMV5TE   (1U << 0)  /* SMULBB/SMLABB/CLZ/UMLAL/PLD */
#define POSITRON_CPU_FEAT_ARMV6     (1U << 1)  /* UMAAL/SMLAD/UXTB16/REV/USAD8/SSAT */
#define POSITRON_CPU_FEAT_ARMV7     (1U << 2)  /* ARMv7-A + RBIT/UBFX */
#define POSITRON_CPU_FEAT_VFPV2     (1U << 3)  /* VFPv2 d0-d15 (VFP11) */
#define POSITRON_CPU_FEAT_VFPV3_D16 (1U << 4)  /* VFPv3-D16 d0-d15 ONLY */
#define POSITRON_CPU_FEAT_NEON_D16  (1U << 5)  /* Reserved: Q0-Q7 (d0-d15) only */
#define POSITRON_CPU_FEAT_X86_SSE2  (1U << 8)  /* Win32 desktop test/host */

/* Domain A: TLS crypto (Mbed TLS 2.16.12) */
typedef void (*positron_mpi_mul_hlp_fn)(
        size_t count,
        const unsigned int *src,
        unsigned int *dst,
        unsigned int scalar);

typedef void (*positron_sha256_process_fn)(
        unsigned int state[8],
        const unsigned char block[64]);

typedef void (*positron_aes_ecb_encrypt_fn)(
        const unsigned int *rk,
        int nr,
        const unsigned char input[16],
        unsigned char output[16]);

typedef void (*positron_gcm_mult_fn)(
        const unsigned int hh_u32[32],
        const unsigned int hl_u32[32],
        const unsigned char x[16],
        unsigned char output[16]);

/* Domain B: Image pixel compositing & premultiply (positron_image) */
typedef void (*positron_premultiply_rgba_bgra_fn)(
        unsigned char *dst_bgra,
        const unsigned char *src_rgba,
        int pixel_count);

typedef void (*positron_blend_premul_bgra_fn)(
        unsigned char *dst_bgra,
        const unsigned char *src_bgra,
        int pixel_count);

/* Domain C: Compression / checksum (positron_archive & positron_http miniz) */
typedef unsigned int (*positron_crc32_update_fn)(
        unsigned int crc,
        const unsigned char *buf,
        size_t len);

typedef unsigned int (*positron_adler32_update_fn)(
        unsigned int adler,
        const unsigned char *buf,
        size_t len);

/* Domain D: Media audio sample conversion (positron_media FFmpeg) */
typedef void (*positron_pcm_fltp_to_s16le_fn)(
        short *dst_interleaved,
        const float *left_plane,
        const float *right_plane,
        int samples,
        int channels);

/* Self-test probe run inside Win32 SEH (__try / __except).
 * MUST execute target ISA instructions and verify exact numeric results.
 * Returns 1 on success, 0 on failure. */
typedef int (*positron_accel_self_test_fn)(void);

typedef struct PositronAccelVTable {
    unsigned int abi_version;
    unsigned int struct_size;
    positron_mpi_mul_hlp_fn           mpi_mul_hlp;
    positron_sha256_process_fn        sha256_process;
    positron_aes_ecb_encrypt_fn       aes_ecb_encrypt;
    positron_gcm_mult_fn              gcm_mult;
    positron_premultiply_rgba_bgra_fn premultiply_rgba_to_bgra;
    positron_blend_premul_bgra_fn     blend_premul_bgra_over;
    positron_crc32_update_fn          crc32_update;
    positron_adler32_update_fn        adler32_update;
    positron_pcm_fltp_to_s16le_fn     pcm_fltp_to_s16le;
} PositronAccelVTable;

typedef struct PositronAccelPluginInfo {
    unsigned int abi_version;
    unsigned int struct_size;
    unsigned int required_features;
    const char *backend_name;
    positron_accel_self_test_fn self_test;
    PositronAccelVTable vtable;
} PositronAccelPluginInfo;

/* Single exported C entry point of every positron_accel_*.dll plugin.
 * Returns 1 on success, 0 on failure. */
typedef int (*positron_accel_query_fn)(PositronAccelPluginInfo *out_info);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_ACCEL_ABI_H */
