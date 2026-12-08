#include "cpu.h"

#define LOW __attribute__((section(".bss.low"), aligned(16)))

#define MSR_EFER   0xC0000080
#define MSR_STAR   0xC0000081
#define MSR_LSTAR  0xC0000082
#define MSR_FMASK  0xC0000084
#define MSR_FSBASE 0xC0000100
#define ENTRY_STACK 16384

struct tss {
    uint32_t res0;
    uint64_t rsp0, rsp1, rsp2;
    uint64_t res1;
    uint64_t ist[7];
    uint64_t res2;
    uint16_t res3;
    uint16_t iomap;
} __attribute__((packed));

static uint64_t gdt[7] LOW;
static uint8_t clean_fpu[512] __attribute__((aligned(16)));  // fresh FPU/SSE

void cpu_fpu_init(uint8_t *area) { for (int i = 0; i < 512; i++) area[i] = clean_fpu[i]; }
void cpu_fpu_save(uint8_t *area) { __asm__ volatile ("fxsave (%0)" :: "r"(area) : "memory"); }
void cpu_fpu_load(const uint8_t *area) { __asm__ volatile ("fxrstor (%0)" :: "r"(area) : "memory"); }
static struct tss tss LOW;
static uint8_t entry_stack[ENTRY_STACK] LOW __attribute__((aligned(4096)));

// shared with isr.asm (all in .data, under 4 MiB)
extern uint64_t kernel_cr3, user_cr3, entry_rsp0;
extern void syscall_entry(void);

static void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile ("wrmsr" :: "c"(msr), "a"((uint32_t)v),
                      "d"((uint32_t)(v >> 32)));
}

static uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

void cpu_init(void)
{
    gdt[0] = 0;
    gdt[1] = 0x00209A0000000000ull;     // kernel code (64-bit)
    gdt[2] = 0x0000920000000000ull;     // kernel data
    gdt[3] = 0x0000F20000000000ull;     // user data, ring 3
    gdt[4] = 0x0020FA0000000000ull;     // user code (64-bit), ring 3
    uint64_t base = (uint64_t)&tss, limit = sizeof tss - 1;
    gdt[5] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) |
             (0x89ull << 40) | (((limit >> 16) & 0xF) << 48) |
             (((base >> 24) & 0xFF) << 56);              // available 64-bit TSS
    gdt[6] = base >> 32;

    tss.rsp0 = (uint64_t)(entry_stack + ENTRY_STACK);
    tss.iomap = sizeof tss;              // no I/O ports for programs
    entry_rsp0 = tss.rsp0;

    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) gp = {
        sizeof gdt - 1, (uint64_t)gdt
    };
    __asm__ volatile (
        "lgdt %0\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%ss\n"
        "xorw %%ax, %%ax\n"
        "movw %%ax, %%fs\n"
        "movw %%ax, %%gs\n"
        "movw $0x28, %%ax\n"
        "ltr %%ax\n"
        :: "m"(gp) : "rax", "memory");

    // SSE for programs (every compiler uses it; the kernel itself doesn't):
    // CR0.EM off, CR0.MP on; CR4.OSFXSR + OSXMMEXCPT on. No OSXSAVE, so
    // programs see no AVX and fxsave covers all their state.
    uint64_t cr0, cr4;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 = (cr0 & ~(1ull << 2)) | (1ull << 1);
    __asm__ volatile ("mov %0, %%cr0" :: "r"(cr0));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ull << 9) | (1ull << 10);
    __asm__ volatile ("mov %0, %%cr4" :: "r"(cr4));
    __asm__ volatile ("fninit");
    static uint32_t mxcsr = 0x1F80;
    __asm__ volatile ("ldmxcsr %0" :: "m"(mxcsr));
    __asm__ volatile ("fxsave %0" : "=m"(clean_fpu));

    uint64_t cr3;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    kernel_cr3 = cr3;
    user_cr3 = cr3;

    // SYSCALL: kernel CS 0x08 / SS 0x10; SYSRET base 0x10 (+16 = user CS,
    // +8 = user SS); IF, DF and TF are cleared on the way in
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1);
    wrmsr(MSR_STAR, ((uint64_t)0x10 << 48) | ((uint64_t)0x08 << 32));
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    wrmsr(MSR_FMASK, 0x700);
}

uint64_t cpu_kernel_cr3(void) { return kernel_cr3; }
void cpu_set_user_cr3(uint64_t cr3) { user_cr3 = cr3; }
void cpu_set_fs_base(uint64_t v) { wrmsr(MSR_FSBASE, v); }

uint64_t cpu_cr2(void)
{
    uint64_t v;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(v));
    return v;
}
