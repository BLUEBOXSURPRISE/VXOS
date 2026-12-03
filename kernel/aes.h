#ifndef VXOS_AES_H
#define VXOS_AES_H

#include <stdint.h>

// AES-256 (FIPS 197), from scratch, plus CTR mode (NIST SP 800-38A).
// CTR turns the block cipher into a stream: encrypt and decrypt are the
// same operation, and files need no padding.

struct aes256 {
    uint32_t rk[60];                    // expanded round keys
};

void aes256_init(struct aes256 *a, const uint8_t key[32]);
void aes256_block(const struct aes256 *a, const uint8_t in[16],
                  uint8_t out[16]);
void aes256_ctr(const struct aes256 *a, const uint8_t iv[16],
                uint8_t *data, uint32_t len);   // in place, both ways

#endif
