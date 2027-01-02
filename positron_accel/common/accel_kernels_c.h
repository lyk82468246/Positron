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
#define PACC_ROTL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

/* Domain A3: Compact thread-safe AES-ECB forward encryption (1 KiB FT0 +
 * 256 B FSb in .rdata). Uses single-table rotation so ARM barrel-shifter
 * fuses ROTL8/16/24 into single-cycle EOR Rd, Rn, Rm, ROR #imm while keeping
 * the entire table inside ARM1136's 16 KiB L1 D-cache. */
static const unsigned char pacc_aes_fsb[256] = {
    0x63U, 0x7CU, 0x77U, 0x7BU, 0xF2U, 0x6BU, 0x6FU, 0xC5U,
    0x30U, 0x01U, 0x67U, 0x2BU, 0xFEU, 0xD7U, 0xABU, 0x76U,
    0xCAU, 0x82U, 0xC9U, 0x7DU, 0xFAU, 0x59U, 0x47U, 0xF0U,
    0xADU, 0xD4U, 0xA2U, 0xAFU, 0x9CU, 0xA4U, 0x72U, 0xC0U,
    0xB7U, 0xFDU, 0x93U, 0x26U, 0x36U, 0x3FU, 0xF7U, 0xCCU,
    0x34U, 0xA5U, 0xE5U, 0xF1U, 0x71U, 0xD8U, 0x31U, 0x15U,
    0x04U, 0xC7U, 0x23U, 0xC3U, 0x18U, 0x96U, 0x05U, 0x9AU,
    0x07U, 0x12U, 0x80U, 0xE2U, 0xEBU, 0x27U, 0xB2U, 0x75U,
    0x09U, 0x83U, 0x2CU, 0x1AU, 0x1BU, 0x6EU, 0x5AU, 0xA0U,
    0x52U, 0x3BU, 0xD6U, 0xB3U, 0x29U, 0xE3U, 0x2FU, 0x84U,
    0x53U, 0xD1U, 0x00U, 0xEDU, 0x20U, 0xFCU, 0xB1U, 0x5BU,
    0x6AU, 0xCBU, 0xBEU, 0x39U, 0x4AU, 0x4CU, 0x58U, 0xCFU,
    0xD0U, 0xEFU, 0xAAU, 0xFBU, 0x43U, 0x4DU, 0x33U, 0x85U,
    0x45U, 0xF9U, 0x02U, 0x7FU, 0x50U, 0x3CU, 0x9FU, 0xA8U,
    0x51U, 0xA3U, 0x40U, 0x8FU, 0x92U, 0x9DU, 0x38U, 0xF5U,
    0xBCU, 0xB6U, 0xDAU, 0x21U, 0x10U, 0xFFU, 0xF3U, 0xD2U,
    0xCDU, 0x0CU, 0x13U, 0xECU, 0x5FU, 0x97U, 0x44U, 0x17U,
    0xC4U, 0xA7U, 0x7EU, 0x3DU, 0x64U, 0x5DU, 0x19U, 0x73U,
    0x60U, 0x81U, 0x4FU, 0xDCU, 0x22U, 0x2AU, 0x90U, 0x88U,
    0x46U, 0xEEU, 0xB8U, 0x14U, 0xDEU, 0x5EU, 0x0BU, 0xDBU,
    0xE0U, 0x32U, 0x3AU, 0x0AU, 0x49U, 0x06U, 0x24U, 0x5CU,
    0xC2U, 0xD3U, 0xACU, 0x62U, 0x91U, 0x95U, 0xE4U, 0x79U,
    0xE7U, 0xC8U, 0x37U, 0x6DU, 0x8DU, 0xD5U, 0x4EU, 0xA9U,
    0x6CU, 0x56U, 0xF4U, 0xEAU, 0x65U, 0x7AU, 0xAEU, 0x08U,
    0xBAU, 0x78U, 0x25U, 0x2EU, 0x1CU, 0xA6U, 0xB4U, 0xC6U,
    0xE8U, 0xDDU, 0x74U, 0x1FU, 0x4BU, 0xBDU, 0x8BU, 0x8AU,
    0x70U, 0x3EU, 0xB5U, 0x66U, 0x48U, 0x03U, 0xF6U, 0x0EU,
    0x61U, 0x35U, 0x57U, 0xB9U, 0x86U, 0xC1U, 0x1DU, 0x9EU,
    0xE1U, 0xF8U, 0x98U, 0x11U, 0x69U, 0xD9U, 0x8EU, 0x94U,
    0x9BU, 0x1EU, 0x87U, 0xE9U, 0xCEU, 0x55U, 0x28U, 0xDFU,
    0x8CU, 0xA1U, 0x89U, 0x0DU, 0xBFU, 0xE6U, 0x42U, 0x68U,
    0x41U, 0x99U, 0x2DU, 0x0FU, 0xB0U, 0x54U, 0xBBU, 0x16U
};

