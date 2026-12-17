#include "context.h"
#include "kalloc.h"
#include "printf.h"
#include "proc.h"
#include "scheduling.h"
#include "signal.h"
#include "syscall.h"
#include "types.h"
#include "utils.h"
#include "vm/fault.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_map.h"
#include "vm/mmu_regs.h"
#include "vm/tlb.h"

static void exception_class_string_conv(uint32 ec, char* str, size_t n) {
    const char* name;
    switch (ec) {
        case 0x00:
            name = "Undefined Instruction/Unknown reason";
            break;
        case 0x01:
            name = "Trapped WFI/WFE instruction";
            break;
        case 0x0E:
            name = "Illegal Execution state";
            break;
        case 0x18:
            name = "Trapped MSR/MRS/system instruction";
            break;
        case 0x20:
            name = "Instruction Abort from lower EL";
            break;
        case 0x21:
            name = "Instruction Abort from same EL";
            break;
        case 0x22:
            name = "PC alignment fault";
            break;
        case 0x24:
            name = "Data Abort from lower EL";
            break;
        case 0x25:
            name = "Data Abort from same EL";
            break;
        case 0x26:
            name = "SP alignment fault";
            break;
        case 0x3C:
            name = "BRK instruction";
            break;
        default:
            name = "Unrecognized exception class";
            break;
    }
    strcpy_s(str, n, name);
}

static const char* ap_name(uint64 desc) {
    switch (desc & DESC_AP_MASK) {
        case DESC_AP_EL1_RW:
            return "EL1 RW / EL0 none";
        case DESC_AP_ALL_RW:
            return "EL1 RW / EL0 RW";
        case DESC_AP_EL1_RO:
            return "EL1 RO / EL0 none";
        default:
            return "EL1 RO / EL0 RO";
    }
}

// Walks the page table that translates va (TTBR1 for the high half, TTBR0
// otherwise, as the MMU would) and prints the descriptor at every level, so a
// fault can be traced to the exact entry that caused it.
static void print_walk(uint64 va) {
    uint64 ttbr;
    const char* reg;
    if ((va >> 48) == 0xFFFF) {
        __asm__ volatile("mrs %0, TTBR1_EL1" : "=r"(ttbr));
        reg = "TTBR1_EL1";
    } else {
        __asm__ volatile("mrs %0, TTBR0_EL1" : "=r"(ttbr));
        reg = "TTBR0_EL1";
    }
    printf("- Page table walk (%s = %lx):\r\n", reg, ttbr);

    pagetable_t pt = (pagetable_t)mmu_pa_to_ptr(ttbr & DESC_ADDR_MASK);
    for (int l = 0; l <= 3; l++) {
        uint64 idx = (va >> (39 - 9 * l)) & 0x1FF;
        uint64 desc = pt[idx];
        printf("    L%d[%lu] = %lx", l, idx, desc);

        if (!(desc & DESC_VALID)) {
            printf("  (invalid)\r\n");
            return;
        }
        if (l < 3 && !(desc & DESC_TABLE)) {
            printf("  (block mapping, walk stops)\r\n");
            return;
        }
        if (l < 3) {
            printf("  -> table at pa %lx\r\n", desc & DESC_ADDR_MASK);
            pt = (pagetable_t)mmu_pa_to_ptr(desc & DESC_ADDR_MASK);
            continue;
        }

        printf(
            "\r\n      pa %lx, AP: %s, AF=%u, PXN=%u, UXN=%u, COW=%u, "
            "NO_COPY=%u\r\n",
            desc & DESC_ADDR_MASK, ap_name(desc), (uint32) !!(desc & DESC_AF),
            (uint32) !!(desc & DESC_NX_KERNEL),
            (uint32) !!(desc & DESC_NX_USER), (uint32) !!(desc & DESC_COW),
            (uint32) !!(desc & DESC_NO_COPY));
    }
}

