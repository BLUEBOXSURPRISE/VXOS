#ifndef VXOS_BSOD_H
#define VXOS_BSOD_H

#include "cpu.h"

// The blue screen: "255 >:(" -- the kernel crashed. Never returns.
void bsod(const struct regs *r) __attribute__((noreturn));
void bsod_test(void);                    // crash the kernel on purpose

#endif
