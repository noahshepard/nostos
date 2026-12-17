#ifndef _MMU_REGS_H
#define _MMU_REGS_H

// **IMPORTANT NOTE!!!**
// This is a rare header file that gets included by both assembly code
// (vm/mmu_boot.S) and C code. Hence, it must be syntatically valid for both the
// assembler and the C compiler. The assembler understands neither C types nor
// C's ULL (unsigned long long) suffix, so:
//   - we write every constant inside U64C(...), which adds the ULL suffix only
//     when the C compiler reads this file;
//   - anything that only makes sense in C is inside #ifndef __ASSEMBLER__,
//     as the assembler automatically sets the __ASSEMBLER__ variable when it
//     reads this file.
// Please keep it that way if you add your own attribute sets.
#ifdef __ASSEMBLER__
#define U64C(x) x
#else
#define U64C_PASTE(x) x##ULL
#define U64C(x) U64C_PASTE(x)
#endif

#ifndef __ASSEMBLER__
#include "memlayout.h"
#include "mmu_macros.h"
#include "types.h"

// Every page table holds this many 64-bit descriptors.
#define TABLE_ENTRIES (PAGE_SIZE / sizeof(uint64))
#endif

// Descriptor bits. Appendix A of the handout describes them in detail.

// Bit 0 (valid): if 0, the descriptor is invalid, and any access through it
// faults.
#define DESC_VALID (U64C(1) << 0)

// Bit 1 (type): in a top-level, 2nd-level, or 3rd-level table, 1 means that
// the descriptor points to the next table down (0 would map a whole block). In
// a last-level table, this bit must be 1.
#define DESC_TABLE (U64C(1) << 1)
#define DESC_PAGE (U64C(1) << 1)

// Bits 47-12 (output address): the physical address of the next table, or of
// the page.
#define DESC_ADDR_MASK U64C(0x0000FFFFFFFFF000)

// Bits 4-2 of a page descriptor (AttrIndx): which 8-bit slot of MAIR_EL1
// describes the memory type of this page.
#define DESC_ATTRINDX(i) ((U64C(0b111) & (i)) << 2)

// Bits 7-6 of a page descriptor (AP): who can read and write this page.
// NOTE: The hardware never lets EL1 execute a page that EL0 can write, so
// kernel code must not sit in a page mapped with DESC_AP_ALL_RW.
#define DESC_AP_EL1_RW (U64C(0b00) << 6)  // EL1 read/write, EL0 no access
#define DESC_AP_ALL_RW (U64C(0b01) << 6)  // EL1 and EL0 read/write
#define DESC_AP_EL1_RO (U64C(0b10) << 6)  // EL1 read-only, EL0 no access
#define DESC_AP_ALL_RO (U64C(0b11) << 6)  // EL1 and EL0 read-only
#define DESC_AP_MASK DESC_AP_ALL_RO

// Bits 9-8 of a page descriptor (SH): shareability of this page.
#define DESC_SH_NON (U64C(0b00) << 8)
#define DESC_SH_OUTER (U64C(0b10) << 8)
#define DESC_SH_INNER (U64C(0b11) << 8)

// Bit 10 of a page descriptor (AF): access flag. If this bit is 0, the first
// access to the page faults.
#define DESC_AF (U64C(1) << 10)

// Bit 53 of a page descriptor (PXN): 1 = the page cannot be executed in EL1.
#define DESC_NX_KERNEL (U64C(1) << 53)

// Bit 54 of a page descriptor (UXN): 1 = the page cannot be executed in EL0.
#define DESC_NX_USER (U64C(1) << 54)

// Bit 55 of a page descriptor (SOFTWARE USE): 1 = the page should be
// copied on the next write
#define DESC_COW (U64C(1) << 55)

// Bit 56 of a page descriptor (SOFTWARE USE): 1 = the page should not be copied
// on fork
#define DESC_NO_COPY (U64C(1) << 56)

// Default attributes, for example for your tests in Quest 2.
// DESC_DEFAULT_PAGE_ATTR maps a page that only EL1 can access (because
// DESC_AP_EL1_RW is 0).
#define DESC_DEFAULT_TABLE_ATTR (DESC_VALID | DESC_TABLE)
#define DESC_DEFAULT_PAGE_ATTR \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(0) | DESC_SH_INNER | DESC_AF)

