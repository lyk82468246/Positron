/*
 * positron_accel/common/accel_kernels_c.h - Shared pure-C89 kernels & golden
 * self-test verifier for all Positron acceleration plugins (MSVC & CeGCC).
 *
 * Zero external library dependencies (works under CeGCC -nostdlib too).
 */
#ifndef POSITRON_ACCEL_KERNELS_C_H
#define POSITRON_ACCEL_KERNELS_C_H

#include "../../compat/positron_accel_abi.h"

/* Standard IEEE 802.3 CRC-32 polynomial 0xEDB88320, 4-table slicing-by-4
 * generated lazily at first call (4 KiB static BSS/DATA, zero ROM bloat). */
static unsigned int pacc_crc32_tables[4][256];
static int pacc_crc32_tables_ready = 0;

static void pacc_crc32_init_tables(void)
{
    unsigned int i;
    unsigned int k;

    if (pacc_crc32_tables_ready) {
        return;
    }
    for (i = 0; i < 256U; ++i) {
        unsigned int c = i;
        for (k = 0; k < 8U; ++k) {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        }
        pacc_crc32_tables[0][i] = c;
    }
    for (i = 0; i < 256U; ++i) {
        unsigned int c = pacc_crc32_tables[0][i];
        c = pacc_crc32_tables[0][c & 0xFFU] ^ (c >> 8);
        pacc_crc32_tables[1][i] = c;
        c = pacc_crc32_tables[0][c & 0xFFU] ^ (c >> 8);
        pacc_crc32_tables[2][i] = c;
        c = pacc_crc32_tables[0][c & 0xFFU] ^ (c >> 8);
        pacc_crc32_tables[3][i] = c;
    }
    pacc_crc32_tables_ready = 1;
}

static unsigned int pacc_c_crc32_update(unsigned int crc,
        const unsigned char *buf, size_t len)
{
    unsigned int c;

    if (buf == NULL) {
        return 0U;
    }
    if (!pacc_crc32_tables_ready) {
        pacc_crc32_init_tables();
    }
    c = ~crc;
    /* Align to 4-byte boundary so every 32-bit load is strictly aligned
     * (mandatory for ARMv6 CP15 A=1 strict alignment!). */
    while (len > 0U && (((size_t) buf) & 3U) != 0U) {
        c = pacc_crc32_tables[0][(c ^ *buf++) & 0xFFU] ^ (c >> 8);
        --len;
    }
    while (len >= 4U) {
        unsigned int word = *(const unsigned int *) (const void *) buf;
        c ^= word;
        c = pacc_crc32_tables[3][c & 0xFFU] ^
            pacc_crc32_tables[2][(c >> 8) & 0xFFU] ^
            pacc_crc32_tables[1][(c >> 16) & 0xFFU] ^
            pacc_crc32_tables[0][(c >> 24) & 0xFFU];
        buf += 4;
        len -= 4U;
    }
    while (len > 0U) {
        c = pacc_crc32_tables[0][(c ^ *buf++) & 0xFFU] ^ (c >> 8);
        --len;
    }
    return ~c;
}

static unsigned int pacc_c_adler32_update(unsigned int adler,
        const unsigned char *buf, size_t len)
{
    unsigned int s1;
    unsigned int s2;

    if (buf == NULL) {
        return 1U;
    }
    s1 = adler & 0xFFFFU;
    s2 = (adler >> 16) & 0xFFFFU;
    while (len > 0U) {
        size_t chunk = (len > 5552U) ? 5552U : len;
        len -= chunk;
        while (chunk >= 8U) {
            s1 += buf[0]; s2 += s1;
            s1 += buf[1]; s2 += s1;
            s1 += buf[2]; s2 += s1;
            s1 += buf[3]; s2 += s1;
            s1 += buf[4]; s2 += s1;
            s1 += buf[5]; s2 += s1;
            s1 += buf[6]; s2 += s1;
            s1 += buf[7]; s2 += s1;
            buf += 8;
            chunk -= 8U;
        }
        while (chunk > 0U) {
            s1 += *buf++;
            s2 += s1;
            --chunk;
        }
        s1 %= 65521U;
        s2 %= 65521U;
    }
    return (s2 << 16) | s1;
}

