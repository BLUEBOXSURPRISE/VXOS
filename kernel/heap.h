#ifndef OPENOS_HEAP_H
#define OPENOS_HEAP_H

#include <stdint.h>
#include <stddef.h>

void heap_init(void);
void *kmalloc(size_t size);
void kfree(void *ptr);
uint64_t heap_used(void);
uint64_t heap_total(void);
uint64_t heap_check(uint64_t *largest, uint64_t *blocks);   // debug
void heap_where(uint64_t *off, uint64_t *size, uint64_t *zero_at); // debug

#endif