static const unsigned int pacc_aes_ft0[256] = {
    0xA56363C6U, 0x847C7CF8U, 0x997777EEU, 0x8D7B7BF6U,
    0x0DF2F2FFU, 0xBD6B6BD6U, 0xB16F6FDEU, 0x54C5C591U,
    0x50303060U, 0x03010102U, 0xA96767CEU, 0x7D2B2B56U,
    0x19FEFEE7U, 0x62D7D7B5U, 0xE6ABAB4DU, 0x9A7676ECU,
    0x45CACA8FU, 0x9D82821FU, 0x40C9C989U, 0x877D7DFAU,
    0x15FAFAEFU, 0xEB5959B2U, 0xC947478EU, 0x0BF0F0FBU,
    0xECADAD41U, 0x67D4D4B3U, 0xFDA2A25FU, 0xEAAFAF45U,
    0xBF9C9C23U, 0xF7A4A453U, 0x967272E4U, 0x5BC0C09BU,
    0xC2B7B775U, 0x1CFDFDE1U, 0xAE93933DU, 0x6A26264CU,
    0x5A36366CU, 0x413F3F7EU, 0x02F7F7F5U, 0x4FCCCC83U,
    0x5C343468U, 0xF4A5A551U, 0x34E5E5D1U, 0x08F1F1F9U,
    0x937171E2U, 0x73D8D8ABU, 0x53313162U, 0x3F15152AU,
    0x0C040408U, 0x52C7C795U, 0x65232346U, 0x5EC3C39DU,
    0x28181830U, 0xA1969637U, 0x0F05050AU, 0xB59A9A2FU,
    0x0907070EU, 0x36121224U, 0x9B80801BU, 0x3DE2E2DFU,
    0x26EBEBCDU, 0x6927274EU, 0xCDB2B27FU, 0x9F7575EAU,
    0x1B090912U, 0x9E83831DU, 0x742C2C58U, 0x2E1A1A34U,
    0x2D1B1B36U, 0xB26E6EDCU, 0xEE5A5AB4U, 0xFBA0A05BU,
    0xF65252A4U, 0x4D3B3B76U, 0x61D6D6B7U, 0xCEB3B37DU,
    0x7B292952U, 0x3EE3E3DDU, 0x712F2F5EU, 0x97848413U,
    0xF55353A6U, 0x68D1D1B9U, 0x00000000U, 0x2CEDEDC1U,
    0x60202040U, 0x1FFCFCE3U, 0xC8B1B179U, 0xED5B5BB6U,
    0xBE6A6AD4U, 0x46CBCB8DU, 0xD9BEBE67U, 0x4B393972U,
    0xDE4A4A94U, 0xD44C4C98U, 0xE85858B0U, 0x4ACFCF85U,
    0x6BD0D0BBU, 0x2AEFEFC5U, 0xE5AAAA4FU, 0x16FBFBEDU,
    0xC5434386U, 0xD74D4D9AU, 0x55333366U, 0x94858511U,
    0xCF45458AU, 0x10F9F9E9U, 0x06020204U, 0x817F7FFEU,
    0xF05050A0U, 0x443C3C78U, 0xBA9F9F25U, 0xE3A8A84BU,
    0xF35151A2U, 0xFEA3A35DU, 0xC0404080U, 0x8A8F8F05U,
    0xAD92923FU, 0xBC9D9D21U, 0x48383870U, 0x04F5F5F1U,
    0xDFBCBC63U, 0xC1B6B677U, 0x75DADAAFU, 0x63212142U,
    0x30101020U, 0x1AFFFFE5U, 0x0EF3F3FDU, 0x6DD2D2BFU,
    0x4CCDCD81U, 0x140C0C18U, 0x35131326U, 0x2FECECC3U,
    0xE15F5FBEU, 0xA2979735U, 0xCC444488U, 0x3917172EU,
    0x57C4C493U, 0xF2A7A755U, 0x827E7EFCU, 0x473D3D7AU,
    0xAC6464C8U, 0xE75D5DBAU, 0x2B191932U, 0x957373E6U,
    0xA06060C0U, 0x98818119U, 0xD14F4F9EU, 0x7FDCDCA3U,
    0x66222244U, 0x7E2A2A54U, 0xAB90903BU, 0x8388880BU,
    0xCA46468CU, 0x29EEEEC7U, 0xD3B8B86BU, 0x3C141428U,
    0x79DEDEA7U, 0xE25E5EBCU, 0x1D0B0B16U, 0x76DBDBADU,
    0x3BE0E0DBU, 0x56323264U, 0x4E3A3A74U, 0x1E0A0A14U,
    0xDB494992U, 0x0A06060CU, 0x6C242448U, 0xE45C5CB8U,
    0x5DC2C29FU, 0x6ED3D3BDU, 0xEFACAC43U, 0xA66262C4U,
    0xA8919139U, 0xA4959531U, 0x37E4E4D3U, 0x8B7979F2U,
    0x32E7E7D5U, 0x43C8C88BU, 0x5937376EU, 0xB76D6DDAU,
    0x8C8D8D01U, 0x64D5D5B1U, 0xD24E4E9CU, 0xE0A9A949U,
    0xB46C6CD8U, 0xFA5656ACU, 0x07F4F4F3U, 0x25EAEACFU,
    0xAF6565CAU, 0x8E7A7AF4U, 0xE9AEAE47U, 0x18080810U,
    0xD5BABA6FU, 0x887878F0U, 0x6F25254AU, 0x722E2E5CU,
    0x241C1C38U, 0xF1A6A657U, 0xC7B4B473U, 0x51C6C697U,
    0x23E8E8CBU, 0x7CDDDDA1U, 0x9C7474E8U, 0x211F1F3EU,
    0xDD4B4B96U, 0xDCBDBD61U, 0x868B8B0DU, 0x858A8A0FU,
    0x907070E0U, 0x423E3E7CU, 0xC4B5B571U, 0xAA6666CCU,
    0xD8484890U, 0x05030306U, 0x01F6F6F7U, 0x120E0E1CU,
    0xA36161C2U, 0x5F35356AU, 0xF95757AEU, 0xD0B9B969U,
    0x91868617U, 0x58C1C199U, 0x271D1D3AU, 0xB99E9E27U,
    0x38E1E1D9U, 0x13F8F8EBU, 0xB398982BU, 0x33111122U,
    0xBB6969D2U, 0x70D9D9A9U, 0x898E8E07U, 0xA7949433U,
    0xB69B9B2DU, 0x221E1E3CU, 0x92878715U, 0x20E9E9C9U,
    0x49CECE87U, 0xFF5555AAU, 0x78282850U, 0x7ADFDFA5U,
    0x8F8C8C03U, 0xF8A1A159U, 0x80898909U, 0x170D0D1AU,
    0xDABFBF65U, 0x31E6E6D7U, 0xC6424284U, 0xB86868D0U,
    0xC3414182U, 0xB0999929U, 0x772D2D5AU, 0x110F0F1EU,
    0xCBB0B07BU, 0xFC5454A8U, 0xD6BBBB6DU, 0x3A16162CU
};