// Prints everything we know about a page fault: raw registers, the decoded
// syndrome, the current process, and the page table entries for the address.
static void print_fault_details(const struct fault* f) {
    uint32 ec = (uint32)((f->esr >> 26) & 0b111111);
    char ec_str[64];
    exception_class_string_conv(ec, ec_str, sizeof(ec_str));

    printf("- Summary: ");
    fault_print(f);
    printf("- Exception Class: %x (%s)\r\n", ec, ec_str);
    printf("- ESR_EL1: %lx (FSC %x, WnR=%u, S1PTW=%u, CM=%u)\r\n", f->esr,
           (uint32)(f->esr & 0x3F), (uint32)((f->esr >> 6) & 1),
           (uint32)((f->esr >> 7) & 1), (uint32)((f->esr >> 8) & 1));
    printf("- FAR_EL1: %lx\r\n", f->addr);
    printf("- ELR_EL1: %lx\r\n", f->pc);
    printf("- Current process: PID %lu (%s), pt_l0 %p\r\n", current_proc->pid,
           current_proc->name, current_proc->pt_l0);
    print_walk(f->addr);
}

void handle_el1_sync() {
    uint64 esr;
    __asm__ volatile("mrs %0, ESR_EL1" : "=r"(esr));
    uint64 elr;
    __asm__ volatile("mrs %0, ELR_EL1" : "=r"(elr));
    uint64 far;
    __asm__ volatile("mrs %0, FAR_EL1" : "=r"(far));

    struct fault f;
    if (fault_decode(esr, elr, &f)) {
        printf("Kernel Page Fault!\r\n");
        print_fault_details(&f);
        panic("kernel page fault at %lx (pc %lx)\r\n", f.addr, f.pc);
    }

    panic(
        "Exception from EL1 of class: %x occurred at instruction: %lx, with "
        "data "
        "address: %lx\r\n",
        (uint32)((esr >> 26) & 0b111111), elr, far);
}

void handle_el0_sync(context_t* ctx) {
    (void)ctx;
    uint64 esr;
    __asm__ volatile("mrs %0, ESR_EL1" : "=r"(esr));
    uint64 far;
    __asm__ volatile("mrs %0, FAR_EL1" : "=r"(far));

    current_proc->context = ctx;

    struct fault f;
    if (fault_decode(esr, ctx->elr_el1, &f)) {
        if (f.write && f.type == FAULT_PERMISSION) {
            uint64* desc = pagetable_walk(current_proc->pt_l0, f.addr);
            if (desc && ((*desc) & DESC_COW)) {
                *desc &= (~DESC_AP_MASK);
                *desc &= (~DESC_COW);
                *desc |= (DESC_AP_ALL_RW);

                uint64* old_page = mmu_pa_to_ptr(*desc & DESC_ADDR_MASK);
                if (n_kref(old_page) == 1) {
                    tlb_flush_va(f.addr);
                    resume(current_proc);
                }

                uint64* kpage = kalloc();
                if (kpage) {
                    memcpy(kpage, old_page, PAGE_SIZE);
                    kfree(old_page);
                    *desc &= (~DESC_ADDR_MASK);
                    *desc |= (uint64)mmu_ptr_to_pa(kpage);

                    tlb_flush_va(f.addr);
                    resume(current_proc);
                }
            }
        }

        printf("[kernel]: killing process of PID: %lu (%s)\r\n",
               current_proc->pid, current_proc->name);
        print_fault_details(&f);
        ctx->gprs[0] = -1;
        sys_exit(ctx);
    }

    uint32 exception_class = (uint32)((esr >> 26) & 0b111111);

    if (exception_class == 0x15) {
        uint16 syscall_no = (uint16)(esr & 0xFFFF);
        handle_syscall(ctx, syscall_no);
        return;  // unreachable
    }

    current_proc->signals |= (1 << SIGKILL);

    printf("Killed User Process with PID: %lu (%s) after Exception Occured\r\n",
           current_proc->pid, current_proc->name);

    char ec_str[64];
    exception_class_string_conv(exception_class, ec_str, 64);

    printf("- Exception Class: %x (%s)\r\n", exception_class, ec_str);
    printf("- ELR_EL1: %lx\r\n", ctx->elr_el1);
    if (exception_class >= 0x20 && exception_class <= 0x25) {
        printf("- FAR_EL1: %lx\r\n", far);
    }
    resume(current_proc);
}
