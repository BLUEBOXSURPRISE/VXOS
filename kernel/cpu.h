#ifndef VXOS_CPU_H
#define VXOS_CPU_H

#include <stdint.h>

// TaskBoard's ring 3 plumbing: a GDT with user segments + a TSS (so the
// CPU knows which kernel stack to use when a program is interrupted),
// and the SYSCALL instruction aimed at syscall_entry (isr.asm).
//
// Address spaces: every program gets its own page tables. The first
// 4 MiB (kernel code, GDT/IDT/TSS, the entry stacks) stay mapped in all
// of them, supervisor-only; everything the kernel needs while a program's
// tables are loaded lives there (linker.ld: .data + .lowbss). All other
// kernel work happens after switching back to the kernel's own tables.

#define SEL_KCODE 0x08
#define SEL_KDATA 0x10
#define SEL_UDATA 0x1B                  // 0x18 | ring 3
#define SEL_UCODE 0x23                  // 0x20 | ring 3
#define SEL_TSS   0x28

#define VEC_SYSCALL 0x80                // the frame's vector for SYSCALL

struct regs {                           // what isr.asm saves, low -> high
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx,
             rcx, rbx, rax;
    uint64_t vector, err;
    uint64_t rip, cs, rflags, rsp, ss;
};

struct kctx {                           // a kernel place to come back to
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip;
};

void cpu_init(void);                    // GDT + TSS + SYSCALL MSRs
uint64_t cpu_kernel_cr3(void);
void cpu_set_user_cr3(uint64_t cr3);    // the tables to return to
void cpu_set_fs_base(uint64_t v);
uint64_t cpu_cr2(void);
// each program's FPU/SSE registers (512-byte fxsave areas, 16-aligned)
void cpu_fpu_init(uint8_t *area);
void cpu_fpu_save(uint8_t *area);
void cpu_fpu_load(const uint8_t *area);

// isr.asm
int  kctx_save(struct kctx *k) __attribute__((returns_twice));
void kctx_restore(struct kctx *k, int val) __attribute__((noreturn));
void enter_user(const struct regs *r) __attribute__((noreturn));

#endif