#define PACC_AES_FROUND(FT0, X0, X1, X2, X3, Y0, Y1, Y2, Y3)                 \
    do {                                                                     \
        (X0) = rk[0] ^ (FT0)[(Y0) & 0xFFU] ^                                 \
               PACC_ROTL32((FT0)[((Y1) >> 8) & 0xFFU], 8) ^                  \
               PACC_ROTL32((FT0)[((Y2) >> 16) & 0xFFU], 16) ^                \
               PACC_ROTL32((FT0)[(Y3) >> 24], 24);                           \
        (X1) = rk[1] ^ (FT0)[(Y1) & 0xFFU] ^                                 \
               PACC_ROTL32((FT0)[((Y2) >> 8) & 0xFFU], 8) ^                  \
               PACC_ROTL32((FT0)[((Y3) >> 16) & 0xFFU], 16) ^                \
               PACC_ROTL32((FT0)[(Y0) >> 24], 24);                           \
        (X2) = rk[2] ^ (FT0)[(Y2) & 0xFFU] ^                                 \
               PACC_ROTL32((FT0)[((Y3) >> 8) & 0xFFU], 8) ^                  \
               PACC_ROTL32((FT0)[((Y0) >> 16) & 0xFFU], 16) ^                \
               PACC_ROTL32((FT0)[(Y1) >> 24], 24);                           \
        (X3) = rk[3] ^ (FT0)[(Y3) & 0xFFU] ^                                 \
               PACC_ROTL32((FT0)[((Y0) >> 8) & 0xFFU], 8) ^                  \
               PACC_ROTL32((FT0)[((Y1) >> 16) & 0xFFU], 16) ^                \
               PACC_ROTL32((FT0)[(Y2) >> 24], 24);                           \
        rk += 4;                                                             \
    } while (0)

static void pacc_c_aes_ecb_encrypt(const unsigned int *rk, int nr,
        const unsigned char input[16], unsigned char output[16])
{
    const unsigned int *ft0 = pacc_aes_ft0;
    const unsigned char *fsb = pacc_aes_fsb;
    unsigned int x0, x1, x2, x3;
    unsigned int y0, y1, y2, y3;
    int i;

    if (rk == NULL || input == NULL || output == NULL ||
            (nr != 10 && nr != 12 && nr != 14)) {
        return;
    }

    if ((((size_t) input) & 3U) == 0U) {
        const unsigned int *inw = (const unsigned int *) (const void *) input;
        x0 = inw[0] ^ rk[0];
        x1 = inw[1] ^ rk[1];
        x2 = inw[2] ^ rk[2];
        x3 = inw[3] ^ rk[3];
    } else {
        x0 = ((unsigned int) input[0] | ((unsigned int) input[1] << 8) |
              ((unsigned int) input[2] << 16) | ((unsigned int) input[3] << 24)) ^ rk[0];
        x1 = ((unsigned int) input[4] | ((unsigned int) input[5] << 8) |
              ((unsigned int) input[6] << 16) | ((unsigned int) input[7] << 24)) ^ rk[1];
        x2 = ((unsigned int) input[8] | ((unsigned int) input[9] << 8) |
              ((unsigned int) input[10] << 16) | ((unsigned int) input[11] << 24)) ^ rk[2];
        x3 = ((unsigned int) input[12] | ((unsigned int) input[13] << 8) |
              ((unsigned int) input[14] << 16) | ((unsigned int) input[15] << 24)) ^ rk[3];
    }
    rk += 4;

    for (i = (nr >> 1) - 1; i > 0; --i) {
        PACC_AES_FROUND(ft0, y0, y1, y2, y3, x0, x1, x2, x3);
        PACC_AES_FROUND(ft0, x0, x1, x2, x3, y0, y1, y2, y3);
    }

    PACC_AES_FROUND(ft0, y0, y1, y2, y3, x0, x1, x2, x3);

    x0 = rk[0] ^
         ((unsigned int) fsb[y0 & 0xFFU]) ^
         ((unsigned int) fsb[(y1 >> 8) & 0xFFU] << 8) ^
         ((unsigned int) fsb[(y2 >> 16) & 0xFFU] << 16) ^
         ((unsigned int) fsb[y3 >> 24] << 24);
    x1 = rk[1] ^
         ((unsigned int) fsb[y1 & 0xFFU]) ^
         ((unsigned int) fsb[(y2 >> 8) & 0xFFU] << 8) ^
         ((unsigned int) fsb[(y3 >> 16) & 0xFFU] << 16) ^
         ((unsigned int) fsb[y0 >> 24] << 24);
    x2 = rk[2] ^
         ((unsigned int) fsb[y2 & 0xFFU]) ^
         ((unsigned int) fsb[(y3 >> 8) & 0xFFU] << 8) ^
         ((unsigned int) fsb[(y0 >> 16) & 0xFFU] << 16) ^
         ((unsigned int) fsb[y1 >> 24] << 24);
    x3 = rk[3] ^
         ((unsigned int) fsb[y3 & 0xFFU]) ^
         ((unsigned int) fsb[(y0 >> 8) & 0xFFU] << 8) ^
         ((unsigned int) fsb[(y1 >> 16) & 0xFFU] << 16) ^
         ((unsigned int) fsb[y2 >> 24] << 24);

    if ((((size_t) output) & 3U) == 0U) {
        unsigned int *outw = (unsigned int *) (void *) output;
        outw[0] = x0;
        outw[1] = x1;
        outw[2] = x2;
        outw[3] = x3;
    } else {
        output[0]  = (unsigned char) (x0 & 0xFFU);
        output[1]  = (unsigned char) ((x0 >> 8) & 0xFFU);
        output[2]  = (unsigned char) ((x0 >> 16) & 0xFFU);
        output[3]  = (unsigned char) (x0 >> 24);
        output[4]  = (unsigned char) (x1 & 0xFFU);
        output[5]  = (unsigned char) ((x1 >> 8) & 0xFFU);
        output[6]  = (unsigned char) ((x1 >> 16) & 0xFFU);
        output[7]  = (unsigned char) (x1 >> 24);
        output[8]  = (unsigned char) (x2 & 0xFFU);
        output[9]  = (unsigned char) ((x2 >> 8) & 0xFFU);
        output[10] = (unsigned char) ((x2 >> 16) & 0xFFU);
        output[11] = (unsigned char) (x2 >> 24);
        output[12] = (unsigned char) (x3 & 0xFFU);
        output[13] = (unsigned char) ((x3 >> 8) & 0xFFU);
        output[14] = (unsigned char) ((x3 >> 16) & 0xFFU);
        output[15] = (unsigned char) (x3 >> 24);
    }
}

