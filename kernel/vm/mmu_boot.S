// This file defines the boot page table and the code that turns on the MMU.
//
// The file contains *data* that will be loaded into the kernel's data segment
// (under the "section .data" directive), and *code* that will be loaded into
// the kernel's text segment (under the "section .text" directive).
// The data is the actual boot page table.
//
// The boot page table is temporary: as soon as kernel_main runs, the kernel
// should build the kernel's real page table and swithc to it.
//
// Hence, the boot page table is quite simple:
//
//   - It maps the first GiB of physical memory (all of the Pi's RAM and its
//     MMIO space) twice: at virtual addresses that match physical addresses
//     (the "identity map"), and at KERNEL_VIRTUAL_BASE + the physical address
//     (the "high map"). Only the high map eventually stays. The identity map
//     is needed for the few instructions that run after the MMU turns on but
//     before boot.S jumps to a high address.
//   - Everything is accessible to EL1 only, so no user program can run with
//     this page table. All RAM is executable.
//   - It maps memory in 2 MiB *blocks* ("superpages"), not 4 KiB pages: a
//     descriptor in a 3rd-level table can map a whole 2 MiB block of memory
//     directly, without a last-level table under it.
//
//   Physical memory          Memory type          Mapped by
//   0x0000'0000-0x3EFF'FFFF  normal (RAM)         boot_3rd_level_ram[0..503]
//   0x3F00'0000-0x3FFF'FFFF  device (MMIO)        boot_3rd_level_ram[504..511]
//   0x4000'0000-0x401F'FFFF  device (More MMIO)   boot_3rd_level_local[0]
//
// This results in the following table layout:
//
//   boot_pagetable      boot_2nd_level      boot_3rd_level_ram
//   (top-level)         (2nd-level)         (3rd-level)
//   [0]   ---+--------> [0] --------------> [0..503]   RAM
//   [256] ---+          [1] ---+            [504..511] SoC peripherals
//                              |
//                              |            boot_3rd_level_local
//                              |            (3rd-level)
//                              +----------> [0]        ARM local peripherals
//
// Top-level descriptors 0 and 256 point to the *same* 2nd-level table. This is
// all it takes to make the high map an exact copy of the identity map.

#include "../aarch64.h"
#include "../memlayout.h"
#include "mmu_regs.h"

// A 3rd-level descriptor maps 2 MiB.
#define BLOCK_SIZE (1 << 21)

// A block descriptor looks like a page descriptor, except that bit 1 is 0.
// RAM: normal memory that only EL1 can read, write, and execute.
// Peripherals: device memory that only EL1 can read and write.
#define BOOT_RAM_BLOCK (DESC_KERN_PAGE_ATTR & ~DESC_PAGE)
#define BOOT_DEV_BLOCK (DESC_DEV_PAGE_ATTR & ~DESC_PAGE)

// Macro to get the physical address of a symbol in the kernel.
#define PA(sym) ((sym) - KERNEL_VIRTUAL_BASE)

    .section ".data"

    .balign 4096
    .globl boot_pagetable
boot_pagetable:                     // the top-level table
    // [0]: virtual addresses 0 to 512 GiB (the identity map)
    .quad PA(boot_2nd_level) + DESC_TABLE_ATTR
    // [1..255]: invalid
    .fill 255, 8, 0
    // [256]: virtual addresses KERNEL_VIRTUAL_BASE to KERNEL_VIRTUAL_BASE +
    // 512 GiB (the high map)
    .quad PA(boot_2nd_level) + DESC_TABLE_ATTR
    // [257..511]: invalid
    .fill 255, 8, 0

    .balign 4096
boot_2nd_level:
    // [0]: 0 to 1 GiB
    .quad PA(boot_3rd_level_ram) + DESC_TABLE_ATTR
    // [1]: 1 GiB to 2 GiB
    .quad PA(boot_3rd_level_local) + DESC_TABLE_ATTR
    // [2..511]: invalid
    .fill 510, 8, 0

    .balign 4096
boot_3rd_level_ram:
    // [0..503]: RAM, 0 to 1008 MiB
    .set boot_pa, 0
    .rept PERIPHERALS_BASE / BLOCK_SIZE
    .quad boot_pa + BOOT_RAM_BLOCK
    .set boot_pa, boot_pa + BLOCK_SIZE
    .endr
    // [504..511]: SoC peripherals, 1008 MiB to 1 GiB
    .rept 512 - PERIPHERALS_BASE / BLOCK_SIZE
    .quad boot_pa + BOOT_DEV_BLOCK
    .set boot_pa, boot_pa + BLOCK_SIZE
    .endr

    .balign 4096
boot_3rd_level_local:
    // [0]: ARM local peripherals
    .quad ARM_LOCAL_PERIPHERALS_BASE + BOOT_DEV_BLOCK
    // [1..511]: invalid
    .fill 511, 8, 0


    .section ".text"

// void mmu_boot_enable(void)
//
// Turns on the MMU with the boot page table. Call it from boot.S at EL1, with
// the MMU off, and after you have zeroed .bss (it sets mmu_active, which is
// in .bss). It uses only x0 and x1, and no stack.
//
// The function returns with the MMU on, to the low (identity-mapped) address it
// was called from. From then on, both the low and the high address of any kernel
// code or data work.
    .globl mmu_boot_enable
mmu_boot_enable:
    // 1. The memory types that AttrIndx refers to (see vm/mmu_regs.h).
    ldr  x0, =MAIR_VALUE
    msr  MAIR_EL1, x0

    // 2. How to translate: 48-bit virtual addresses, 4 KiB pages, TTBR0 only.
    //    The IPS field says how many bits a physical address has; we copy it
    //    from a system register that indicates what the Raspberry Pi CPU
    //    supports (PARange in ID_AA64MMFR0_EL1).
    ldr  x0, =TCR_VALUE
    mrs  x1, ID_AA64MMFR0_EL1
    and  x1, x1, #MMFR_PARANGE_MASK
    orr  x0, x0, x1, lsl #TCR_IPS_POS
    msr  TCR_EL1, x0

    // 3. Set where the top-level table is. TTBR0_EL1 stores a *physical*
    //    address.
    adrp x0, boot_pagetable
    msr  TTBR0_EL1, x0

    // 4. Forget any translations the TLB holds from before we started (as
    //    tlb_flush_all does), and make sure the CPU sees the new MAIR, TCR,
    //    and TTBR0 values before the MMU turns on.
    dsb  ish
    tlbi vmalle1is
    dsb  ish
    isb

    // 5. Turn on the MMU. The caches stay off.
    ldr  x0, =(SCTLR_VALUE_MMU_DISABLED | SCTLR_MMU_ENABLED)
    msr  SCTLR_EL1, x0
    isb                         // every later instruction is translated

    // 6. mmu_active = true (see vm/mmu_macros.h). This store goes through
    //    the identity map: adrp still gives a low address.
    adrp x0, mmu_active
    mov  w1, #1
    strb w1, [x0, #:lo12:mmu_active]

    ret
