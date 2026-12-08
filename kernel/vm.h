#ifndef VXOS_VM_H
#define VXOS_VM_H

#include <stdint.h>

// Address spaces for programs. Each one is a page table (4 KiB pages)
// whose first 4 MiB are the kernel's (supervisor only) and whose user
// half belongs to the program. Frames come from the PMM (below 1 GiB, so
// the kernel can always reach them directly), and the kernel only ever
// touches program memory through vm_copy_in / vm_copy_out, which walk
// the program's tables -- a bad pointer from a program is an error code,
// never a kernel crash.

#define VM_USER_LO  0x400000ull                 // programs start here (Linux too)
#define VM_USER_HI  0x0000800000000000ull       // top of the lower half

uint64_t vm_create(void);                       // new address space (cr3), 0 = no memory
void     vm_destroy(uint64_t cr3);              // frees every user page + table
int      vm_alloc(uint64_t cr3, uint64_t va, uint64_t len);   // zeroed pages, 0 = ok
void     vm_free(uint64_t cr3, uint64_t va, uint64_t len);
uint64_t vm_phys(uint64_t cr3, uint64_t va);    // 0 = not mapped
int      vm_copy_in(uint64_t cr3, void *dst, uint64_t uva, uint64_t n);
int      vm_copy_out(uint64_t cr3, uint64_t uva, const void *src, uint64_t n);
int      vm_strcpy_in(uint64_t cr3, char *dst, uint64_t uva, int max);  // length, -1 bad
uint64_t vm_pages(uint64_t cr3);                // user pages in use
int      vm_map_page(uint64_t cr3, uint64_t va);   // one zeroed page (lazy fill)
uint64_t vm_clone(uint64_t cr3);                // fork: a full copy
// set by proc.c: give va a page if the program reserved it (1 = did)
extern int (*vm_lazy)(uint64_t cr3, uint64_t va);

#endif