/* Domain A4: Pure 4x32-bit register GCM GHASH (Shoup 4-bit method).
 * Eliminates all 64-bit CRT/register-spill overhead on 32-bit ARM. */
static const unsigned short pacc_gcm_last4[16] = {
    0x0000U, 0x1C20U, 0x3840U, 0x2460U,
    0x7080U, 0x6CA0U, 0x48C0U, 0x54E0U,
    0xE100U, 0xFD20U, 0xD940U, 0xC560U,
    0x9180U, 0x8DA0U, 0xA9C0U, 0xB5E0U
};

static void pacc_c_gcm_mult(const unsigned int hh_u32[32],
        const unsigned int hl_u32[32], const unsigned char x[16],
        unsigned char output[16])
{
    unsigned int zh_hi, zh_lo, zl_hi, zl_lo;
    unsigned int idx, rem;
    int i;

    if (hh_u32 == NULL || hl_u32 == NULL || x == NULL || output == NULL) {
        return;
    }

    idx = (unsigned int) (x[15] & 0x0FU) << 1;
    zh_lo = hh_u32[idx];
    zh_hi = hh_u32[idx + 1U];
    zl_lo = hl_u32[idx];
    zl_hi = hl_u32[idx + 1U];

    idx = (unsigned int) (x[15] >> 4) << 1;
    rem = zl_lo & 0x0FU;
    zl_lo = (zl_lo >> 4) | (zl_hi << 28);
    zl_hi = (zl_hi >> 4) | (zh_lo << 28);
    zh_lo = (zh_lo >> 4) | (zh_hi << 28);
    zh_hi = (zh_hi >> 4) ^ ((unsigned int) pacc_gcm_last4[rem] << 16);
    zh_lo ^= hh_u32[idx];
    zh_hi ^= hh_u32[idx + 1U];
    zl_lo ^= hl_u32[idx];
    zl_hi ^= hl_u32[idx + 1U];

    for (i = 14; i >= 0; --i) {
        unsigned int b = (unsigned int) x[i];

        idx = (b & 0x0FU) << 1;
        rem = zl_lo & 0x0FU;
        zl_lo = (zl_lo >> 4) | (zl_hi << 28);
        zl_hi = (zl_hi >> 4) | (zh_lo << 28);
        zh_lo = (zh_lo >> 4) | (zh_hi << 28);
        zh_hi = (zh_hi >> 4) ^ ((unsigned int) pacc_gcm_last4[rem] << 16);
        zh_lo ^= hh_u32[idx];
        zh_hi ^= hh_u32[idx + 1U];
        zl_lo ^= hl_u32[idx];
        zl_hi ^= hl_u32[idx + 1U];

        idx = (b >> 4) << 1;
        rem = zl_lo & 0x0FU;
        zl_lo = (zl_lo >> 4) | (zl_hi << 28);
        zl_hi = (zl_hi >> 4) | (zh_lo << 28);
        zh_lo = (zh_lo >> 4) | (zh_hi << 28);
        zh_hi = (zh_hi >> 4) ^ ((unsigned int) pacc_gcm_last4[rem] << 16);
        zh_lo ^= hh_u32[idx];
        zh_hi ^= hh_u32[idx + 1U];
        zl_lo ^= hl_u32[idx];
        zl_hi ^= hl_u32[idx + 1U];
    }

    output[0]  = (unsigned char) (zh_hi >> 24);
    output[1]  = (unsigned char) ((zh_hi >> 16) & 0xFFU);
    output[2]  = (unsigned char) ((zh_hi >> 8) & 0xFFU);
    output[3]  = (unsigned char) (zh_hi & 0xFFU);
    output[4]  = (unsigned char) (zh_lo >> 24);
    output[5]  = (unsigned char) ((zh_lo >> 16) & 0xFFU);
    output[6]  = (unsigned char) ((zh_lo >> 8) & 0xFFU);
    output[7]  = (unsigned char) (zh_lo & 0xFFU);
    output[8]  = (unsigned char) (zl_hi >> 24);
    output[9]  = (unsigned char) ((zl_hi >> 16) & 0xFFU);
    output[10] = (unsigned char) ((zl_hi >> 8) & 0xFFU);
    output[11] = (unsigned char) (zl_hi & 0xFFU);
    output[12] = (unsigned char) (zl_lo >> 24);
    output[13] = (unsigned char) ((zl_lo >> 16) & 0xFFU);
    output[14] = (unsigned char) ((zl_lo >> 8) & 0xFFU);
    output[15] = (unsigned char) (zl_lo & 0xFFU);
}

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

static int pacc_c_clamp8_asr8(int v)
{
    int s;
    s = v >> 8;
    if (s < 0) return 0;
    if (s > 255) return 255;
    return s;
}

/* Domain D2: BT.601 limited/full-range I420 -> RGB565 (2x2 chroma reuse,
 * pure 32-bit fixed-point, zero float, zero division). */
