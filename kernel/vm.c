#include "vm.h"
#include "mm.h"
#include "cpu.h"

#define PTE_P   1ull
#define PTE_W   2ull
#define PTE_U   4ull
#define PTE_PS  0x80ull
#define ADDR    0x000FFFFFFFFFF000ull
#define PAGE    4096ull

static uint64_t *tbl(uint64_t phys)
{
    return (uint64_t *)phys;            // frames < 1 GiB: identity mapped
}

static uint64_t zero_frame(void)
{
    uint64_t f = pmm_alloc_frame();
    if (f) {
        uint64_t *p = tbl(f);
        for (int i = 0; i < 512; i++)
            p[i] = 0;
    }
    return f;
}

uint64_t vm_create(void)
{
    uint64_t pml4 = zero_frame(), pdpt = zero_frame(), pd = zero_frame();
    if (!pml4 || !pdpt || !pd) {
        if (pml4) pmm_free_frame(pml4);
        if (pdpt) pmm_free_frame(pdpt);
        if (pd) pmm_free_frame(pd);
        return 0;
    }
    // the kernel's first 4 MiB: the same two 2 MiB pages, supervisor only
    uint64_t *kpml4 = tbl(cpu_kernel_cr3() & ADDR);
    uint64_t *kpdpt = tbl(kpml4[0] & ADDR);
    uint64_t *kpd = tbl(kpdpt[0] & ADDR);
    tbl(pd)[0] = kpd[0] & ~PTE_U;
    tbl(pd)[1] = kpd[1] & ~PTE_U;
    tbl(pdpt)[0] = pd | PTE_P | PTE_W | PTE_U;
    tbl(pml4)[0] = pdpt | PTE_P | PTE_W | PTE_U;
    return pml4;
}

// the page-table entry for va, making the tables on the way if asked
static uint64_t *walk(uint64_t cr3, uint64_t va, int make)
{
    uint64_t *t = tbl(cr3 & ADDR);
    for (int level = 3; level > 0; level--) {
        int idx = (int)((va >> (12 + 9 * level)) & 511);
        uint64_t e = t[idx];
        if (!(e & PTE_P)) {
            if (!make)
                return 0;
            uint64_t f = zero_frame();
            if (!f)
                return 0;
            t[idx] = f | PTE_P | PTE_W | PTE_U;
            e = t[idx];
        }
        if (e & PTE_PS)
            return 0;                   // a kernel huge page: not for programs
        t = tbl(e & ADDR);
    }
    return &t[(va >> 12) & 511];
}

static int user_range(uint64_t va, uint64_t len)
{
    return va >= VM_USER_LO && va < VM_USER_HI && len <= VM_USER_HI - va;
}

int vm_alloc(uint64_t cr3, uint64_t va, uint64_t len)
{
    uint64_t start = va & ~(PAGE - 1), end = (va + len + PAGE - 1) & ~(PAGE - 1);
    if (!user_range(start, end - start))
        return -1;
    for (uint64_t a = start; a < end; a += PAGE) {
        uint64_t *pte = walk(cr3, a, 1);
        if (!pte)
            return -1;
        if (*pte & PTE_P)
            continue;                   // already there: keep it
        uint64_t f = zero_frame();
        if (!f)
            return -1;
        *pte = f | PTE_P | PTE_W | PTE_U;
    }
    return 0;
}

void vm_free(uint64_t cr3, uint64_t va, uint64_t len)
{
    uint64_t start = va & ~(PAGE - 1), end = (va + len + PAGE - 1) & ~(PAGE - 1);
    if (!user_range(start, end - start))
        return;
    for (uint64_t a = start; a < end; a += PAGE) {
        uint64_t *pte = walk(cr3, a, 0);
        if (pte && (*pte & PTE_P)) {
            pmm_free_frame(*pte & ADDR);
            *pte = 0;
        }
    }
    // the TLB may still remember these: they belong to a program whose
    // tables are not loaded right now, and get reloaded before it runs
}

uint64_t vm_phys(uint64_t cr3, uint64_t va)
{
    if (!user_range(va, 1))
        return 0;
    uint64_t *pte = walk(cr3, va, 0);
    if (!pte || !(*pte & PTE_P))
        return 0;
    return (*pte & ADDR) | (va & (PAGE - 1));
}

int (*vm_lazy)(uint64_t cr3, uint64_t va);

// the physical address for a program byte the kernel is about to touch:
// memory a program reserved but never used yet gets its page now
static uint64_t phys_lazy(uint64_t cr3, uint64_t va)
{
    uint64_t p = vm_phys(cr3, va);
    if (!p && vm_lazy && vm_lazy(cr3, va))
        p = vm_phys(cr3, va);
    return p;
}

