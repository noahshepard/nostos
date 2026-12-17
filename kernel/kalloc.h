#ifndef _KALLOC_H
#define _KALLOC_H

#include "ll.h"
#include "memlayout.h"
#include "types.h"
#include "vm/mmu_macros.h"  // PAGE_SHIFT, PAGE_SIZE, mmu_ptr_to_pa/mmu_pa_to_ptr
#define KALLOC_PAGES ((KALLOC_LIMIT - KALLOC_BASE) >> PAGE_SHIFT)

_Static_assert((KALLOC_PAGES != 0),
               "Must allocate at least one page to the allocator");

_Static_assert((KALLOC_LIMIT - KALLOC_BASE) % PAGE_SIZE == 0,
               "Kalloc Pool must be page aligned");
_Static_assert((KALLOC_BASE % PAGE_SIZE) == 0,
               "Kalloc Base must be page aligned");

#define MAX_ORDER \
    ((int)(sizeof(uint64) * 8 - 1) - __builtin_clzll(KALLOC_PAGES))

#define N_ORDERS (MAX_ORDER + 1)

#define MAP_WORDS (((KALLOC_PAGES + 63) / 64) + MAX_ORDER + 1)

typedef struct page {
    uint32 refcount;
} page_t;

extern page_t kalloc_pages[KALLOC_PAGES];

typedef struct free_area_struct {
    struct list_head free_list;
    uint64* map;
    uint64 nfree;
} free_area_t;

void kalloc_init();

void* kalloc_order(uint64 order);
void* kalloc(void);
void kfree_order(void* ptr, uint64 order);
void kfree(void* ptr);
void kref(void* ptr);
size_t n_kref(void* ptr);

uint64 kalloc_nfree(void);

bool is_kalloc_range(uint64 pa, uint64 order);

#endif  // _KALLOC_H
