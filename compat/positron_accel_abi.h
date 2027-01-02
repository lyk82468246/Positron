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

/* Domain D: Media audio sample & video pixel conversion (positron_media) */
typedef void (*positron_pcm_fltp_to_s16le_fn)(
        short *dst_interleaved,
        const float *left_plane,
        const float *right_plane,
        int samples,
        int channels);

typedef void (*positron_yuv420_to_rgb565_fn)(
        unsigned short *dst_rgb565,
        int dst_stride_pixels,
        const unsigned char *y_plane,
        int y_stride,
        const unsigned char *u_plane,
        int u_stride,
        const unsigned char *v_plane,
        int v_stride,
        int width,
        int height,
        int full_range);

/* Domain D3: Optional FFmpeg 3.4 decoder DSP acceleration hooks.
 * Any member may be NULL to retain the built-in ARMV4I C implementation.
 * All float-by-value parameters use ARM softfp integer register passing
 * (r2 = IEEE-754 float bits), matching VS2008 ARMV4I and CeGCC softfp. */
#define POSITRON_MEDIA_DSP_FLAG_IDCT_PERM_NONE (1U << 0)

typedef struct PositronAccelMediaDsp {
    unsigned int struct_size;
    /* MPEG-1/2/4, H.263, MJPEG 8x8 IDCT (LIBMPEG2 unless flags say NONE) */
    void (*simple_idct)(short *block);
    void (*simple_idct_put)(unsigned char *dest, ptrdiff_t line_size, short *block);
    void (*simple_idct_add)(unsigned char *dest, ptrdiff_t line_size, short *block);
    void (*add_pixels_clamped)(const short *block, unsigned char *dest, ptrdiff_t line_size);
    /* MP2/MP3 fixed-point synthesis filterbank */
    void (*mpadsp_apply_window_fixed)(int *synth_buf, int *window,
                                      int *dither_state, short *samples,
                                      ptrdiff_t incr);
    /* H.264 8-bit 4x4 IDCT */
    void (*h264_idct_add)(unsigned char *dst, short *block, int stride);
    void (*h264_idct_dc_add)(unsigned char *dst, short *block, int stride);
    void (*h264_idct_add16)(unsigned char *dst, const int *block_offset,
                            short *block, int stride, const unsigned char *nnzc);
    void (*h264_idct_add16intra)(unsigned char *dst, const int *block_offset,
                                 short *block, int stride, const unsigned char *nnzc);
    void (*h264_idct_add8)(unsigned char **dst, const int *block_offset,
                           short *block, int stride, const unsigned char *nnzc);
    /* H.264 8-bit Chroma Motion Compensation */
    void (*put_h264_chroma_mc8)(unsigned char *dst, unsigned char *src,
                                ptrdiff_t stride, int h, int x, int y);
    void (*avg_h264_chroma_mc8)(unsigned char *dst, unsigned char *src,
                                ptrdiff_t stride, int h, int x, int y);
    void (*put_h264_chroma_mc4)(unsigned char *dst, unsigned char *src,
                                ptrdiff_t stride, int h, int x, int y);
    void (*avg_h264_chroma_mc4)(unsigned char *dst, unsigned char *src,
                                ptrdiff_t stride, int h, int x, int y);
    /* AAC-LC / Audio Float DSP */
    void (*vector_fmul)(float *dst, const float *src0, const float *src1, int len);
    void (*vector_fmac_scalar)(float *dst, const float *src, float mul, int len);
    void (*vector_fmul_scalar)(float *dst, const float *src, float mul, int len);
    void (*vector_fmul_window)(float *dst, const float *src0, const float *src1,
                               const float *win, int len);
    void (*vector_fmul_add)(float *dst, const float *src0, const float *src1,
                            const float *src2, int len);
    void (*vector_fmul_reverse)(float *dst, const float *src0, const float *src1, int len);
    void (*butterflies_float)(float *v1, float *v2, int len);
    unsigned int flags;
} PositronAccelMediaDsp;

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
    positron_yuv420_to_rgb565_fn      yuv420_to_rgb565;
    const PositronAccelMediaDsp      *media_dsp;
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