int vm_map_page(uint64_t cr3, uint64_t va)
{
    uint64_t *pte = walk(cr3, va & ~(PAGE - 1), 1);
    if (!pte)
        return -1;
    if (*pte & PTE_P)
        return 0;
    uint64_t f = zero_frame();
    if (!f)
        return -1;
    *pte = f | PTE_P | PTE_W | PTE_U;
    return 0;
}

// fork: a new address space holding a copy of every user page
uint64_t vm_clone(uint64_t src)
{
    uint64_t dst = vm_create();
    if (!dst)
        return 0;
    uint64_t *l4 = tbl(src & ADDR);
    for (int a = 0; a < 256; a++) {
        if (!(l4[a] & PTE_P)) continue;
        uint64_t *l3 = tbl(l4[a] & ADDR);
        for (int b = 0; b < 512; b++) {
            if (!(l3[b] & PTE_P) || (l3[b] & PTE_PS)) continue;
            uint64_t *l2 = tbl(l3[b] & ADDR);
            for (int c = 0; c < 512; c++) {
                if (!(l2[c] & PTE_P) || (l2[c] & PTE_PS)) continue;
                uint64_t *l1 = tbl(l2[c] & ADDR);
                for (int d = 0; d < 512; d++) {
                    if (!(l1[d] & PTE_P)) continue;
                    uint64_t va = ((uint64_t)a << 39) | ((uint64_t)b << 30) |
                                  ((uint64_t)c << 21) | ((uint64_t)d << 12);
                    uint64_t *pte = walk(dst, va, 1);
                    uint64_t f = pmm_alloc_frame();
                    if (!pte || !f) {
                        if (f) pmm_free_frame(f);
                        vm_destroy(dst);
                        return 0;
                    }
                    const uint64_t *s = tbl(l1[d] & ADDR);
                    uint64_t *t = tbl(f);
                    for (int i = 0; i < 512; i++) t[i] = s[i];
                    *pte = f | PTE_P | PTE_W | PTE_U;
                }
            }
        }
    }
    return dst;
}

int vm_copy_in(uint64_t cr3, void *dst, uint64_t uva, uint64_t n)
{
    uint8_t *d = dst;
    while (n) {
        uint64_t p = phys_lazy(cr3, uva);
        if (!p)
            return -1;
        uint64_t chunk = PAGE - (uva & (PAGE - 1));
        if (chunk > n) chunk = n;
        const uint8_t *s = (const uint8_t *)p;
        for (uint64_t i = 0; i < chunk; i++)
            d[i] = s[i];
        d += chunk;
        uva += chunk;
        n -= chunk;
    }
    return 0;
}

int vm_copy_out(uint64_t cr3, uint64_t uva, const void *src, uint64_t n)
{
    const uint8_t *s = src;
    while (n) {
        uint64_t p = phys_lazy(cr3, uva);
        if (!p)
            return -1;
        uint64_t chunk = PAGE - (uva & (PAGE - 1));
        if (chunk > n) chunk = n;
        uint8_t *d = (uint8_t *)p;
        for (uint64_t i = 0; i < chunk; i++)
            d[i] = s[i];
        s += chunk;
        uva += chunk;
        n -= chunk;
    }
    return 0;
}

int vm_strcpy_in(uint64_t cr3, char *dst, uint64_t uva, int max)
{
    for (int i = 0; i < max; i++) {
        uint64_t p = phys_lazy(cr3, uva + (uint64_t)i);
        if (!p)
            return -1;
        dst[i] = *(const char *)p;
        if (!dst[i])
            return i;
    }
    dst[max - 1] = 0;
    return max - 1;
}

static uint64_t walk_free(uint64_t table, int level, int top, uint64_t *count,
                          int do_free)
{
    uint64_t *t = tbl(table);
    for (int i = 0; i < 512; i++) {
        uint64_t e = t[i];
        if (!(e & PTE_P) || (e & PTE_PS))
            continue;                   // empty, or the kernel's huge pages
        if (top && level == 3 && i >= 256)
            break;                      // (no kernel upper half here anyway)
        if (level == 1) {
            (*count)++;
            if (do_free)
                pmm_free_frame(e & ADDR);
        } else {
            walk_free(e & ADDR, level - 1, 0, count, do_free);
            if (do_free)
                pmm_free_frame(e & ADDR);
        }
    }
    return *count;
}

void vm_destroy(uint64_t cr3)
{
    if (!cr3)
        return;
    uint64_t n = 0;
    walk_free(cr3 & ADDR, 4, 1, &n, 1);
    pmm_free_frame(cr3 & ADDR);
}

uint64_t vm_pages(uint64_t cr3)
{
    uint64_t n = 0;
    walk_free(cr3 & ADDR, 4, 1, &n, 0);
    return n;
}
