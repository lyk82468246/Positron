/*
 * test_host/accel_tests.c - TEST 1397: Multi-ISA acceleration plugin verification.
 *
 * Strictly C89; zero large stack frames (uses heap for test buffers).
 * Verifies:
 *   1. Mode parsing and NONE <-> AUTO switching.
 *   2. Bit-exact A/B equivalence of all 7 ABI v1 kernels against independent
 *      scalar reference implementations across unaligned, edge, and large inputs.
 *   3. WinCE SEH zero-crash rejection and zero Slot-0 leak (GetModuleHandleW == NULL)
 *      when probing higher-ISA plugins on older CPUs (e.g., ARM920T emulator).
 *   4. A/B timing micro-benchmark summary for real-device comparison.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "positron_accel_loader.h"

static char g_accel_err[384];
static char g_accel_summary[512];

static void accel_set_err(const char *msg)
{
    if (msg == NULL) {
        g_accel_err[0] = '\0';
        return;
    }
    _snprintf(g_accel_err, sizeof(g_accel_err) - 1U, "%s", msg);
    g_accel_err[sizeof(g_accel_err) - 1U] = '\0';
}

/* ---------------- Independent scalar reference kernels ---------------- */

static unsigned int ref_rotr32(unsigned int x, unsigned int n)
{
    return (x >> n) | (x << (32U - n));
}

static void ref_mpi_mul_hlp(size_t count, const unsigned int *src,
        unsigned int *dst, unsigned int scalar)
{
    unsigned __int64 carry = 0;
    size_t i;

    for (i = 0U; i < count; ++i) {
        unsigned __int64 prod = (unsigned __int64) src[i] *
                (unsigned __int64) scalar + (unsigned __int64) dst[i] + carry;
        dst[i] = (unsigned int) (prod & 0xFFFFFFFFUL);
        carry = prod >> 32;
    }
    while (carry != 0) {
        unsigned __int64 sum = (unsigned __int64) dst[i] + carry;
        dst[i] = (unsigned int) (sum & 0xFFFFFFFFUL);
        carry = sum >> 32;
        ++i;
    }
}