static void pacc_c_premultiply_rgba_to_bgra(unsigned char *dst_bgra,
        const unsigned char *src_rgba, int pixel_count)
{
    int i;

    for (i = 0; i < pixel_count; ++i) {
        unsigned int a = src_rgba[3];
        if (a == 0U) {
            dst_bgra[0] = 0;
            dst_bgra[1] = 0;
            dst_bgra[2] = 0;
            dst_bgra[3] = 0;
        } else if (a == 255U) {
            dst_bgra[0] = src_rgba[2];
            dst_bgra[1] = src_rgba[1];
            dst_bgra[2] = src_rgba[0];
            dst_bgra[3] = 255;
        } else {
            unsigned int tb = (unsigned int) src_rgba[2] * a + 128U;
            unsigned int tg = (unsigned int) src_rgba[1] * a + 128U;
            unsigned int tr = (unsigned int) src_rgba[0] * a + 128U;
            dst_bgra[0] = (unsigned char) ((tb + (tb >> 8)) >> 8);
            dst_bgra[1] = (unsigned char) ((tg + (tg >> 8)) >> 8);
            dst_bgra[2] = (unsigned char) ((tr + (tr >> 8)) >> 8);
            dst_bgra[3] = (unsigned char) a;
        }
        src_rgba += 4;
        dst_bgra += 4;
    }
}

static void pacc_c_blend_premul_bgra_over(unsigned char *dst_bgra,
        const unsigned char *src_bgra, int pixel_count)
{
    int i;

    for (i = 0; i < pixel_count; ++i) {
        unsigned int sa = src_bgra[3];
        if (sa == 255U) {
            dst_bgra[0] = src_bgra[0];
            dst_bgra[1] = src_bgra[1];
            dst_bgra[2] = src_bgra[2];
            dst_bgra[3] = 255;
        } else if (sa != 0U) {
            unsigned int inv = 255U - sa;
            unsigned int db = (unsigned int) dst_bgra[0] * inv + 128U;
            unsigned int dg = (unsigned int) dst_bgra[1] * inv + 128U;
            unsigned int dr = (unsigned int) dst_bgra[2] * inv + 128U;
            unsigned int b = (unsigned int) src_bgra[0] + ((db + (db >> 8)) >> 8);
            unsigned int g = (unsigned int) src_bgra[1] + ((dg + (dg >> 8)) >> 8);
            unsigned int r = (unsigned int) src_bgra[2] + ((dr + (dr >> 8)) >> 8);
            dst_bgra[0] = (unsigned char) (b > 255U ? 255U : b);
            dst_bgra[1] = (unsigned char) (g > 255U ? 255U : g);
            dst_bgra[2] = (unsigned char) (r > 255U ? 255U : r);
            dst_bgra[3] = 255;
        }
        src_bgra += 4;
        dst_bgra += 4;
    }
}

static void pacc_c_mpi_mul_hlp(size_t count, const unsigned int *src,
        unsigned int *dst, unsigned int scalar)
{
    unsigned int carry = 0U;
    size_t i;

    for (i = 0; i < count; ++i) {
        unsigned int s = src[i];
        unsigned int d = dst[i];
#ifdef _MSC_VER
        unsigned __int64 prod = (unsigned __int64) s * (unsigned __int64) scalar +
                (unsigned __int64) d + (unsigned __int64) carry;
        dst[i] = (unsigned int) (prod & 0xFFFFFFFFUI64);
        carry = (unsigned int) (prod >> 32);
#else
        unsigned long long prod = (unsigned long long) s * (unsigned long long) scalar +
                (unsigned long long) d + (unsigned long long) carry;
        dst[i] = (unsigned int) (prod & 0xFFFFFFFFULL);
        carry = (unsigned int) (prod >> 32);
#endif
    }
    while (carry != 0U) {
        unsigned int d = dst[count] + carry;
        carry = (d < carry) ? 1U : 0U;
        dst[count] = d;
        ++count;
    }
}

