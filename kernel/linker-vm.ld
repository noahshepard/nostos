/* This is a "linker script". The linker is a program that combines multiple
 * files that contain machine code ("object files") into a single file that can
 * be loaded into memory and executed.
 *
 * The linker script determines how the executable file is structured and where
 * in memory the different parts of the executable file are loaded. The linker
 * script is written in a special language that is understood by the linker.
 *
 * This script is for a kernel that turns on the MMU: the Makefile uses it
 * instead of linker.ld when VM_ENABLED is 1. It differs from linker.ld in
 * where it links the kernel, and in the page-aligned boundaries between the
 * memory segments of the kernel.
 *
 * The linker calls the two addresses of a section its VMA (virtual memory
 * address: where the code expects to run) and its LMA (load memory address:
 * where it is loaded). The AT(...) syntax sets the LMA of the first section,
 * and every later section keeps the same distance between its VMA and its
 * LMA.
 */

/* Must match KERNEL_VIRTUAL_BASE in memlayout.h. (The linker cannot include
 * C header files.) */
KERNEL_VIRTUAL_BASE = 0xFFFF000000000000;

/* Where the firmware loads kernel8.img in physical memory. */
KERNEL_LOAD_ADDRESS = 0x80000;

SECTIONS
{
    /* Link the kernel at the high-map address of its load address. */
    . = KERNEL_VIRTUAL_BASE + KERNEL_LOAD_ADDRESS;
    kernel_begin = .;   /* Assembly symbol for the first byte of the kernel */

    /* Sections, names start with a "." */
    .text.boot : AT(KERNEL_LOAD_ADDRESS) { *(.text.boot) }  /* Bootup code */
    .text : { *(.text .text.*) }                           /* Kernel code */

    /* The section boundaries below start on a new page, so that each part of
     * the kernel can get its own page permissions:
     *   code            [kernel_begin, text_end)
     *   read-only data  [text_end, rodata_end)
     *   data and bss    [rodata_end, elf_executables_begin)
     *   user programs   [elf_executables_begin, kernel_image_end) */
    . = ALIGN(4096);
    text_end = .;

    /* Read-only variables, literal strings, and unwinding tables */
    .rodata : { *(.rodata .rodata.*) *(.eh_frame) }
    . = ALIGN(4096);
    rodata_end = .;

    .data : { *(.data .data.*) }    /* Initialized global variables */
    . = ALIGN(0x8);     /* Align the next section to an 8-byte boundary */
    bss_begin = .;      /* Creates an assembly symbol "bss_begin" that points
                           to the beginning of the .bss section. */
    .bss : { *(.bss .bss.*) *(COMMON) }  /* Uninitialized global variables */
    bss_end = .;        /* Assembly symbol "bss_end" that points to the end of
                           the .bss section. */
    kernel_end = .;     /* Assembly symbol to mark the end of kernel code in
                           memory. Useful to refer to memory after. */
    . = ALIGN(4096);    /* Align the next section to a 4KB (page) boundary */
    /* What follows is a special section that contains (ELF-encoded)
     * executables for user programs. We need this section to ensure programs
     * are loaded into memory until we have disk I/O and a file system. */
    elf_executables_begin = .;  /* Assembly symbol */
    .elf_executables : { *(.elf_executables) }  /* User programs */
    elf_executables_end = .;    /* Assembly symbol */
    . = ALIGN(4096); 
    .user_shared : {
        __user_shared_start = .;
        KEEP(*(.user_shared))
        . = ALIGN(4096);
        __user_shared_end = .;
    }
    . = ALIGN(4096);
    kernel_image_end = .;  /* The first page after the kernel image */
}