static void pacc_c_yuv420_to_rgb565(unsigned short *dst_rgb565,
        int dst_stride_pixels,
        const unsigned char *y_plane, int y_stride,
        const unsigned char *u_plane, int u_stride,
        const unsigned char *v_plane, int v_stride,
        int width, int height, int full_range)
{
    int y;
    int x;

    if (dst_rgb565 == NULL || y_plane == NULL || u_plane == NULL || v_plane == NULL ||
        width <= 0 || height <= 0 || dst_stride_pixels < width) {
        return;
    }

    for (y = 0; y < height; y += 2) {
        const unsigned char *y0 = y_plane + y * y_stride;
        const unsigned char *y1 = (y + 1 < height) ? (y0 + y_stride) : NULL;
        const unsigned char *up = u_plane + (y >> 1) * u_stride;
        const unsigned char *vp = v_plane + (y >> 1) * v_stride;
        unsigned short *d0 = dst_rgb565 + y * dst_stride_pixels;
        unsigned short *d1 = (y1 != NULL) ? (d0 + dst_stride_pixels) : NULL;

        for (x = 0; x < width; x += 2) {
            int d = (int) up[x >> 1] - 128;
            int e = (int) vp[x >> 1] - 128;
            int r_off;
            int g_off;
            int b_off;
            int yv;
            int r, g, b;

            if (full_range) {
                r_off = 359 * e;
                g_off = -88 * d - 183 * e;
                b_off = 454 * d;
            } else {
                r_off = 409 * e;
                g_off = -100 * d - 208 * e;
                b_off = 516 * d;
            }

            /* Top-left pixel (x, y) */
            yv = full_range ? (((int) y0[x] << 8) + 128)
                            : (298 * ((int) y0[x] - 16) + 128);
            r = pacc_c_clamp8_asr8(yv + r_off);
            g = pacc_c_clamp8_asr8(yv + g_off);
            b = pacc_c_clamp8_asr8(yv + b_off);
            d0[x] = (unsigned short) (((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));

            /* Top-right pixel (x + 1, y) */
            if (x + 1 < width) {
                yv = full_range ? (((int) y0[x + 1] << 8) + 128)
                                : (298 * ((int) y0[x + 1] - 16) + 128);
                r = pacc_c_clamp8_asr8(yv + r_off);
                g = pacc_c_clamp8_asr8(yv + g_off);
                b = pacc_c_clamp8_asr8(yv + b_off);
                d0[x + 1] = (unsigned short) (((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            }

            if (y1 != NULL) {
                /* Bottom-left pixel (x, y + 1) */
                yv = full_range ? (((int) y1[x] << 8) + 128)
                                : (298 * ((int) y1[x] - 16) + 128);
                r = pacc_c_clamp8_asr8(yv + r_off);
                g = pacc_c_clamp8_asr8(yv + g_off);
                b = pacc_c_clamp8_asr8(yv + b_off);
                d1[x] = (unsigned short) (((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));

                /* Bottom-right pixel (x + 1, y + 1) */
                if (x + 1 < width) {
                    yv = full_range ? (((int) y1[x + 1] << 8) + 128)
                                    : (298 * ((int) y1[x + 1] - 16) + 128);
                    r = pacc_c_clamp8_asr8(yv + r_off);
                    g = pacc_c_clamp8_asr8(yv + g_off);
                    b = pacc_c_clamp8_asr8(yv + b_off);
                    d1[x + 1] = (unsigned short) (((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                }
            }
        }
    }
}

#if defined(_MSC_VER)
#define PACC_TEST_NOINLINE __declspec(noinline)
#elif defined(__GNUC__)
#define PACC_TEST_NOINLINE __attribute__((noinline))
#else
#define PACC_TEST_NOINLINE
#endif

/* H.264 probes use <300 bytes of local arrays, no heap/CRT, and stay out of
 * the main verifier's frame. Fixed AC pixels follow the FFmpeg 8-bit template.
 * dst and stride are 4-byte aligned and h is even (matching FFmpeg H.264 4:2:0
 * alignment/height contracts for both ARMv6 and ARMv7 NEON), while src tests
 * all 4 arbitrary byte alignments. */
static PACC_TEST_NOINLINE int pacc_verify_h264_golden(const PositronAccelMediaDsp *md)
{
    static const short ac[16] = {
        640, 96, -32, 24, -64, 17, 7, -11, 32, -9, 5, 3, -16, 13, -7, 1
    };
    static const unsigned char ac_pixels[16] = {
        139, 139, 139, 140, 138, 138, 139, 140,
        137, 137, 138, 140, 135, 135, 135, 138
    };
    short block[16];
    unsigned char src[96];
    unsigned int dst_words[24];
    unsigned char *dst = (unsigned char *) dst_words;
    int mode, i, r, c, width, avg, x, y, align;

    if (md->h264_idct_add != NULL && md->h264_idct_dc_add != NULL) {
        for (mode = 0; mode < 5; ++mode) {
            for (i = 0; i < 16; ++i) block[i] = mode == 4 ? ac[i] : 0;
            for (i = 0; i < 96; ++i) dst[i] = 128;
            if (mode == 0) block[0] = 640;
            else if (mode == 1) block[0] = -32768;
            else if (mode == 2) block[0] = 32767;
            else if (mode == 3) block[0] = 1280;
            if (mode < 3) {
                block[15] = 123; /* DC clears only coefficient zero. */
                md->h264_idct_dc_add(dst + 4, block, 8);
            } else md->h264_idct_add(dst + 4, block, 8);
            for (i = 0; i < 16; ++i) {
                int expected = mode < 3 && i == 15 ? 123 : 0;
                if (block[i] != expected) return 115;
            }
            for (i = 0; i < 96; ++i) {
                int at = i - 4;
                int expected = 128;
                if (at >= 0 && at / 8 < 4 && at % 8 < 4) {
                    if (mode == 0) expected = 138;
                    else if (mode == 1) expected = 0;
                    else if (mode == 2) expected = 255;
                    else if (mode == 3) expected = 148;
                    else expected = ac_pixels[(at / 8) * 4 + at % 8];
                }
                if (dst[i] != expected) return 115;
            }
        }
    }
    if (md->put_h264_chroma_mc8 == NULL || md->avg_h264_chroma_mc8 == NULL ||
            md->put_h264_chroma_mc4 == NULL || md->avg_h264_chroma_mc4 == NULL) return 1;
    /* Every (x, y) fraction covers copy/horizontal/vertical/bilinear with all
     * 4 src byte alignments, 4-byte-aligned dst/stride=16, even h=2, and guards. */
    for (i = 0; i < 96; ++i) src[i] = (unsigned char) (i * i * 29 + i * 71);
    for (width = 4; width <= 8; width += 4) {
        for (avg = 0; avg < 2; ++avg) {
            for (align = 0; align < 4; ++align) {
                for (y = 0; y < 8; ++y) {
                    for (x = 0; x < 8; ++x) {
                        unsigned char *s = src + align;
                        unsigned char *p = dst + 4;
                        int a = (8 - x) * (8 - y);
                        int b = x * (8 - y);
                        int cc = (8 - x) * y;
                        int d = x * y;
                        for (i = 0; i < 96; ++i) dst[i] = (unsigned char) (i * 37 + 11);
                        if (width == 8) {
                            if (avg) md->avg_h264_chroma_mc8(p, s, 16, 2, x, y);
                            else md->put_h264_chroma_mc8(p, s, 16, 2, x, y);
                        } else {
                            if (avg) md->avg_h264_chroma_mc4(p, s, 16, 2, x, y);
                            else md->put_h264_chroma_mc4(p, s, 16, 2, x, y);
                        }
                        for (i = 0; i < 96; ++i) {
                            int at = i - 4;
                            int expected = (unsigned char) (i * 37 + 11);
                            r = at / 16;
                            c = at % 16;
                            if (at >= 0 && r < 2 && c < width) {
                                int cur = (a * s[at] + b * s[at + 1] +
                                        cc * s[at + 16] + d * s[at + 17] + 32) >> 6;
                                expected = avg ? (expected + cur + 1) >> 1 : cur;
                            }
                            if (dst[i] != expected) return width == 8 ? 116 : 117;
                        }
                        for (i = 0; i < 96; ++i) {
                            if (src[i] != (unsigned char) (i * i * 29 + i * 71))
                                return width == 8 ? 116 : 117;
                        }
                    }
                }
            }
        }
    }
    return 1;
}

/* Small, non-inlined media probes keep the main verifier's stack bounded.
 * All seven horizontal/vertical AC frequencies plus mixed AC are present.
 * Expected pixels use FFmpeg's integer W1..W7 transform, not floating IDCT. */
static PACC_TEST_NOINLINE int pacc_verify_idct_ac_golden(const PositronAccelMediaDsp *md)
{
    static const short input[64] = {
        800, 96, -32, 24, 16, -12, 8, -4,
        -64, 17, 0, 0, 0, 0, 0, 0,
        32, 0, -9, 0, 0, 0, 0, 0,
        -16, 0, 0, 5, 0, 0, 0, 0,
        8, 0, 0, 0, -3, 0, 0, 0,
        -4, 0, 0, 0, 0, 2, 0, 0,
        2, 0, 0, 0, 0, 0, -1, 0,
        -1, 0, 0, 0, 0, 0, 0, 1
    };
    static const unsigned char expected[64] = {
        111, 105, 101, 101, 100, 89, 68, 63,
        112, 106, 101, 101, 100, 88, 67, 68,
        112, 106, 101, 101, 99, 87, 70, 72,
        113, 106, 101, 100, 98, 90, 74, 74,
        114, 107, 101, 100, 102, 95, 77, 77,
        117, 109, 103, 106, 108, 100, 82, 82,
        122, 115, 113, 116, 117, 108, 90, 90,
        129, 127, 126, 128, 129, 120, 102, 101
    };
    short block[64];
    unsigned char pixels[96];
    int mode;
    int i;
    int j;
    int perm_none;
    int value;

    perm_none = (md->flags & POSITRON_MEDIA_DSP_FLAG_IDCT_PERM_NONE) != 0U;
    for (mode = 0; mode < 3; ++mode) {
        if ((mode == 0 && md->simple_idct == NULL) ||
            (mode == 1 && md->simple_idct_put == NULL) ||
            (mode == 2 && md->simple_idct_add == NULL)) continue;
        for (i = 0; i < 64; ++i) {
            j = perm_none ? i : (i & 56) | ((i & 6) >> 1) | ((i & 1) << 2);
            block[j] = input[i];
        }
        for (i = 0; i < 96; ++i) pixels[i] = 151;
        if (mode == 0) md->simple_idct(block);
        else if (mode == 1) md->simple_idct_put(pixels + 1, 11, block);
        else md->simple_idct_add(pixels + 1, 11, block);
        for (i = 0; i < 64; ++i) {
            value = expected[i];
            if (mode == 0) {
                if (block[i] != value) return 125;
            } else {
                if (mode == 2) {
                    value += 151;
                    if (value > 255) value = 255;
                }
                if (pixels[1 + (i >> 3) * 11 + (i & 7)] != value) return 125;
            }
        }
        if (mode != 0) {
            for (i = 0; i < 96; ++i) {
                j = i - 1;
                if (j >= 0 && j / 11 < 8 && j % 11 < 8) continue;
                if (pixels[i] != 151) return 125;
            }
        }
    }
    return 1;
}

/* FFmpeg apply_window_fixed golden: OUT_SHIFT=24, carry is masked after
 * each sample (including clipped samples). Two calls verify dither carry.
 * Static, fixed input avoids a >2 KiB stack and any CRT/heap dependency.
 * The only input write is FFmpeg's identical 32-word wrap copy each call. */
static PACC_TEST_NOINLINE int pacc_verify_mpa_window_golden(const PositronAccelMediaDsp *md)
{
    static int synth[544] = {
        -33554395, -33449666, -33344937, -33240208, -33135479, -33030750, -32926021, -32821292,
        -32716563, -32611834, -32507105, -32402376, -32297647, -32192918, -32088189, -31983460,
        2147483647, -2147483647, -31669273, -31564544, -31459815, -31355086, -31250357, -31145628,
        -31040899, -30936170, -30831441, -30726712, -30621983, -30517254, -30412525, -30307796,
        -30203067, -30098338, -29993609, -29888880, -29784151, -29679422, -29574693, -29469964,
        -29365235, -29260506, -29155777, -29051048, -28946319, -28841590, -28736861, 2147483647,
        -2147483647, -28422674, -28317945, -28213216, -28108487, -28003758, -27899029, -27794300,
        -27689571, -27584842, -27480113, -27375384, -27270655, -27165926, -27061197, -26956468
    };
    static int window[512] = {
        -524277, -458740, -393203, -327666, -262129, -196592, -131055, -65518,
        19, 65556, 131093, 196630, 262167, 327704, 393241, 458778,
        -524261, -458724, -393187, -327650, -262113, -196576, -131039, -65502,
        35, 65572, 131109, 196646, 262183, 327720, 393257, 458794,
        -524245, -458708, -393171, -327634, -262097, -196560, -131023, -65486,
        51, 65588, 131125, 196662, 262199, 327736, 393273, 458810,
        -524229, -458692, -393155, -327618, -262081, -196544, -131007, -65470,
        67, 65604, 131141, 196678, 262215, 327752, 393289, 458826
    };
    static const short expected[2][32] = {
        { -32768, 32767, 32767, 32767, 32767, 27054, 16417, 7417,
          54, -5673, -9764, -12217, -13035, -12217, -9762, -5670,
          -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768,
          182, 32767, 32767, 32767, 32767, 32767, 32767, -4096 },
        { -32768, 32767, 32767, 32767, 32767, 27054, 16418, 7418,
          54, -5673, -9763, -12218, -13036, -12217, -9762, -5670,
          -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768,
          182, 32767, 32767, 32767, 32767, 32767, 32767, -4096 }
    };
    static const int expected_dither[2] = { 13206060, 8400337 };
    short samples[65];
    int dither;
    int pass;
    int i;

    if (md->mpadsp_apply_window_fixed == NULL) return 1;
    dither = 1234567;
    for (pass = 0; pass < 2; ++pass) {
        for (i = 0; i < 65; ++i) samples[i] = 12345;
        md->mpadsp_apply_window_fixed(synth, window, &dither, samples, 2);
        if (dither != expected_dither[pass]) return 126;
        for (i = 0; i < 32; ++i) {
            if (samples[2 * i] != expected[pass][i] ||
                samples[2 * i + 1] != 12345 || synth[512 + i] != synth[i]) return 126;
        }
        if (samples[64] != 12345) return 126;
    }
    return 1;
}

#undef PACC_TEST_NOINLINE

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
        const volatile unsigned int *exp_ro = expected;
        unsigned char blk[64];
        int i;

        for (i = 0; i < 64; ++i) blk[i] = 0;
        blk[0] = 'a'; blk[1] = 'b'; blk[2] = 'c'; blk[3] = 0x80;
        blk[63] = 24;
        vt->sha256_process(st, blk);
        for (i = 0; i < 8; ++i) {
            if (st[i] != exp_ro[i]) {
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

    if (vt->aes_ecb_encrypt != NULL) {
        /* NIST FIPS-197 Appendix C.1 (AES-128) pre-expanded round keys.
         * Precomputed in .rdata to avoid VS2008 ARM /Ot loop-unroll alias bugs. */
        static const unsigned int rk_fips128[44] = {
            0x03020100U, 0x07060504U, 0x0B0A0908U, 0x0F0E0D0CU,
            0xFD74AAD6U, 0xFA72AFD2U, 0xF178A6DAU, 0xFE76ABD6U,
            0x0BCF92B6U, 0xF1BD3D64U, 0x00C59BBEU, 0xFEB33068U,
            0x4E74FFB6U, 0xBFC9C2D2U, 0xBF0C596CU, 0x41BF6904U,
            0xBCF7F747U, 0x033E3595U, 0xBC326CF9U, 0xFD8D05FDU,
            0xE8A3AA3CU, 0xEB9D9FA9U, 0x57AFF350U, 0xAA22F6ADU,
            0x7D0F395EU, 0x9692A6F7U, 0xC13D55A7U, 0x6B1FA30AU,
            0x1A70F914U, 0x8CE25FE3U, 0x4DDF0A44U, 0x26C0A94EU,
            0x35874347U, 0xB9651CA4U, 0xF4BA16E0U, 0xD27ABFAEU,
            0xD1329954U, 0x685785F0U, 0x9CED9310U, 0x4E972CBEU,
            0x7F1D1113U, 0x174A94E3U, 0x8BA707F3U, 0xC5302B4DU
        };
        static const unsigned char pt[16] = {
            0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U,
            0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU
        };
        static const unsigned char expected[16] = {
            0x69U, 0xC4U, 0xE0U, 0xD8U, 0x6AU, 0x7BU, 0x04U, 0x30U,
            0xD8U, 0xCDU, 0xB7U, 0x80U, 0x70U, 0xB4U, 0xC5U, 0x5AU
        };
        unsigned char out[16];
        int i;

        vt->aes_ecb_encrypt(rk_fips128, 10, pt, out);
        for (i = 0; i < 16; ++i) {
            if (out[i] != expected[i]) {
                return 109;
            }
        }
    }

    if (vt->gcm_mult != NULL) {
        /* NIST SP 800-38D Test Case 2: H = AES-128(0, 0), X = E(K, Y0 ^ P) */
        static const unsigned char x_vec[16] = {
            0x03U, 0x88U, 0xDAU, 0xCEU, 0x60U, 0xB6U, 0xA3U, 0x92U,
            0xF3U, 0x28U, 0xC2U, 0xB9U, 0x71U, 0xB2U, 0xFEU, 0x78U
        };
        static const unsigned char expected[16] = {
            0x5EU, 0x2EU, 0xC7U, 0x46U, 0x91U, 0x70U, 0x62U, 0x88U,
            0x2CU, 0x85U, 0xB0U, 0x68U, 0x53U, 0x53U, 0xDEU, 0xB7U
        };
        unsigned int hh[32];
        unsigned int hl[32];
        unsigned char out[16];
        unsigned int vh_hi = 0x66E94BD4U;
        unsigned int vh_lo = 0xEF8A2C3BU;
        unsigned int vl_hi = 0x884CFA59U;
        unsigned int vl_lo = 0xCA342B2EU;
        int i, j;

        hh[0] = 0U; hh[1] = 0U; hl[0] = 0U; hl[1] = 0U;
        hh[16] = vh_lo; hh[17] = vh_hi;
        hl[16] = vl_lo; hl[17] = vl_hi;
        for (i = 4; i > 0; i >>= 1) {
            unsigned int t = (vl_lo & 1U) ? 0xE1000000U : 0U;
            vl_lo = (vl_lo >> 1) | (vl_hi << 31);
            vl_hi = (vl_hi >> 1) | (vh_lo << 31);
            vh_lo = (vh_lo >> 1) | (vh_hi << 31);
            vh_hi = (vh_hi >> 1) ^ t;
            hl[i * 2] = vl_lo; hl[i * 2 + 1] = vl_hi;
            hh[i * 2] = vh_lo; hh[i * 2 + 1] = vh_hi;
        }
        for (i = 2; i <= 8; i <<= 1) {
            vh_lo = hh[i * 2]; vh_hi = hh[i * 2 + 1];
            vl_lo = hl[i * 2]; vl_hi = hl[i * 2 + 1];
            for (j = 1; j < i; ++j) {
                hh[(i + j) * 2]     = vh_lo ^ hh[j * 2];
                hh[(i + j) * 2 + 1] = vh_hi ^ hh[j * 2 + 1];
                hl[(i + j) * 2]     = vl_lo ^ hl[j * 2];
                hl[(i + j) * 2 + 1] = vl_hi ^ hl[j * 2 + 1];
            }
        }
        for (i = 0; i < 16; ++i) {
            out[i] = x_vec[i];
        }
        /* Also exercises in-place x == output aliasing. */
        vt->gcm_mult(hh, hl, out, out);
        for (i = 0; i < 16; ++i) {
            if (out[i] != expected[i]) {
                return 110;
            }
        }
    }

    if (vt->yuv420_to_rgb565 != NULL) {
        static const unsigned char y_vec[16] = {
            16, 235, 81, 145,  0, 255, 41, 210,
            64, 128, 192, 240, 32, 96, 160, 224
        };
        static const unsigned char u_vec[4] = { 128, 90, 240, 54 };
        static const unsigned char v_vec[4] = { 128, 240, 110, 34 };
        unsigned short got[20];
        unsigned short ref[20];
        int fr;
        int i;
        int width;
        int height;

        for (fr = 0; fr <= 1; ++fr) {
            for (height = 1; height <= 4; ++height) {
                for (width = 1; width <= 4; ++width) {
                    for (i = 0; i < 20; ++i) { got[i] = 0x5a5a; ref[i] = 0x5a5a; }
                    pacc_c_yuv420_to_rgb565(ref, 5, y_vec, 4, u_vec, 2, v_vec, 2,
                            width, height, fr);
                    vt->yuv420_to_rgb565(got, 5, y_vec, 4, u_vec, 2, v_vec, 2,
                            width, height, fr);
                    for (i = 0; i < 20; ++i) {
                        if (got[i] != ref[i]) return 111;
                    }
                }
            }
        }
    }

    if (vt->media_dsp != NULL) {
        const PositronAccelMediaDsp *md = vt->media_dsp;
        int result;
        if (md->struct_size != (unsigned int) sizeof(PositronAccelMediaDsp)) {
            return 112;
        }
        result = pacc_verify_idct_ac_golden(md);
        if (result != 1) return result;
        result = pacc_verify_mpa_window_golden(md);
        if (result != 1) return result;
        /* #113: simple_idct DC-only (block[0]=800 -> every pixel = 100) + add_pixels_clamped */
        if (md->simple_idct_put != NULL && md->simple_idct_add != NULL) {
            short blk[64];
            unsigned char dst[64];
            int i;
            for (i = 0; i < 64; ++i) { blk[i] = 0; dst[i] = 0; }
            blk[0] = 800;
            md->simple_idct_put(dst, 8, blk);
            for (i = 0; i < 64; ++i) {
                if (dst[i] < 99 || dst[i] > 101) {
                    return 113;
                }
            }
            for (i = 0; i < 64; ++i) blk[i] = 0;
            blk[0] = 400;
            md->simple_idct_add(dst, 8, blk);
            for (i = 0; i < 64; ++i) {
                if (dst[i] < 149 || dst[i] > 151) {
                    return 113;
                }
            }
        }
        if (md->add_pixels_clamped != NULL) {
            short blk[64];
            unsigned char dst[64];
            int i;
            for (i = 0; i < 64; ++i) {
                blk[i] = (short) ((i & 1) ? 200 : -200);
                dst[i] = 100;
            }
            md->add_pixels_clamped(blk, dst, 8);
            for (i = 0; i < 64; ++i) {
                unsigned char exp = (unsigned char) ((i & 1) ? 255 : 0);
                if (dst[i] != exp) {
                    return 114;
                }
            }
        }
        /* #115-#117: DC/AC 4x4 IDCT and all MC8/MC4 fractions. */
        {
            int h264_result = pacc_verify_h264_golden(md);
            if (h264_result != 1) return h264_result;
        }
        /* #119: AAC-LC Float DSP sanity (exact powers-of-2 arithmetic) */
        if (md->vector_fmul != NULL && md->vector_fmul_scalar != NULL &&
            md->vector_fmac_scalar != NULL && md->vector_fmul_window != NULL &&
            md->vector_fmul_add != NULL && md->vector_fmul_reverse != NULL &&
            md->butterflies_float != NULL) {
            float a[8] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f };
            float b[8] = { 2.0f, 2.0f, 2.0f, 2.0f, 0.5f, 0.5f, 0.5f, 0.5f };
            float c[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
            float out[8];
            md->vector_fmul(out, a, b, 8);
            if (out[0] != 2.0f || out[3] != 8.0f || out[7] != 4.0f) return 119;
            md->vector_fmul_scalar(out, a, 2.0f, 8);
            if (out[0] != 2.0f || out[7] != 16.0f) return 120;
            md->vector_fmac_scalar(out, a, 1.0f, 8);
            if (out[0] != 3.0f || out[7] != 24.0f) return 121;
            md->vector_fmul_add(out, a, b, c, 8);
            if (out[0] != 3.0f || out[7] != 5.0f) return 122;
            md->vector_fmul_reverse(out, a, b, 8);
            if (out[0] != 0.5f || out[7] != 16.0f) return 123;
            md->vector_fmul_window(out, a, b, c, 4);
            /* dst[0] = a[0]*c[7] - b[3]*c[0] = 1 - 2 = -1; dst[7] = a[0]*c[0] + b[3]*c[7] = 1 + 2 = 3 */
            if (out[0] != -1.0f || out[7] != 3.0f) return 124;
            md->butterflies_float(a, b, 4);
            if (a[0] != 3.0f || b[0] != -1.0f) return 125;
        }
    }

    return 1;
}

#endif /* POSITRON_ACCEL_KERNELS_C_H */
