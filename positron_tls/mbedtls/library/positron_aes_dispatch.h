/* Private, non-exported ECB dispatch shared by AES and GCM. */
#ifndef POSITRON_AES_DISPATCH_H
#define POSITRON_AES_DISPATCH_H
#include "mbedtls/aes.h"
#include "positron_accel_loader.h"
int positron_aes_crypt_ecb_vt( mbedtls_aes_context *ctx, int mode,
        const unsigned char input[16], unsigned char output[16],
        positron_aes_ecb_encrypt_fn fn );
#endif
