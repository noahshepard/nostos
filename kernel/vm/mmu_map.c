#include "mmu_map.h"

#include "kalloc.h"
#include "mmu_macros.h"
#include "mmu_regs.h"
#include "utils.h"
#include "vm/cache.h"

pagetable_t pagetable_create(void) {
    pagetable_t pt = (pagetable_t)kalloc();

    if (!pt) return nullptr;

    memset(pt, 0x00, PAGE_SIZE);

    return pt;
}

static void __pagetable_destroy_l(pagetable_t pt, size_t l) {
    if (pt == nullptr) return;

    if (l == 3) {
        kfree(pt);
        return;
    }

    for (size_t i = 0; i < (PAGE_SIZE / sizeof(uintptr_t)); i++) {
        uint64 mapping = pt[i];
        if ((mapping & 0b11) == 0b11) {
            __pagetable_destroy_l(mmu_pa_to_ptr((mapping & DESC_ADDR_MASK)),
                                  l + 1);
        }
    }
    kfree(pt);
}

void pagetable_destroy(pagetable_t pt) {
    if (!pt) return;
    __pagetable_destroy_l(pt, 0);
}

int __pagetable_add_mapping_alloc(pagetable_t pt, vaddr_t va, paddr_t pa,
                                  uint64 attr, struct pt_allocations* allocs) {
    if (!PAGE_ALIGNED(va)) {
        return -1;
    }

    if (!PAGE_ALIGNED(pa)) {
        return -7;
    }

    // if (va >> 48) return -5;  // unsupported translation for TTRB1

    if (!allocs) return -6;

    memset(allocs, 0, sizeof(struct pt_allocations));

    pagetable_t tpt = pt;
    for (size_t i = 0; i < 3; i++) {
        uint64 idx = (va >> (39 - 9 * i)) & 0x1FF;

        if (!tpt[idx]) {
            pagetable_t new = pagetable_create();
            if (!new) {
                if (allocs->entry) {
                    *allocs->entry = 0;
                }
                for (int i = 1; i >= 0; i--) {
                    if (allocs->pt[i]) {
                        kfree(allocs->pt[i]);
                    } else {
                        break;
                    }
                }
                memset(allocs, 0, sizeof(struct pt_allocations));
                return -2;
            }

            allocs->pt[i] = new;
            tpt[idx] = mmu_ptr_to_pa(new) | 0b11;
            if (!allocs->entry) {
                allocs->entry = &tpt[idx];
            }
            tpt = new;
        } else {
            uint64 desc = tpt[idx];
            if ((desc & 0b11) != 0b11) return -3;  // invalid PT entry
            tpt = mmu_pa_to_ptr((desc & DESC_ADDR_MASK));
        }
    }

    uint64 l3_idx = (va >> 12) & 0x1FF;

    if (tpt[l3_idx] != 0) return -4;  // duplicate mapping

    tpt[l3_idx] = (pa | attr);

    if (!allocs->entry) {
        allocs->entry = &tpt[l3_idx];
    }

    return 0;
}

int pagetable_add_mapping(pagetable_t pagetable, vaddr_t va, paddr_t pa,
                          uint64 attr) {
    struct pt_allocations allocs;
    return __pagetable_add_mapping_alloc(pagetable, va, pa, attr, &allocs);
}

int pagetable_add_range_mapping(pagetable_t pagetable, vaddr_t va, paddr_t pa,
                                uint64 size, uint64 attr) {
    if (!PAGE_ALIGNED(size) || !PAGE_ALIGNED(va) || !PAGE_ALIGNED(pa)) {
        return -1;
    }

    size_t n_pages = (size / PAGE_SIZE);

    if (n_pages == 0) return 0;

    uint64 bytes = (uint64)n_pages * sizeof(struct pt_allocations);
    uint64 req_pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64 order = (req_pages <= 1) ? 0 : (64 - __builtin_clzll(req_pages - 1));

    struct pt_allocations* allocs = kalloc_order(order);

    for (size_t i = 0; i < n_pages; i++) {
        size_t offset = i * PAGE_SIZE;
        int ret = __pagetable_add_mapping_alloc(pagetable, va + offset,
                                                pa + offset, attr, &allocs[i]);
        if (ret < 0) {
            for (int j = i - 1; j >= 0; j--) {
                for (int k = 2; k >= 0; k--) {
                    if (allocs[j].pt[k]) {
                        kfree(allocs[j].pt[k]);
                    }
                }
                if (allocs[j].entry) {
                    *allocs[j].entry = 0;
                }
            }
            return ret;
        }
    }

    kfree_order(allocs, order);
    return 0;
}

