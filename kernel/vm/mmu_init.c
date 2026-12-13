#include "mmu_init.h"

#include "aarch64.h"
#include "debug.h"
#include "drivers/fb.h"
#include "limits.h"
#include "memlayout.h"
#include "mmu_macros.h"
#include "mmu_map.h"
#include "mmu_regs.h"
#include "mmu_switch.h"
#include "printf.h"
#include "utils.h"
#include "vm/mmu_macros.h"

// The parts of the kernel image, as linker-vm.ld lays them out. Each boundary
// is page-aligned and, like every symbol, a high (virtual) address:
// KERNEL_VIRT_TO_PHYS() gives its physical address.
//
//   [kernel_begin, text_end)                   code
//   [text_end, rodata_end)                     read-only data
//   [rodata_end, elf_executables_begin)        data and bss
//   [elf_executables_begin, kernel_image_end)  the embedded user programs

uint8 kttbr0_mem[PAGE_SIZE] __attribute__((aligned(4096))) = {0};
uint8 kttbr1_mem[PAGE_SIZE] __attribute__((aligned(4096))) = {0};
pagetable_t kernel_ttbr0 = (pagetable_t)kttbr0_mem;
pagetable_t kernel_ttbr1 = (pagetable_t)kttbr1_mem;

int mmu_map_kernel(pagetable_t pagetable) {
    DEBUG(printf("Entering mmu_map_kernel\r\n"));
    if (!pagetable) return -1;

    // Maps Kernel Code [kernel_begin, text_end)
    int ret = pagetable_add_range_mapping(
        pagetable, (uint64)kernel_begin, KERNEL_VIRT_TO_PHYS(kernel_begin),
        text_end - kernel_begin, DESC_KERN_CODE_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map kernel code (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Kernel Code!\r\n"));

    // Maps kernel read-only data [text_end, rodata_end)
    ret = pagetable_add_range_mapping(
        pagetable, (uint64)text_end, KERNEL_VIRT_TO_PHYS(text_end),
        rodata_end - text_end, DESC_KERN_RODATA_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map kernel rodata (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Kernel Read-only Data!\r\n"));

    // Maps kernel read-only data [rodata_end, elf_executables_begin)
    ret = pagetable_add_range_mapping(
        pagetable, (uint64)rodata_end, KERNEL_VIRT_TO_PHYS(rodata_end),
        elf_executables_begin - rodata_end, DESC_KERN_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map kernel bss + data (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Kernel BSS + Data!\r\n"));

    // Maps elf images [elf_executables_begin, kernel_image_end)
    ret =
        pagetable_add_range_mapping(pagetable, (uint64)elf_executables_begin,
                                    KERNEL_VIRT_TO_PHYS(elf_executables_begin),
                                    __user_shared_start - elf_executables_begin,
                                    DESC_KERN_RODATA_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map elf images (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped ELF Images!\r\n"));

    // Maps shared user functions [__user_shared_start, __user_shared_end]
    ret = pagetable_add_range_mapping(pagetable, (uint64)__user_shared_start,
                                      KERNEL_VIRT_TO_PHYS(__user_shared_start),
                                      __user_shared_end - __user_shared_start,
                                      DESC_CODE_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map user shared functions (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped User Shared Lib!\r\n"));

    // Maps initial kernel stack
    ret = pagetable_add_range_mapping(
        pagetable, KERNEL_PHYS_TO_VIRT(INITIAL_KERNEL_STACK - PAGE_SIZE),
        INITIAL_KERNEL_STACK - PAGE_SIZE, PAGE_SIZE, DESC_KERN_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map inital kernel stack (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Initial Kernel Stack!\r\n"));

    // Maps Process Kernel Stacks
    ret =
        pagetable_add_range_mapping(pagetable, KSTACK_START, PHYS_KSTACK_START,
                                    KSTACK_SIZE * N_PROC, DESC_KERN_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map process kernel stacks (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Kernel Stacks!\r\n"));

    // Maps Kalloc Pool
    ret = pagetable_add_range_mapping(
        pagetable, KERNEL_PHYS_TO_VIRT(KALLOC_BASE), KALLOC_BASE,
        KALLOC_LIMIT - KALLOC_BASE, DESC_KERN_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map kalloc pool (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Kalloc Pool!\r\n"));

    // Maps Process Canvases
    ret = pagetable_add_range_mapping(
        pagetable, KERNEL_PHYS_TO_VIRT(CANVASES_BASE), CANVASES_BASE,
        N_PROC * CANVAS_SIZE, DESC_KERN_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map process canvases (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped process canvases!\r\n"));

    // Maps Framebuffer Pixels
    ret = pagetable_add_range_mapping(
        pagetable, (uintptr_t)fb_info->pixels,
        KERNEL_VIRT_TO_PHYS(fb_info->pixels),
        PAGE_ALIGN_UP(fb_info->pitch * fb_info->height * 2),
        DESC_NO_CACHE_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map frame buffer (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped Framebuffer\r\n"));

    // Maps Externel MMIO
    ret = pagetable_add_range_mapping(
        pagetable, PERIPHERALS_BASE, PERIPHERALS_BASE_PHYS,
        PAGE_ALIGN_UP(PERIPHERALS_LIMIT - PERIPHERALS_BASE),
        DESC_DEV_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map externel MMIO (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped externel MMIO\r\n"));

    // Maps ARM MMIO
    ret = pagetable_add_range_mapping(
        pagetable, ARM_LOCAL_PERIPHERALS_BASE, ARM_LOCAL_PERIPHERALS_BASE_PHYS,
        PAGE_ALIGN_UP(ARM_LOCAL_PERIPHERALS_LIMIT - ARM_LOCAL_PERIPHERALS_BASE),
        DESC_DEV_PAGE_ATTR);
    if (ret < 0) {
        printf("Failed to map ARM mmio (%d)\r\n", ret);
        return -1;
    }
    DEBUG(printf("Mapped ARM mmio\r\n"));

    return 0;
}

void mmu_init(void) {
    if (mmu_map_kernel(kernel_ttbr1) < 0) {
        panic("[kernel]: unable to map kernel TTBR1!\r\n");
    }

    mmu_switch_ttbr1(mmu_ptr_to_pa(kernel_ttbr1));
    DEBUG(printf("Kernel ttbr1 sucessfully initialized!\r\n"));

    mmu_switch_ttbr0(mmu_ptr_to_pa(kernel_ttbr0));
    DEBUG(printf("Kernel ttbr0 sucessfully initialized!\r\n"));

    uint64 sctlr;
    __asm__ volatile("mrs %0, SCTLR_EL1" : "=r"(sctlr));
    __asm__ volatile("msr SCTLR_EL1, %0" ::"r"(sctlr | SCTLR_D_CACHE_ENABLED |
                                               SCTLR_I_CACHE_ENABLED));
    __asm__ volatile("isb" ::: "memory");
    DEBUG(printf("Caches Enabled!\r\n"));
}
