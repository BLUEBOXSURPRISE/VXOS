#ifndef VXOS_RAND_H
#define VXOS_RAND_H

#include <stdint.h>

// Random bytes for keys, salts and nonces: the CPU's RDRAND when it has
// one, always mixed with timestamp-counter jitter through SHA-256.
void rand_bytes(uint8_t *out, uint32_t n);
int  rand_hw(void);                    // 1 = RDRAND is feeding the pool

#endif