// MAIR index 0: normal memory
//            1: device memory
//            2: normal non-cachealble memory
// (MAIR_VALUE, below, puts these memory types into these slots.)
#define MAIR_IDX_NORMAL 0
#define MAIR_IDX_DEVICE 1
#define MAIR_IDX_NORM_NC 2

// Attributes for a table descriptor, in a top-level, 2nd-level, or 3rd-level
// table:
//   DESC_VALID |  // valid descriptor
//   DESC_TABLE    // points to the next table down
#define DESC_TABLE_ATTR (DESC_VALID | DESC_TABLE)

// Attributes for a last-level descriptor of a kernel code page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor (same bit as
//                                     //   DESC_TABLE)
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_EL1_RO |                  // read-only in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_USER                      // EL0 cannot execute
#define DESC_KERN_CODE_PAGE_ATTR                               \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_EL1_RO | DESC_SH_INNER | DESC_AF | DESC_NX_USER)

// Attributes for a last-level descriptor of a kernel rodata page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor (same bit as
//                                     //   DESC_TABLE)
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_EL1_RO |                  // read-only in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_USER                      // EL0 cannot execute
//   DESC_NX_KERNEL
#define DESC_KERN_RODATA_PAGE_ATTR                             \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_EL1_RO | DESC_SH_INNER | DESC_AF | DESC_NX_USER | DESC_NX_KERNEL)

// Attributes for a last-level descriptor of a user code page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor (same bit as
//                                     //   DESC_TABLE)
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_ALL_RO |                  // read-only in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_KERNEL                    // EL1 cannot execute; EL0 can
#define DESC_CODE_PAGE_ATTR                                    \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_ALL_RO | DESC_SH_INNER | DESC_AF | DESC_NX_KERNEL)

// Attributes for a last-level descriptor of a user data page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_ALL_RW |                  // read/write in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_KERNEL |                  // EL1 cannot execute
//   DESC_NX_USER                      // EL0 cannot execute
#define DESC_DATA_PAGE_ATTR                                    \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_ALL_RW | DESC_SH_INNER | DESC_AF | DESC_NX_KERNEL | DESC_NX_USER)

// Attributes for a last-level descriptor of an el1-only non-cacheable page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_ALL_RW |                  // read/write in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_KERNEL |                  // EL1 cannot execute
//   DESC_NX_USER                      // EL0 cannot execute
#define DESC_NO_CACHE_PAGE_ATTR                                 \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORM_NC) | \
     DESC_AP_EL1_RW | DESC_SH_INNER | DESC_AF | DESC_NX_KERNEL | DESC_NX_USER)

// Attributes for a last-level descriptor of a kernel page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_EL1_RW |                  // read/write in EL1, no access in EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_USER                      // EL0 cannot execute
// PXN is clear, so EL1 can execute these pages. UXN must be set even though
// EL0 has no access: the AP bits only control reads and writes, so a page
// with UXN clear would be execute-only for EL0, and a process could run
// kernel code by jumping into it!
#define DESC_KERN_PAGE_ATTR                                    \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_EL1_RW | DESC_SH_INNER | DESC_AF | DESC_NX_USER)

// Attributes for a last-level descriptor of a device memory page:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor
//   DESC_ATTRINDX(MAIR_IDX_DEVICE) |  // MMIO (MAIR slot 1)
//   DESC_AP_EL1_RW |                  // read/write in EL1, no access in EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_KERNEL |                  // EL1 cannot execute
//   DESC_NX_USER                      // EL0 cannot execute
#define DESC_DEV_PAGE_ATTR                                     \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_DEVICE) | \
     DESC_AP_EL1_RW | DESC_SH_INNER | DESC_AF | DESC_NX_KERNEL | DESC_NX_USER)

// Attributes for a last-level descriptor of a user page with all permissions:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_ALL_RW |                  // read/write in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_KERNEL                    // EL1 cannot execute
#define DESC_RWX_PAGE_ATTR                                     \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_ALL_RW | DESC_SH_INNER | DESC_AF | DESC_NX_KERNEL)

// Attributes for a last-level descriptor of a user page with RW permissions:
//   DESC_VALID |                      // valid descriptor
//   DESC_PAGE |                       // page descriptor
//   DESC_ATTRINDX(MAIR_IDX_NORMAL) |  // normal RAM (MAIR slot 0)
//   DESC_AP_ALL_RW |                  // read/write in EL1 and EL0
//   DESC_SH_INNER |                   // inner shareable
//   DESC_AF |                         // access flag: no fault on first access
//   DESC_NX_KERNEL                    // EL1 cannot execute
#define DESC_RW_PAGE_ATTR                                      \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | \
     DESC_AP_ALL_RW | DESC_SH_INNER | DESC_AF | DESC_NX_KERNEL | DESC_NX_USER)

