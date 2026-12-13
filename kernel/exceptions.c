#include "context.h"
#include "printf.h"
#include "proc.h"
#include "scheduling.h"
#include "signal.h"
#include "syscall.h"
#include "types.h"
#include "utils.h"
#include "vm/fault.h"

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
        fault_print(&f);
        panic("");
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
        printf("[kernel]: killing process of PID: %lu (%s)\r\n",
               current_proc->pid, current_proc->name);
        fault_print(&f);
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
