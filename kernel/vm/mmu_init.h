#ifndef _MMU_INIT_H
#define _MMU_INIT_H

#include "mmu_map.h"

// The kernel's page table (a pointer to its top-level table).
extern pagetable_t kernel_ttbr0;
extern pagetable_t kernel_ttbr1;

// The parts of the kernel image, as linker-vm.ld lays them out. Each boundary
// is page-aligned and, like every symbol, a high (virtual) address:
// KERNEL_VIRT_TO_PHYS() gives its physical address.
//
//   [kernel_begin, text_end)                   code
//   [text_end, rodata_end)                     read-only data
//   [rodata_end, elf_executables_begin)        data and bss
//   [elf_executables_begin, kernel_image_end)  the embedded user programs
extern char kernel_begin[];
extern char text_end[];
extern char rodata_end[];
extern char elf_executables_begin[];
extern char __user_shared_start[];
extern char __user_shared_end[];
extern char kernel_image_end[];

// Adds the kernel's mappings to the page table pagetable: everything that the
// kernel uses, whichever page table is on the CPU. That is the high map of the
// kernel image, its stacks, the kalloc() pool, and the framebuffer, and the
// peripherals at their physical addresses. It adds nothing that belongs to a
// process.
//
// pagetable_t pagetable: the page table to add the mappings to
//
// returns: 0 on success, or the (negative) error code of the first mapping
// that failed. Mappings that it added before that stay.
int mmu_map_kernel(pagetable_t pagetable);

// Builds kernel_pagetable, and switches the MMU from the boot page table
// (vm/mmu_boot.S) to it. Needs the framebuffer's address, so it must run after
// fb_init(). Panics if it cannot build kernel_pagetable.
void mmu_init(void);

#endif  // _MMU_INIT_H
