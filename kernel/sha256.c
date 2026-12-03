#include "sha256.h"

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

void secure_zero(void *p, uint32_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--)
        *v++ = 0;
}

// no memcpy in this kernel: struct copies go through here
static void copy_state(struct hmac256 *dst, const struct hmac256 *src)
{
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0; i < sizeof *dst; i++)
        d[i] = s[i];
}

static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void block(struct sha256 *s, const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) +
                      ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) +
                      ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
    secure_zero(w, sizeof w);
}

void sha256_init(struct sha256 *s)
{
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    for (int i = 0; i < 8; i++)
        s->h[i] = iv[i];
    s->n = 0;
    s->total = 0;
}

void sha256_update(struct sha256 *s, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    s->total += len;
    while (len) {
        if (s->n == 0 && len >= 64) {
            block(s, p);
            p += 64;
            len -= 64;
            continue;
        }
        s->buf[s->n++] = *p++;
        len--;
        if (s->n == 64) {
            block(s, s->buf);
            s->n = 0;
        }
    }
}

void sha256_final(struct sha256 *s, uint8_t out[32])
{
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80;
    sha256_update(s, &pad, 1);
    pad = 0;
    while (s->n != 56)
        sha256_update(s, &pad, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++)
        len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, len, 8);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
    secure_zero(s, sizeof *s);
}

void sha256(const void *data, uint32_t len, uint8_t out[32])
{
    struct sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, len);
    sha256_final(&s, out);
}

void hmac256_init(struct hmac256 *h, const uint8_t *key, uint32_t klen)
{
    uint8_t k[64], pad[64];
    for (int i = 0; i < 64; i++)
        k[i] = 0;
    if (klen > 64)
        sha256(key, klen, k);
    else
        for (uint32_t i = 0; i < klen; i++)
            k[i] = key[i];
    for (int i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x36;
    sha256_init(&h->inner);
    sha256_update(&h->inner, pad, 64);
    for (int i = 0; i < 64; i++)
        pad[i] = k[i] ^ 0x5c;
    sha256_init(&h->outer);
    sha256_update(&h->outer, pad, 64);
    secure_zero(k, sizeof k);
    secure_zero(pad, sizeof pad);
}

void hmac256_update(struct hmac256 *h, const void *data, uint32_t len)
{
    sha256_update(&h->inner, data, len);
}

void hmac256_final(struct hmac256 *h, uint8_t out[32])
{
    uint8_t ih[32];
    sha256_final(&h->inner, ih);
    sha256_update(&h->outer, ih, 32);
    sha256_final(&h->outer, out);
    secure_zero(ih, sizeof ih);
}

// PBKDF2: the keyed inner/outer states are computed once and copied per
// iteration, so each round costs two compressions, not four
void pbkdf2_sha256(const uint8_t *pw, uint32_t pwlen,
                   const uint8_t *salt, uint32_t saltlen,
                   uint32_t iters, uint8_t *out, uint32_t outlen)
{
    struct hmac256 base, h;
    hmac256_init(&base, pw, pwlen);
    uint8_t u[32], t[32];
    for (uint32_t blk = 1; outlen; blk++) {
        uint8_t ctr[4] = { (uint8_t)(blk >> 24), (uint8_t)(blk >> 16),
                           (uint8_t)(blk >> 8), (uint8_t)blk };
        copy_state(&h, &base);
        hmac256_update(&h, salt, saltlen);
        hmac256_update(&h, ctr, 4);
        hmac256_final(&h, u);
        for (int i = 0; i < 32; i++)
            t[i] = u[i];
        for (uint32_t it = 1; it < iters; it++) {
            copy_state(&h, &base);
            hmac256_update(&h, u, 32);
            hmac256_final(&h, u);
            for (int i = 0; i < 32; i++)
                t[i] ^= u[i];
        }
        uint32_t take = outlen < 32 ? outlen : 32;
        for (uint32_t i = 0; i < take; i++)
            *out++ = t[i];
        outlen -= take;
    }
    secure_zero(&base, sizeof base);
    secure_zero(&h, sizeof h);
    secure_zero(u, sizeof u);
    secure_zero(t, sizeof t);
}