#define DESC_BASE_PAGE_ATTR                                                    \
    (DESC_VALID | DESC_PAGE | DESC_ATTRINDX(MAIR_IDX_NORMAL) | DESC_SH_INNER | \
     DESC_AF | DESC_NX_KERNEL)

// Put the 8-bit memory attribute attr in slot idx (0-7) of MAIR_EL1.
#define MAIR_ATTR(idx, attr) ((U64C(0xFF) & (attr)) << (8 * (idx)))

// The two memory types that our OS uses (see the background on MAIR in
// Quest 5, Part B of the handout):
//   0xFF = 0b1111'1111: normal memory, write-back cacheable (with read and
//          write allocation) at both the outer (bits 7:4) and the inner
//          (bits 3:0) cache level;
//   0x00 = 0b0000'0000: device memory, nGnRnE (no gathering, no reordering,
//          no early write acknowledgement): the strictest kind there is.
//   0x44 = 0b0100'0100
#define MAIR_NORMAL_WB 0xFF
#define MAIR_DEVICE_nGnRnE 0x00
#define MAIR_NORMAL_NC 0x44

// MAIR_EL1 holds the memory types (normal or device memory, and how normal
// memory is cached) that descriptors refer to with their AttrIndx bits.
// vm/mmu_boot.S loads this value into MAIR_EL1 before it turns on the MMU.
// Slots 2-7 are unused (0).
#define MAIR_VALUE                                    \
    (MAIR_ATTR(MAIR_IDX_NORMAL, MAIR_NORMAL_WB) |     \
     MAIR_ATTR(MAIR_IDX_DEVICE, MAIR_DEVICE_nGnRnE) | \
     MAIR_ATTR(MAIR_IDX_NORM_NC, MAIR_NORMAL_NC))

// ID_AA64MMFR0_EL1 bits 3-0 (PARange): the physical address size of this CPU.
#define MMFR_PARANGE_POS 0
#define MMFR_PARANGE_MASK (U64C(0b1111) << MMFR_PARANGE_POS)

// TCR_EL1: translation control for the TTBR0 (low) address range.
// vm/mmu_boot.S loads TCR_VALUE into TCR_EL1, with the IPS field (the
// physical address size) copied from ID_AA64MMFR0_EL1's PARange field.
#define TCR_T0SZ (U64C(16) << 0)  // bits 5-0: 64 - 16 = 48-bit addresses
#define TCR_IRGN0_WBWA \
    (U64C(0b01) << 8)  // bits 9-8: inner write-back caching for table walks
#define TCR_ORGN0_WBWA \
    (U64C(0b01) << 10)  // bits 11-10: outer write-back caching for table walks
#define TCR_SH0_INNER \
    (U64C(0b11) << 12)  // bits 13-12: table walks are inner shareable
#define TCR_TG0_4K (U64C(0b00) << 14)  // bits 15-14: 4 KB granule
// #define TCR_EPD1 (U64C(1) << 23)  // bit 23: 1 = do not walk TTBR1 (high
// range)
#define TCR_T1SZ (U64C(16) << 16)  // bits 21-16: 64 - 16 = 48-bit addresses
#define TCR_IRGN1_WBWA \
    (U64C(0b01) << 24)  // bits 25-24: inner write-back caching for table walks
#define TCR_ORGN1_WBWA \
    (U64C(0b01) << 26)  // bits 27-26: outer write-back caching for table walks
#define TCR_SH1_INNER \
    (U64C(0b11) << 28)  // bits 29-28: table walks are inner shareable
#define TCR_TG1_4K (U64C(0b00) << 30)  // bits 31-30: 4 KB granule

#define TCR_IPS_POS 32  // bits 34-32: physical address size, from PARange
#define TCR_VALUE                                                              \
    (TCR_T0SZ | TCR_IRGN0_WBWA | TCR_ORGN0_WBWA | TCR_SH0_INNER | TCR_TG0_4K | \
     TCR_T1SZ | TCR_IRGN1_WBWA | TCR_ORGN1_WBWA | TCR_SH1_INNER | TCR_TG1_4K)

#endif  // _MMU_REGS_H
