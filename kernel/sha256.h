#ifndef VXOS_SHA256_H
#define VXOS_SHA256_H

#include <stdint.h>

// SHA-256 (FIPS 180-4), HMAC-SHA256 (RFC 2104) and PBKDF2-HMAC-SHA256
// (RFC 8018), from scratch -- FileSafe's hashing, key stretching and
// tamper check.

struct sha256 {
    uint32_t h[8];
    uint8_t buf[64];
    uint32_t n;                      // bytes in buf
    uint64_t total;                  // bytes hashed so far
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *data, uint32_t len);
void sha256_final(struct sha256 *s, uint8_t out[32]);
void sha256(const void *data, uint32_t len, uint8_t out[32]);

struct hmac256 {
    struct sha256 inner, outer;
};

void hmac256_init(struct hmac256 *h, const uint8_t *key, uint32_t klen);
void hmac256_update(struct hmac256 *h, const void *data, uint32_t len);
void hmac256_final(struct hmac256 *h, uint8_t out[32]);

void pbkdf2_sha256(const uint8_t *pw, uint32_t pwlen,
                   const uint8_t *salt, uint32_t saltlen,
                   uint32_t iters, uint8_t *out, uint32_t outlen);

void secure_zero(void *p, uint32_t n);   // never optimised away

#endif
