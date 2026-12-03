#include "safecrypt.h"
#include "aes.h"
#include "rand.h"
#include "heap.h"

#define MAGIC     "VXSAFE01"
#define HDR       (8 + 4 + 16 + 16)
#define TAG       32

static void derive(const char *pw, uint32_t pwlen, const uint8_t *salt,
                   uint32_t iters, uint8_t keys[64])
{
    pbkdf2_sha256((const uint8_t *)pw, pwlen, salt, 16, iters, keys, 64);
}

static void mac(const uint8_t *key, const uint8_t *p, uint32_t len,
                uint8_t out[32])
{
    struct hmac256 h;
    hmac256_init(&h, key, 32);
    hmac256_update(&h, p, len);
    hmac256_final(&h, out);
}

void safe_free(uint8_t *p, uint32_t len)
{
    if (!p)
        return;
    secure_zero(p, len);
    kfree(p);
}

uint8_t *safe_lock(const char *name, const uint8_t *data, uint32_t len,
                   const char *pw, uint32_t pwlen, uint32_t *out_len)
{
    uint32_t nlen = 0;
    while (name[nlen] && nlen < 255)
        nlen++;
    uint32_t body = 1 + nlen + len;
    uint32_t total = HDR + body + TAG;
    uint8_t *b = kmalloc(total);
    if (!b)
        return 0;
    for (int i = 0; i < 8; i++)
        b[i] = (uint8_t)MAGIC[i];
    uint32_t iters = SAFE_ITERS;
    for (int i = 0; i < 4; i++)
        b[8 + i] = (uint8_t)(iters >> (8 * i));
    uint8_t *salt = b + 12, *iv = b + 28, *p = b + HDR;
    rand_bytes(salt, 16);
    rand_bytes(iv, 16);

    p[0] = (uint8_t)nlen;
    for (uint32_t i = 0; i < nlen; i++)
        p[1 + i] = (uint8_t)name[i];
    for (uint32_t i = 0; i < len; i++)
        p[1 + nlen + i] = data[i];

    uint8_t keys[64];
    derive(pw, pwlen, salt, iters, keys);
    struct aes256 a;
    aes256_init(&a, keys);
    aes256_ctr(&a, iv, p, body);
    mac(keys + 32, b, HDR + body, b + HDR + body);
    secure_zero(keys, sizeof keys);
    secure_zero(&a, sizeof a);
    *out_len = total;
    return b;
}

uint8_t *safe_unlock(const uint8_t *blob, uint32_t len,
                     const char *pw, uint32_t pwlen,
                     char *name_out, uint32_t name_max, uint32_t *out_len)
{
    if (len < HDR + 1 + TAG)
        return 0;
    for (int i = 0; i < 8; i++)
        if (blob[i] != (uint8_t)MAGIC[i])
            return 0;
    uint32_t iters = 0;
    for (int i = 0; i < 4; i++)
        iters |= (uint32_t)blob[8 + i] << (8 * i);
    if (iters == 0 || iters > 10000000)
        return 0;
    uint32_t body = len - HDR - TAG;

    uint8_t keys[64], tag[32];
    derive(pw, pwlen, blob + 12, iters, keys);
    mac(keys + 32, blob, HDR + body, tag);
    uint8_t diff = 0;                           // constant-time compare
    for (int i = 0; i < TAG; i++)
        diff |= tag[i] ^ blob[HDR + body + i];
    if (diff) {
        secure_zero(keys, sizeof keys);
        return 0;                               // wrong password / tampered
    }

    uint8_t *p = kmalloc(body);
    if (!p) {
        secure_zero(keys, sizeof keys);
        return 0;
    }
    for (uint32_t i = 0; i < body; i++)
        p[i] = blob[HDR + i];
    struct aes256 a;
    aes256_init(&a, keys);
    aes256_ctr(&a, blob + 28, p, body);
    secure_zero(keys, sizeof keys);
    secure_zero(&a, sizeof a);

    uint32_t nlen = p[0];
    if (1 + nlen > body || nlen + 1 > name_max || !nlen) {
        safe_free(p, body);
        return 0;
    }
    for (uint32_t i = 0; i < nlen; i++)
        name_out[i] = (char)p[1 + i];
    name_out[nlen] = 0;
    uint32_t dlen = body - 1 - nlen;            // shift the data to the front
    for (uint32_t i = 0; i < dlen; i++)
        p[i] = p[1 + nlen + i];
    secure_zero(p + dlen, body - dlen);
    *out_len = dlen;
    return p;                                   // caller safe_free()s (body)
}
