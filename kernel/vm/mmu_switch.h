#ifndef _MMU_SWITCH_H
#define _MMU_SWITCH_H

#include "types.h"

// Provided (vm/mmu_switch.S).
//
// Makes the top-level page table at physical address pagetable_pa the one
// that the MMU uses (by writing it to TTBR0_EL1), and flushes the whole TLB,
// which still holds translations from the old page table. For example:
//
//   mmu_switch_pagetable(mmu_ptr_to_pa(kernel_pagetable));
//
// From the moment this returns, every address -- including the kernel's own
// code, data, and stack -- is translated with the new page table, so it must
// map everything the kernel uses next.
//
// uint64 pagetable_pa: the *physical* address of the top-level page table
void mmu_switch_ttbr0(uint64 pagetable_pa);
void mmu_switch_ttbr1(uint64 pagetable_pa);

#endif  // _MMU_SWITCH_H
