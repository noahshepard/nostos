// Raspberry Pi 3B (BCM2837 SoC) physical memory layout,
// as defined in official documentation:
// https://www.raspberrypi.org/app/uploads/2012/02/BCM2835-ARM-Peripherals.pdf
//
// except for the following differences:
// - RPi 3 uses a peripheral base address of 0x3F00'0000 rather than
//   0x2000'0000

#ifndef _MEMLAYOUT_H
#define _MEMLAYOUT_H

#define KERNEL_START 0x80000

// Location of the initial kernel stack in physical memory.
// Must be 16-byte aligned.
#define INITIAL_KERNEL_STACK 0x60000

// The virtual address where the kernel's "high map" starts. Physical address
// pa appears in the high map at virtual address KERNEL_VIRTUAL_BASE + pa.
// With VM_ENABLED = 1 in the Makefile, the kernel is linked at its high-map
// addresses (see linker-vm.ld, which has its own copy of this number), and
// vm/mmu_boot.S turns on the MMU before kernel_main runs.
//
// 0x8000'0000'0000 has only bit 47 set: it is the middle of the 48-bit range
// that TTBR0_EL1 translates (index 256 in the top-level page table). This
// leaves room in the high map for all of physical memory, well away from the
// low virtual addresses that processes use.
//
// Keep this a plain number (no ULL suffix): boot.S and vm/mmu_boot.S include
// this file.
#define KERNEL_ADDR_MASK (U64C(0xFFFF) << 48)
#define KERNEL_VIRTUAL_BASE 0xFFFF000000000000
#define KERNEL_PHYS_TO_VIRT(x) (((uint64)(x)) + KERNEL_VIRTUAL_BASE)
#define KERNEL_VIRT_TO_PHYS(x) (((uint64)(x)) - KERNEL_VIRTUAL_BASE)

// Peripherals are mapped starting at 0x3F00'0000, giving 1 MB for I/O memory
// Note that the documentation lists addresses starting at 0x7E00'0000. This is
// where the actual ARM hardware has these peripherals, but they are mapped into
// the SoC's address space at 0x3F00'0000
#define PERIPHERALS_BASE_PHYS 0x3F000000
#define PERIPHERALS_LIMIT_PHYS 0x3FFFFFFF

#define PERIPHERALS_BASE (KERNEL_VIRTUAL_BASE + PERIPHERALS_BASE_PHYS)
#define PERIPHERALS_LIMIT (KERNEL_VIRTUAL_BASE + PERIPHERALS_LIMIT_PHYS)

// "ARM local peripherals" are those peripherals that sit on the ARM CPU
// itself, rather than on the larger RPi SoC (e.g., the GPIO pins are an SoC
// peripheral, but the per-core timer interrupt routing is an ARM local
// peripheral). They are mapped starting at 0x4000'0000, right above the SoC
// peripherals, and are documented separately from them -- see Appendix B.
#define ARM_LOCAL_PERIPHERALS_BASE_PHYS 0x40000000
#define ARM_LOCAL_PERIPHERALS_LIMIT_PHYS 0x4003FFFF  // 256 KiB

#define ARM_LOCAL_PERIPHERALS_BASE \
    (KERNEL_VIRTUAL_BASE + ARM_LOCAL_PERIPHERALS_BASE_PHYS)
#define ARM_LOCAL_PERIPHERALS_LIMIT \
    (KERNEL_VIRTUAL_BASE + ARM_LOCAL_PERIPHERALS_LIMIT_PHYS)

#define KALLOC_BASE 0x10000000   // 256 MiB
#define KALLOC_LIMIT 0x18000000  // 384 MiB: a 128 MiB pool, or 32,768 pages

// Project 4 adds one new region: a kernel stack for every process (Quest 1,
// Part B). Pick a place for NPROC of them that collides with nothing else,
// define it here (or in limits.h), and add it to your memory layout diagram:
#define PHYS_KSTACK_START 0x510000lu
#define KSTACK_START KERNEL_PHYS_TO_VIRT(PHYS_KSTACK_START)
#define KSTACK_SIZE 0x4000lu

// The pool of physical pages that kalloc() hands out. This must be a
// page-aligned region of RAM that collides with nothing else (including your
// process slots, until Project 5, Quest 4 removes them). Define it here,
// and add it to your memory layout diagram. For a 128 MiB pool:
//
// #define KALLOC_BASE YOUR_CHOSEN_VALUE   // e.g., 0x10000000 (256 MiB)
// #define KALLOC_LIMIT YOUR_CHOSEN_VALUE  // e.g., 0x18000000 (384 MiB)

// Project 5: the layout of every process's address space, and a
// region of physical memory with a canvas for each process table entry.
#define USER_MIN_VA 0x10000  // VA where user/procs.ld starts every program
#define USER_CANVAS_BASE 0x100000000
#define USER_STACK_TOP 0x8000000000
#define USER_STACK_SIZE 0x4000
#define CANVASES_BASE 0x20000000
#define CANVAS_SIZE \
    (PAGE_ALIGN_UP(FB_HEIGHT * FB_WIDTH * (FB_DEPTH / 8)) + PAGE_SIZE)

// Trampoline to user-reachable functions (like yield or printf).
// This is essentially an array of function pointers at a known location, so
// that programs can use these functions as a library.
//
// The pointers get initialized in `kernel_main` (kernel.c) to point to the
// actual machine code. User programs can then call kernel functions by simply
// following those pointers (even though they weren't compiled together with
// the kernel).
// TODO: you'll need to change F_BASE in Quest 3 of Project 1.
#define F_BASE 0x510000

#endif  // _MEMLAYOUT_H
