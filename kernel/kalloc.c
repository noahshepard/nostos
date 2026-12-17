#include "kalloc.h"

#include "ll.h"
#include "memlayout.h"
#include "types.h"
#include "utils.h"
#include "vm/mmu_macros.h"

uint64 kalloc_map[MAP_WORDS] = {0};
free_area_t free_areas[N_ORDERS] = {0};

// note: kalloc chunks which are bigger than one page have their metadata stored
// in kalloc_pages[first_block];
page_t kalloc_pages[KALLOC_PAGES] = {0};

static inline uint64 map_words_for(uint64 order) {
    uint64 pairs = KALLOC_PAGES >> (order + 1);
    return (pairs + 63) / 64;
}

static inline struct list_head* pa_to_node(uint64 pa) {
    return (struct list_head*)mmu_pa_to_ptr(pa);
}

static inline uint64 node_to_pa(struct list_head* node) {
    return mmu_ptr_to_pa((uint64*)node);
}

// Index into kalloc_pages[] of the page at physical address pa.
static inline uint64 pa_to_idx(uint64 pa) {
    return (pa - KALLOC_BASE) >> PAGE_SHIFT;
}

void kalloc_init() {
    uint64 offset = 0;
    for (uint64 i = 0; i < N_ORDERS; i++) {
        free_areas[i].map = &kalloc_map[offset];
        offset += map_words_for(i);
        list_init(&free_areas[i].free_list);
    }

    list_add(pa_to_node(KALLOC_BASE), &free_areas[MAX_ORDER].free_list);
    free_areas[MAX_ORDER].nfree = 1;
}

// Returns the physical address of a free block of 2^order pages, or 0 if none
// is available (0 is never inside the pool, since KALLOC_BASE > 0).
static uint64 kalloc_order_pa(uint64 order) {
    if (order > MAX_ORDER) return 0;

    uint64 block;

    if (list_empty(&free_areas[order].free_list)) {
        block = kalloc_order_pa(order + 1);
        if (!block) return 0;

        uint64 new_free = block + ((uint64)PAGE_SIZE << order);

        list_add(pa_to_node(new_free), &free_areas[order].free_list);
        free_areas[order].nfree = 1;
    } else {
        struct list_head* b = free_areas[order].free_list.next;
        list_del(b);
        block = node_to_pa(b);
        free_areas[order].nfree -= 1;
    }

    if (order < MAX_ORDER) {  // top order has no pairs and no bitmap words
        uint64 pair = (block - KALLOC_BASE) >> (PAGE_SHIFT + order + 1);
        free_areas[order].map[pair / 64] ^= 1ull << (pair % 64);
    }

    return block;
}

// Refcounts live only in these public wrappers: the buddy code above recurses
// on blocks that share a first page, so it must not touch them.
void* kalloc_order(uint64 order) {
    uint64 pa = kalloc_order_pa(order);
    if (!pa) return nullptr;

    page_t* p = &kalloc_pages[pa_to_idx(pa)];
    if (p->refcount != 0) {
        panic("Free kalloc page refcount should always be zero!\r\n");
    }
    p->refcount = 1;

    return mmu_pa_to_ptr(pa);
}

void* kalloc(void) {
    return kalloc_order(0);
}

static void kfree_order_pa(uint64 pa, uint64 order) {
    if (order > MAX_ORDER) {
        panic("Attempting to free page of order >MAX_ORDER\r\n");
    }

    if (!is_kalloc_range(pa, order)) {
        panic("Attempting to free page outside kalloc_pool\r\n");
    }

    uint64 size = (uint64)PAGE_SIZE << order;
    uint64 off = pa - KALLOC_BASE;

    if (off % size != 0) {
        panic(
            "Attempting to free a page which is not aligned to its order "
            "size!\r\n");
    }

    free_area_t* fa = &free_areas[order];

    if (order == MAX_ORDER) {
        list_add(pa_to_node(pa), &fa->free_list);
        fa->nfree++;
        return;
    }

    uint64 pair = off >> (PAGE_SHIFT + order + 1);
    uint64* word = &fa->map[pair / 64];
    uint64 bit = 1ull << (pair % 64);

    *word ^= bit;

    if (*word & bit) {
        // buddy allocated
        list_add(pa_to_node(pa), &fa->free_list);
        fa->nfree++;
    } else {
        // buddy free -- coalesce
        uint64 buddy_off = off ^ size;
        list_del(pa_to_node(KALLOC_BASE + buddy_off));

        uint64 lower_off = off & ~size;
        kfree_order_pa(KALLOC_BASE + lower_off, order + 1);
        fa->nfree--;
    }
}

void kfree_order(void* ptr, uint64 order) {
    uint64 pa = mmu_ptr_to_pa((uint64*)ptr);
    if (!is_kalloc_range(pa, order)) {
        panic("Attempting to free page outside kalloc_pool\r\n");
    }

    page_t* p = &kalloc_pages[pa_to_idx(pa)];
    if (p->refcount == 0) {
        panic("Attempting to free a page which has zero references!\r\n");
    }
    if (--p->refcount != 0) return;  // data is still referenced; keep it

    kfree_order_pa(pa, order);
}

// Adds a reference to a block returned by kalloc_order(); each kref() needs a
// matching kfree_order() before the block is actually freed.
void kref(void* ptr) {
    uint64 pa = mmu_ptr_to_pa((uint64*)ptr);
    if (!is_kalloc_range(pa, 0)) {
        panic("Attempting to reference page outside kalloc_pool\r\n");
    }

    page_t* p = &kalloc_pages[pa_to_idx(pa)];
    if (p->refcount == 0) {
        panic("Attempting to reference a free page!\r\n");
    }
    if (p->refcount == (uint32)~0u) {
        panic("kalloc page refcount overflow!\r\n");
    }
    p->refcount++;
}

size_t n_kref(void* ptr) {
    uint64 pa = mmu_ptr_to_pa((uint64*)ptr);
    if (!is_kalloc_range(pa, 0)) {
        panic("Attempting to reference page outside kalloc_pool\r\n");
    }

    page_t* p = &kalloc_pages[pa_to_idx(pa)];
    return p->refcount;
}

void kfree(void* ptr) {
    kfree_order(ptr, 0);
}

uint64 kalloc_nfree(void) {
    uint64 s = 0;
    for (size_t i = 0; i < N_ORDERS; i++) {
        s += free_areas[i].nfree * (1ull << i);
    }
    return s;
}

bool is_kalloc_range(uint64 pa, uint64 order) {
    if (order > MAX_ORDER) return false;
    uint64 size = (uint64)PAGE_SIZE << order;
    if (pa < KALLOC_BASE) return false;
    if (pa + size < pa) return false;  // overflow
    if (pa + size > KALLOC_LIMIT)
        return false;  // block must end inside the pool
    return true;
}