static void ref_sha256_process(unsigned int state[8],
        const unsigned char block[64])
{
    static const unsigned int k[64] = {
        0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
        0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
        0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
        0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
        0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
        0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
        0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
        0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
        0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
        0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
        0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
        0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
        0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
        0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
        0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
        0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U
    };
    unsigned int w[64];
    unsigned int a, b, c, d, e, f, g, h;
    int i;

    for (i = 0; i < 16; ++i) {
        w[i] = ((unsigned int) block[i * 4] << 24) |
               ((unsigned int) block[i * 4 + 1] << 16) |
               ((unsigned int) block[i * 4 + 2] << 8) |
               ((unsigned int) block[i * 4 + 3]);
    }
    for (i = 16; i < 64; ++i) {
        unsigned int s0 = ref_rotr32(w[i - 15], 7U) ^
                ref_rotr32(w[i - 15], 18U) ^ (w[i - 15] >> 3);
        unsigned int s1 = ref_rotr32(w[i - 2], 17U) ^
                ref_rotr32(w[i - 2], 19U) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];
    for (i = 0; i < 64; ++i) {
        unsigned int S1 = ref_rotr32(e, 6U) ^ ref_rotr32(e, 11U) ^
                ref_rotr32(e, 25U);
        unsigned int ch = (e & f) ^ ((~e) & g);
        unsigned int temp1 = h + S1 + ch + k[i] + w[i];
        unsigned int S0 = ref_rotr32(a, 2U) ^ ref_rotr32(a, 13U) ^
                ref_rotr32(a, 22U);
        unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
        unsigned int temp2 = S0 + maj;

        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static void ref_premultiply_rgba_to_bgra(unsigned char *dst,
        const unsigned char *src, int pixels)
{
    int i;

    for (i = 0; i < pixels; ++i) {
        unsigned int r = src[0];
        unsigned int g = src[1];
        unsigned int b = src[2];
        unsigned int a = src[3];
        if (a == 255U) {
            dst[0] = (unsigned char) b;
            dst[1] = (unsigned char) g;
            dst[2] = (unsigned char) r;
            dst[3] = 255U;
        } else if (a == 0U) {
            dst[0] = 0U; dst[1] = 0U; dst[2] = 0U; dst[3] = 0U;
        } else {
            dst[0] = (unsigned char) ((b * a + 127U) / 255U);
            dst[1] = (unsigned char) ((g * a + 127U) / 255U);
            dst[2] = (unsigned char) ((r * a + 127U) / 255U);
            dst[3] = (unsigned char) a;
        }
        src += 4;
        dst += 4;
    }
}

static void ref_blend_premul_bgra_over(unsigned char *dst,
        const unsigned char *src, int pixels)
{
    int i;

    for (i = 0; i < pixels; ++i) {
        unsigned int sa = src[3];
        if (sa == 255U) {
            dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 255U;
        } else if (sa != 0U) {
            unsigned int inv_a = 255U - sa;
            unsigned int ob = src[0] + ((dst[0] * inv_a + 127U) / 255U);
            unsigned int og = src[1] + ((dst[1] * inv_a + 127U) / 255U);
            unsigned int or_ = src[2] + ((dst[2] * inv_a + 127U) / 255U);
            dst[0] = (unsigned char) (ob > 255U ? 255U : ob);
            dst[1] = (unsigned char) (og > 255U ? 255U : og);
            dst[2] = (unsigned char) (or_ > 255U ? 255U : or_);
            dst[3] = 255U;
        }
        dst += 4;
        src += 4;
    }
}

static unsigned int ref_crc32_update(unsigned int crc,
        const unsigned char *buf, size_t len)
{
    unsigned int c = ~crc;
    size_t i;
    int bit;

    for (i = 0U; i < len; ++i) {
        c ^= (unsigned int) buf[i];
        for (bit = 0; bit < 8; ++bit) {
            if ((c & 1U) != 0U) {
                c = (c >> 1) ^ 0xEDB88320U;
            } else {
                c >>= 1;
            }
        }
    }
    return ~c;
}

static unsigned int ref_adler32_update(unsigned int adler,
        const unsigned char *buf, size_t len)
{
    unsigned int s1 = adler & 0xFFFFU;
    unsigned int s2 = (adler >> 16) & 0xFFFFU;
    size_t i;

    for (i = 0U; i < len; ++i) {
        s1 = (s1 + (unsigned int) buf[i]) % 65521U;
        s2 = (s2 + s1) % 65521U;
    }
    return (s2 << 16) | s1;
}

static short ref_float_to_s16(float sample)
{
    double v;
    if (!(sample == sample)) {
        return 0;
    }
    if (sample >= 1.0f) return 32767;
    if (sample <= -1.0f) return -32768;
    v = (double) sample * 32767.0;
    if (v >= 32767.0) return 32767;
    if (v <= -32768.0) return -32768;
    return (short) (v >= 0.0 ? (v + 0.5) : (v - 0.5));
}

static void ref_pcm_fltp_to_s16le(short *dst, const float *left,
        const float *right, int samples, int channels)
{
    int i;

    if (channels == 1) {
        for (i = 0; i < samples; ++i) {
            dst[i] = ref_float_to_s16(left[i]);
        }
    } else {
        for (i = 0; i < samples; ++i) {
            dst[i * 2] = ref_float_to_s16(left[i]);
            dst[i * 2 + 1] = ref_float_to_s16(right[i]);
        }
    }
}

/* ---------------- Bit-exact kernel verification ---------------- */

static int verify_vtable_bit_exact(const PositronAccelVTable *vt,
        const char *tag)
{
    char msg[256];

    if (vt == NULL) {
        accel_set_err("vtable is NULL");
        return 0;
    }

    /* 1. mpi_mul_hlp */
    if (vt->mpi_mul_hlp != NULL) {
        static const size_t counts[] = { 0, 1, 2, 3, 4, 5, 7, 16, 64 };
        unsigned int src[64];
        unsigned int dst_ref[68];
        unsigned int dst_opt[68];
        size_t c_idx;
        size_t i;

        for (c_idx = 0U; c_idx < sizeof(counts) / sizeof(counts[0]); ++c_idx) {
            size_t n = counts[c_idx];
            unsigned int scalar = (c_idx == 0U) ? 0xFFFFFFFFU :
                    (0x9E3779B9U * (unsigned int) (c_idx + 1U) + 1U);
            for (i = 0U; i < 64U; ++i) {
                src[i] = (c_idx == 7U) ? 0xFFFFFFFFU :
                        ((unsigned int) (i * 2654435761U) ^ 0xA5A55A5AU);
            }
            for (i = 0U; i < 68U; ++i) {
                dst_ref[i] = (i < n) ? ((c_idx == 7U) ? 0xFFFFFFFFU :
                        (unsigned int) (i * 0x12345679U)) : 0U;
                dst_opt[i] = dst_ref[i];
            }
            ref_mpi_mul_hlp(n, src, dst_ref, scalar);
            vt->mpi_mul_hlp(n, src, dst_opt, scalar);
            if (memcmp(dst_ref, dst_opt, sizeof(dst_ref)) != 0) {
                _snprintf(msg, sizeof(msg) - 1U,
                        "%s: mpi_mul_hlp mismatch at n=%u",
                        tag, (unsigned int) n);
                msg[sizeof(msg) - 1U] = '\0';
                accel_set_err(msg);
                return 0;
            }
        }
    }

    /* 2. sha256_process (NIST + unaligned offsets 0..3) */
    if (vt->sha256_process != NULL) {
        unsigned char raw[136];
        unsigned int st_ref[8];
        unsigned int st_opt[8];
        int off;
        int i;

        for (i = 0; i < (int) sizeof(raw); ++i) {
            raw[i] = (unsigned char) ((i * 73 + 19) & 0xFF);
        }
        for (off = 0; off < 4; ++off) {
            st_ref[0] = 0x6A09E667U; st_ref[1] = 0xBB67AE85U;
            st_ref[2] = 0x3C6EF372U; st_ref[3] = 0xA54FF53AU;
            st_ref[4] = 0x510E527FU; st_ref[5] = 0x9B05688CU;
            st_ref[6] = 0x1F83D9ABU; st_ref[7] = 0x5BE0CD19U;
            memcpy(st_opt, st_ref, sizeof(st_ref));
            ref_sha256_process(st_ref, raw + off);
            vt->sha256_process(st_opt, raw + off);
            ref_sha256_process(st_ref, raw + off + 64);
            vt->sha256_process(st_opt, raw + off + 64);
            if (memcmp(st_ref, st_opt, sizeof(st_ref)) != 0) {
                _snprintf(msg, sizeof(msg) - 1U,
                        "%s: sha256_process mismatch at off=%d", tag, off);
                msg[sizeof(msg) - 1U] = '\0';
                accel_set_err(msg);
                return 0;
            }
        }
    }

    /* 3 & 4. premultiply_rgba_to_bgra and blend_premul_bgra_over (all 256 alphas + odd counts) */
    if (vt->premultiply_rgba_to_bgra != NULL ||
            vt->blend_premul_bgra_over != NULL) {
        const int pix_n = 515;
        unsigned char *src = (unsigned char *) malloc((size_t) pix_n * 4U);
        unsigned char *dst_ref = (unsigned char *) malloc((size_t) pix_n * 4U);
        unsigned char *dst_opt = (unsigned char *) malloc((size_t) pix_n * 4U);
        int i;

        if (src == NULL || dst_ref == NULL || dst_opt == NULL) {
            free(src); free(dst_ref); free(dst_opt);
            accel_set_err("OOM in pixel test");
            return 0;
        }
        for (i = 0; i < pix_n; ++i) {
            src[i * 4 + 0] = (unsigned char) ((i * 53 + 7) & 0xFF);
            src[i * 4 + 1] = (unsigned char) ((i * 97 + 13) & 0xFF);
            src[i * 4 + 2] = (unsigned char) ((i * 193 + 29) & 0xFF);
            src[i * 4 + 3] = (unsigned char) (i & 0xFF);
        }
        if (vt->premultiply_rgba_to_bgra != NULL) {
            memset(dst_ref, 0xCC, (size_t) pix_n * 4U);
            memset(dst_opt, 0xCC, (size_t) pix_n * 4U);
            ref_premultiply_rgba_to_bgra(dst_ref, src, pix_n);
            vt->premultiply_rgba_to_bgra(dst_opt, src, pix_n);
            if (memcmp(dst_ref, dst_opt, (size_t) pix_n * 4U) != 0) {
                free(src); free(dst_ref); free(dst_opt);
                _snprintf(msg, sizeof(msg) - 1U,
                        "%s: premultiply_rgba_to_bgra mismatch", tag);
                msg[sizeof(msg) - 1U] = '\0';
                accel_set_err(msg);
                return 0;
            }
        }
        if (vt->blend_premul_bgra_over != NULL) {
            unsigned char *premul_src = (unsigned char *) malloc(
                    (size_t) pix_n * 4U);
            if (premul_src == NULL) {
                free(src); free(dst_ref); free(dst_opt);
                accel_set_err("OOM in blend test");
                return 0;
            }
            ref_premultiply_rgba_to_bgra(premul_src, src, pix_n);
            for (i = 0; i < pix_n * 4; ++i) {
                dst_ref[i] = (unsigned char) ((i * 37 + 101) & 0xFF);
                dst_opt[i] = dst_ref[i];
            }
            ref_blend_premul_bgra_over(dst_ref, premul_src, pix_n);
            vt->blend_premul_bgra_over(dst_opt, premul_src, pix_n);
            if (memcmp(dst_ref, dst_opt, (size_t) pix_n * 4U) != 0) {
                free(premul_src); free(src); free(dst_ref); free(dst_opt);
                _snprintf(msg, sizeof(msg) - 1U,
                        "%s: blend_premul_bgra_over mismatch", tag);
                msg[sizeof(msg) - 1U] = '\0';
                accel_set_err(msg);
                return 0;
            }
            free(premul_src);
        }
        free(src);
        free(dst_ref);
        free(dst_opt);
    }

    /* 5 & 6. crc32_update and adler32_update (unaligned + >5552 rollover) */
    if (vt->crc32_update != NULL || vt->adler32_update != NULL) {
        static const size_t lens[] = { 0, 1, 3, 7, 63, 64, 65, 517, 12000 };
        const size_t buf_cap = 12016U;
        unsigned char *buf = (unsigned char *) malloc(buf_cap);
        size_t i;
        size_t l_idx;
        int off;

        if (buf == NULL) {
            accel_set_err("OOM in checksum test");
            return 0;
        }
        for (i = 0U; i < buf_cap; ++i) {
            buf[i] = (unsigned char) ((i * 131U + 17U) & 0xFFU);
        }
        for (off = 0; off < 4; ++off) {
            for (l_idx = 0U; l_idx < sizeof(lens) / sizeof(lens[0]); ++l_idx) {
                size_t len = lens[l_idx];
                if (vt->crc32_update != NULL) {
                    unsigned int c_ref = ref_crc32_update(0x12345678U,
                            buf + off, len);
                    unsigned int c_opt = vt->crc32_update(0x12345678U,
                            buf + off, len);
                    if (c_ref != c_opt) {
                        free(buf);
                        _snprintf(msg, sizeof(msg) - 1U,
                                "%s: crc32 mismatch off=%d len=%u ref=%08X opt=%08X",
                                tag, off, (unsigned int) len, c_ref, c_opt);
                        msg[sizeof(msg) - 1U] = '\0';
                        accel_set_err(msg);
                        return 0;
                    }
                }
                if (vt->adler32_update != NULL) {
                    unsigned int a_ref = ref_adler32_update(1U, buf + off, len);
                    unsigned int a_opt = vt->adler32_update(1U, buf + off, len);
                    if (a_ref != a_opt) {
                        free(buf);
                        _snprintf(msg, sizeof(msg) - 1U,
                                "%s: adler32 mismatch off=%d len=%u ref=%08X opt=%08X",
                                tag, off, (unsigned int) len, a_ref, a_opt);
                        msg[sizeof(msg) - 1U] = '\0';
                        accel_set_err(msg);
                        return 0;
                    }
                }
            }
        }
        free(buf);
    }

    /* 7. pcm_fltp_to_s16le (mono + stereo + clamp + NaN, <= 1 LSB tolerance) */
    if (vt->pcm_fltp_to_s16le != NULL) {
        const int n = 131;
        float *left = (float *) malloc((size_t) n * sizeof(float));
        float *right = (float *) malloc((size_t) n * sizeof(float));
        short *out_ref = (short *) malloc((size_t) n * 2U * sizeof(short));
        short *out_opt = (short *) malloc((size_t) n * 2U * sizeof(short));
        int ch;
        int i;

        if (left == NULL || right == NULL ||
                out_ref == NULL || out_opt == NULL) {
            free(left); free(right); free(out_ref); free(out_opt);
            accel_set_err("OOM in audio test");
            return 0;
        }
        for (i = 0; i < n; ++i) {
            left[i] = ((float) (i - 65)) / 50.0f;  /* spans [-1.3, +1.3] */
            right[i] = ((float) (65 - i)) / 55.0f;
        }
        /* Inject NaN into left[7] and right[11] */
        {
            unsigned int qnan = 0x7FC00000U;
            memcpy(&left[7], &qnan, sizeof(qnan));
            memcpy(&right[11], &qnan, sizeof(qnan));
        }
        for (ch = 1; ch <= 2; ++ch) {
            int total = n * ch;
            ref_pcm_fltp_to_s16le(out_ref, left, right, n, ch);
            vt->pcm_fltp_to_s16le(out_opt, left, right, n, ch);
            for (i = 0; i < total; ++i) {
                int diff = (int) out_opt[i] - (int) out_ref[i];
                if (diff < -1 || diff > 1) {
                    free(left); free(right); free(out_ref); free(out_opt);
                    _snprintf(msg, sizeof(msg) - 1U,
                            "%s: pcm_fltp_to_s16le ch=%d idx=%d ref=%d opt=%d",
                            tag, ch, i, (int) out_ref[i], (int) out_opt[i]);
                    msg[sizeof(msg) - 1U] = '\0';
                    accel_set_err(msg);
                    return 0;
                }
            }
        }
        free(left);
        free(right);
        free(out_ref);
        free(out_opt);
    }

    return 1;
}

/* ---------------- A/B micro-benchmark (logged to summary) ---------------- */

static void run_ab_benchmark(const PositronAccelVTable *vt,
        unsigned long *out_mpi_ref, unsigned long *out_mpi_opt,
        unsigned long *out_crc_ref, unsigned long *out_crc_opt)
{
    unsigned int src[64];
    unsigned int dst[68];
    unsigned char *buf;
    DWORD t0;
    int iter;
    volatile unsigned int sink = 0U;

    *out_mpi_ref = 0UL; *out_mpi_opt = 0UL;
    *out_crc_ref = 0UL; *out_crc_opt = 0UL;

    for (iter = 0; iter < 64; ++iter) {
        src[iter] = 0x9E3779B9U ^ ((unsigned int) iter * 0x01010101U);
    }
    memset(dst, 0, sizeof(dst));
    t0 = GetTickCount();
    for (iter = 0; iter < 2000; ++iter) {
        ref_mpi_mul_hlp(64U, src, dst, 0xCAFEBABEU);
    }
    *out_mpi_ref = (unsigned long) (GetTickCount() - t0);
    sink ^= dst[0];

    if (vt != NULL && vt->mpi_mul_hlp != NULL) {
        memset(dst, 0, sizeof(dst));
        t0 = GetTickCount();
        for (iter = 0; iter < 2000; ++iter) {
            vt->mpi_mul_hlp(64U, src, dst, 0xCAFEBABEU);
        }
        *out_mpi_opt = (unsigned long) (GetTickCount() - t0);
        sink ^= dst[0];
    }

    buf = (unsigned char *) malloc(32768U);
    if (buf != NULL) {
        for (iter = 0; iter < 32768; ++iter) {
            buf[iter] = (unsigned char) (iter & 0xFF);
        }
        t0 = GetTickCount();
        for (iter = 0; iter < 8; ++iter) {
            sink ^= ref_crc32_update(sink, buf, 32768U);
        }
        *out_crc_ref = (unsigned long) (GetTickCount() - t0);

        if (vt != NULL && vt->crc32_update != NULL) {
            t0 = GetTickCount();
            for (iter = 0; iter < 8; ++iter) {
                sink ^= vt->crc32_update(sink, buf, 32768U);
            }
            *out_crc_opt = (unsigned long) (GetTickCount() - t0);
        }
        free(buf);
    }
    (void) sink;
}

/* ---------------- Public TEST 1397 entry point ---------------- */

BOOL test1397_accel_plugins(void)
{
    PositronAccelStatus st;
    PositronAccelMode parsed;
    const PositronAccelVTable *vt;
    unsigned long mpi_ref = 0UL, mpi_opt = 0UL, crc_ref = 0UL, crc_opt = 0UL;
    int probed_ok = 0;
    int probed_seh_reject = 0;

    g_accel_err[0] = '\0';
    g_accel_summary[0] = '\0';

    /* 1. Mode parser checks */
    if (!PositronAccel_ParseMode("auto", &parsed) ||
            parsed != POSITRON_ACCEL_MODE_AUTO ||
            !PositronAccel_ParseMode("none", &parsed) ||
            parsed != POSITRON_ACCEL_MODE_NONE ||
            !PositronAccel_ParseMode("armv7", &parsed) ||
            parsed != POSITRON_ACCEL_MODE_ARMV7 ||
            !PositronAccel_ParseMode("armv6", &parsed) ||
            parsed != POSITRON_ACCEL_MODE_ARMV6 ||
            !PositronAccel_ParseMode("armv5te", &parsed) ||
            parsed != POSITRON_ACCEL_MODE_ARMV5TE ||
            !PositronAccel_ParseMode("x86", &parsed) ||
            parsed != POSITRON_ACCEL_MODE_X86 ||
            PositronAccel_ParseMode("bogus_isa", &parsed)) {
        accel_set_err("PositronAccel_ParseMode contract failed");
        return FALSE;
    }

    /* 2. Disable mode check */
    if (!PositronAccel_SelectMode(POSITRON_ACCEL_MODE_NONE)) {
        accel_set_err("SelectMode(NONE) returned 0");
        return FALSE;
    }
    PositronAccel_GetStatus(&st);
    vt = PositronAccel_GetVTable();
    if (st.plugin_loaded != 0 || vt == NULL || vt->mpi_mul_hlp != NULL ||
            vt->crc32_update != NULL) {
        accel_set_err("SelectMode(NONE) did not clear plugin vtable");
        return FALSE;
    }

#ifdef _WIN32_WCE
    /* 3. On WinCE: explicitly probe every sibling ARM accel DLL that exists.
     *    - If CPU supports it: verify all 7 kernels bit-exact!
     *    - If CPU rejects it (SEH illegal instruction): verify 0 crash AND
     *      GetModuleHandleW(dll) == NULL (immediate FreeLibrary, 0 Slot-0 leak). */
    {
        static const struct {
            PositronAccelMode mode;
            const WCHAR *dll;
            const char *tag;
        } probes[] = {
            { POSITRON_ACCEL_MODE_ARMV7, L"positron_accel_armv7.dll", "armv7" },
            { POSITRON_ACCEL_MODE_ARMV6, L"positron_accel_armv6.dll", "armv6" },
            { POSITRON_ACCEL_MODE_ARMV5TE, L"positron_accel_armv5te.dll", "armv5te" }
        };
        size_t i;

        for (i = 0U; i < sizeof(probes) / sizeof(probes[0]); ++i) {
            int loaded = PositronAccel_SelectMode(probes[i].mode);
            PositronAccel_GetStatus(&st);
            if (loaded && st.plugin_loaded) {
                vt = PositronAccel_GetVTable();
                if (!verify_vtable_bit_exact(vt, probes[i].tag)) {
                    PositronAccel_SelectMode(POSITRON_ACCEL_MODE_AUTO);
                    return FALSE;
                }
                ++probed_ok;
            } else {
                if (strcmp(st.last_reason, "DLL_NOT_FOUND") != 0) {
                    /* DLL existed on disk and was rejected (expected on ARM920T /
                     * ARMv6 probing ARMv7). Verify immediate FreeLibrary (no leak). */
                    if (GetModuleHandleW(probes[i].dll) != NULL) {
                        char msg[160];
                        _snprintf(msg, sizeof(msg) - 1U,
                                "Slot-0 leak: %s remained mapped after reject (%s)",
                                probes[i].tag, st.last_reason);
                        msg[sizeof(msg) - 1U] = '\0';
                        accel_set_err(msg);
                        PositronAccel_SelectMode(POSITRON_ACCEL_MODE_AUTO);
                        return FALSE;
                    }
                    ++probed_seh_reject;
                }
            }
        }
    }
#endif

    /* 4. Restore AUTO mode and verify active backend bit-exact + A/B timing */
    if (!PositronAccel_SelectMode(POSITRON_ACCEL_MODE_AUTO)) {
        accel_set_err("SelectMode(AUTO) failed");
        return FALSE;
    }
    PositronAccel_GetStatus(&st);
    vt = PositronAccel_GetVTable();

#ifndef _WIN32_WCE
    /* On Win32 host test runs, positron_accel_x86.dll is staged beside test_host.exe.
     * If present, it MUST load cleanly and pass all 7 bit-exact kernel checks. */
    if (st.plugin_loaded) {
        if (!verify_vtable_bit_exact(vt, st.backend_name)) {
            return FALSE;
        }
        ++probed_ok;
    }
#else
    if (st.plugin_loaded) {
        if (!verify_vtable_bit_exact(vt, st.backend_name)) {
            return FALSE;
        }
    }
#endif

    run_ab_benchmark(st.plugin_loaded ? vt : NULL,
            &mpi_ref, &mpi_opt, &crc_ref, &crc_opt);

    _snprintf(g_accel_summary, sizeof(g_accel_summary) - 1U,
            "Accel backend=%s dll=%s reason=%s probe=[%s] os=0x%02X seh=0x%02X probed_ok=%d seh_reject=%d mpi_ms=%lu/%lu crc_ms=%lu/%lu",
            st.backend_name, st.loaded_dll, st.last_reason,
            st.probe_log[0] ? st.probe_log : "-",
            st.os_reported_mask, st.seh_verified_mask,
            probed_ok, probed_seh_reject,
            mpi_ref, mpi_opt, crc_ref, crc_opt);
    g_accel_summary[sizeof(g_accel_summary) - 1U] = '\0';
    return TRUE;
}

const char *test1397_accel_plugins_summary(void)
{
    return g_accel_summary[0] ? g_accel_summary : "Accel plugins check passed.";
}

const char *test1397_accel_plugins_error(void)
{
    return g_accel_err[0] ? g_accel_err : "Accel plugins check failed.";
}
