#include "rand.h"
#include "sha256.h"
#include "timer.h"

static int probed, has_rdrand;
static uint8_t pool[32];
static uint64_t counter;

static uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

static void probe(void)
{
    uint32_t a = 1, b, c, d;
    __asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    has_rdrand = (c >> 30) & 1;
    probed = 1;
}

static int rdrand64(uint64_t *v)
{
    for (int tries = 0; tries < 10; tries++) {
        uint8_t ok;
        __asm__ volatile ("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok)
            return 1;
    }
    return 0;
}

int rand_hw(void)
{
    if (!probed)
        probe();
    return has_rdrand;
}

void rand_bytes(uint8_t *out, uint32_t n)
{
    if (!probed)
        probe();
    while (n) {
        struct sha256 s;
        sha256_init(&s);
        sha256_update(&s, pool, sizeof pool);
        counter++;
        sha256_update(&s, &counter, sizeof counter);
        for (int i = 0; i < 16; i++) {          // timing jitter
            uint64_t t = rdtsc() ^ timer_uptime_ms();
            sha256_update(&s, &t, sizeof t);
        }
        for (int i = 0; has_rdrand && i < 4; i++) {
            uint64_t r;
            if (rdrand64(&r))
                sha256_update(&s, &r, sizeof r);
        }
        uint8_t blk[32];
        sha256_final(&s, blk);
        sha256(blk, 32, pool);                  // pool moves on (one-way)
        blk[0] ^= 0x5A;                         // output != next pool state
        uint8_t outb[32];
        sha256(blk, 32, outb);
        uint32_t take = n < 32 ? n : 32;
        for (uint32_t i = 0; i < take; i++)
            *out++ = outb[i];
        n -= take;
        secure_zero(blk, sizeof blk);
        secure_zero(outb, sizeof outb);
    }
}