static const unsigned int pacc_sha256_k[64] = {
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

#define PACC_ROTR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void pacc_c_sha256_process(unsigned int state[8],
        const unsigned char block[64])
{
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
        unsigned int s0 = PACC_ROTR32(w[i - 15], 7) ^
                PACC_ROTR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        unsigned int s1 = PACC_ROTR32(w[i - 2], 17) ^
                PACC_ROTR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (i = 0; i < 64; ++i) {
        unsigned int s1 = PACC_ROTR32(e, 6) ^ PACC_ROTR32(e, 11) ^
                PACC_ROTR32(e, 25);
        unsigned int ch = (e & f) ^ ((~e) & g);
        unsigned int t1 = h + s1 + ch + pacc_sha256_k[i] + w[i];
        unsigned int s0 = PACC_ROTR32(a, 2) ^ PACC_ROTR32(a, 13) ^
                PACC_ROTR32(a, 22);
        unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
        unsigned int t2 = s0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

/* Pure-integer IEEE-754 float -> S16 conversion (avoids soft-float CRT!).
 * Matches (short)(clamp(x, -1.0f, 1.0f) * 32767.0f) within <= 1 LSB. */
static short pacc_ieee754_float_to_s16(unsigned int bits)
{
    unsigned int sign = bits >> 31;
    int exp = (int) ((bits >> 23) & 0xFFU) - 127;
    unsigned int frac = bits & 0x7FFFFFU;
    unsigned int mant;
    unsigned int scaled;
    int shift;

    if (exp >= 0) {
        /* |x| >= 1.0 or Inf/NaN */
        if (exp == 128 && frac != 0U) {
            return 0; /* NaN -> silence */
        }
        return sign ? (short) -32768 : (short) 32767;
    }
    if (exp < -16) {
        return 0;
    }
    /* val = (mant * 32767) >> (23 - exp), where mant = (1<<23) | frac.
     * Since exp in [-16..-1], shift = (23 - exp) - 15 = 8 - exp in [9..24].
     * Keep product inside 32-bit unsigned: (mant >> 8) * 32767 fits in 31 bits! */
    mant = (1U << 23) | frac;
    shift = -exp; /* 1..16 */
    /* (mant * 32767) >> (23 + shift) approximated cleanly in 32-bit unsigned */
    scaled = ((mant >> (shift + 7)) * 32767U) >> 16;
    if (scaled > 32767U) {
        scaled = 32767U;
    }
    return sign ? (short) (-(int) scaled) : (short) scaled;
}

static void pacc_c_pcm_fltp_to_s16le(short *dst_interleaved,
        const float *left_plane, const float *right_plane,
        int samples, int channels)
{
    const unsigned int *lbits = (const unsigned int *) (const void *) left_plane;
    const unsigned int *rbits = (const unsigned int *) (const void *) right_plane;
    int i;

    if (channels == 1) {
        for (i = 0; i < samples; ++i) {
            dst_interleaved[i] = pacc_ieee754_float_to_s16(lbits[i]);
        }
    } else if (channels == 2) {
        for (i = 0; i < samples; ++i) {
            dst_interleaved[i * 2]     = pacc_ieee754_float_to_s16(lbits[i]);
            dst_interleaved[i * 2 + 1] = pacc_ieee754_float_to_s16(rbits[i]);
        }
    }
}

/* Golden-vector self-test executed inside SEH by every plugin.
 * Returns 1 iff every populated kernel in vt matches known golden vectors. */
static int pacc_verify_vtable_golden(const PositronAccelVTable *vt)
{
    if (vt == NULL) {
        return 0;
    }

    if (vt->mpi_mul_hlp != NULL) {
        unsigned int s[4] = { 0xFFFFFFFFU, 0x12345678U, 0x9ABCDEF0U, 0x80000001U };
        unsigned int d[6] = { 0x00000001U, 0xFEDCBA98U, 0x76543210U, 0xFFFFFFFFU, 0U, 0U };
        unsigned int ref[6] = { 0x00000001U, 0xFEDCBA98U, 0x76543210U, 0xFFFFFFFFU, 0U, 0U };
        int i;

        pacc_c_mpi_mul_hlp(4U, s, ref, 0xDEADBEEFU);
        vt->mpi_mul_hlp(4U, s, d, 0xDEADBEEFU);
        for (i = 0; i < 6; ++i) {
            if (d[i] != ref[i]) {
                return 101;
            }
        }
    }

    if (vt->sha256_process != NULL) {
        /* NIST FIPS 180-4 SHA-256("abc") single padded block. */
        unsigned int st[8] = {
            0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
            0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U
        };
        static const unsigned int expected[8] = {
            0xBA7816BFU, 0x8F01CFEAU, 0x414140DEU, 0x5DAE2223U,
            0xB00361A3U, 0x96177A9CU, 0xB410FF61U, 0xF20015ADU
        };
        unsigned char blk[64];
        int i;

        for (i = 0; i < 64; ++i) blk[i] = 0;
        blk[0] = 'a'; blk[1] = 'b'; blk[2] = 'c'; blk[3] = 0x80;
        blk[63] = 24;
        vt->sha256_process(st, blk);
        for (i = 0; i < 8; ++i) {
            if (st[i] != expected[i]) {
                return 102;
            }
        }
    }

    if (vt->premultiply_rgba_to_bgra != NULL) {
        unsigned char src[16] = {
            200, 100, 50, 128,
            10,  20,  30, 0,
            255, 127, 1,  255,
            17,  240, 99, 64
        };
        unsigned char out[16];
        unsigned char ref[16];
        int i;

        pacc_c_premultiply_rgba_to_bgra(ref, src, 4);
        vt->premultiply_rgba_to_bgra(out, src, 4);
        for (i = 0; i < 16; ++i) {
            if (out[i] != ref[i]) {
                return 103;
            }
        }
    }

    if (vt->blend_premul_bgra_over != NULL) {
        unsigned char src[16] = {
            25, 50, 100, 128,
            0,  0,  0,   0,
            10, 20, 30,  255,
            60, 40, 20,  96
        };
        unsigned char dst[16] = {
            80, 160, 240, 255,
            11, 22,  33,  255,
            99, 88,  77,  255,
            200, 150, 100, 255
        };
        unsigned char ref[16];
        int i;

        for (i = 0; i < 16; ++i) ref[i] = dst[i];
        pacc_c_blend_premul_bgra_over(ref, src, 4);
        vt->blend_premul_bgra_over(dst, src, 4);
        for (i = 0; i < 16; ++i) {
            if (dst[i] != ref[i]) {
                return 104;
            }
        }
    }

    if (vt->crc32_update != NULL) {
        static const unsigned char msg[9] = {
            '1','2','3','4','5','6','7','8','9'
        };
        if (vt->crc32_update(0U, msg, 9U) != 0xCBF43926U) {
            return 105;
        }
    }

    if (vt->adler32_update != NULL) {
        static const unsigned char msg[9] = {
            'W','i','k','i','p','e','d','i','a'
        };
        if (vt->adler32_update(1U, msg, 9U) != 0x11E60398U) {
            return 106;
        }
    }

    if (vt->pcm_fltp_to_s16le != NULL) {
        float l[4] = { -1.5f, -0.5f, 0.5f, 1.5f };
        float r[4] = {  1.0f,  0.0f, -0.25f, -1.0f };
        short out[8];
        int d0, d1, d2, d3;

        vt->pcm_fltp_to_s16le(out, l, r, 4, 2);
        d0 = (int) out[0] - (-32768);
        d1 = (int) out[2] - (-16383);
        d2 = (int) out[4] - 16383;
        d3 = (int) out[6] - 32767;
        if (d0 != 0 || d1 < -2 || d1 > 2 || d2 < -2 || d2 > 2 || d3 != 0) {
            return 107;
        }
        if (out[1] != 32767 || out[3] != 0 || out[7] != -32768) {
            return 108;
        }
    }

    return 1;
}

#endif /* POSITRON_ACCEL_KERNELS_C_H */