uint64* pagetable_walk(pagetable_t pagetable, vaddr_t va) {
    // if (va >> 48) {
    //     return nullptr;  // unsupported translation for TTBR1
    // }

    for (size_t i = 0; i < 3; i++) {
        uint64 idx = (va >> (39 - 9 * i)) & 0x1FF;

        uint64 desc = pagetable[idx];
        if ((desc & 0b11) != 0b11)
            return nullptr;  // invalid PT entry. (type != table, valide ==
                             // false)

        pagetable = mmu_pa_to_ptr((desc & DESC_ADDR_MASK));
    }

    uint64 l3_idx = (va >> 12) & 0x1FF;

    if ((pagetable[l3_idx] & 0b11) != 0b11) return nullptr;

    return &pagetable[l3_idx];
}

int pagetable_translate(pagetable_t pagetable, vaddr_t va, paddr_t* pa) {
    uint64* mapping = pagetable_walk(pagetable, va);
    *pa = 0;

    if (!mapping) return -1;

    uint64 offset = (va & 0xFFF);

    *pa = (paddr_t)(((uint64)*mapping & DESC_ADDR_MASK) | offset);

    return 0;
}

int copy_to_address_space(pagetable_t pagetable, vaddr_t va, const void* src,
                          uint64 n, bool syn_cache) {
    if (!PAGE_ALIGNED(va)) {
        return -1;
    }

    paddr_t pa;
    for (uint64 p = 0; p < (n / PAGE_SIZE); p++) {
        if (pagetable_translate(pagetable, va + p * PAGE_SIZE, &pa) < 0)
            return -1;
        void* dst = mmu_pa_to_ptr(pa);

        memcpy(dst, (uint8*)src + p * PAGE_SIZE, PAGE_SIZE);
        if (syn_cache) {
            syn_idc((vaddr_t)dst, PAGE_SIZE);
        }
    }

    if (n % PAGE_SIZE) {
        if (pagetable_translate(pagetable, va + (n / PAGE_SIZE) * PAGE_SIZE,
                                &pa) < 0)
            return -1;

        void* dst = (uint8*)src + (n / PAGE_SIZE) * PAGE_SIZE;
        memcpy(mmu_pa_to_ptr(pa), dst, n % PAGE_SIZE);
        if (syn_cache) {
            syn_idc((vaddr_t)dst, n % PAGE_SIZE);
        }
    }

    return 0;
}

static pagetable_t __pagetable_copy_l(pagetable_t pt, uint64 l) {
    pagetable_t new = pagetable_create();
    if (!new) return nullptr;

    for (size_t i = 0; i < (PAGE_SIZE) / sizeof(pt[0]); i++) {
        uint64 desc = pt[i];
        if (!(desc & DESC_VALID) || !(desc & DESC_TABLE)) {
            new[i] = desc;
            continue;
        }

        if (l == 3) {
            uint64* old_pg = mmu_pa_to_ptr(desc & DESC_ADDR_MASK);
            uint64* new_pg = (uint64*)kalloc();
            if (!new_pg) {
                __pagetable_destroy_l(new, l);
                return nullptr;
            }

            memcpy(new_pg, old_pg, PAGE_SIZE);
            new[i] = mmu_ptr_to_pa(new_pg) | (desc & ~DESC_ADDR_MASK);
            continue;
        }

        pagetable_t old_child = mmu_pa_to_ptr(desc & DESC_ADDR_MASK);
        pagetable_t new_child = __pagetable_copy_l(old_child, l + 1);
        if (!new_child) {
            __pagetable_destroy_l(new, l);
            return nullptr;
        }

        new[i] = mmu_ptr_to_pa(new_child) | (desc & ~DESC_ADDR_MASK);
    }

    return new;
}

pagetable_t pagetable_copy(pagetable_t pagetable) {
    return __pagetable_copy_l(pagetable, 0);
}
