#ifndef VXOS_SAFECRYPT_H
#define VXOS_SAFECRYPT_H

#include <stdint.h>
#include "sha256.h"

// The .safe file format (all of it is FileSafe's own):
//   "VXSAFE01"  8  magic
//   iters       4  PBKDF2 rounds, little-endian
//   salt       16  random, per file
//   iv         16  random, per file (AES-CTR starting counter)
//   body        n  AES-256-CTR( name length u8 | original name | data )
//   tag        32  HMAC-SHA256 over everything above
// Keys: PBKDF2-HMAC-SHA256(password, salt) -> 64 bytes = AES key | MAC key.
// Encrypt-then-MAC: a wrong password or a single changed byte is caught
// before anything is decrypted.

#define SAFE_ITERS 20000

uint8_t *safe_lock(const char *name, const uint8_t *data, uint32_t len,
                   const char *pw, uint32_t pwlen, uint32_t *out_len);
uint8_t *safe_unlock(const uint8_t *blob, uint32_t len,
                     const char *pw, uint32_t pwlen,
                     char *name_out, uint32_t name_max, uint32_t *out_len);
void safe_free(uint8_t *p, uint32_t len);    // zero, then kfree

#endif
