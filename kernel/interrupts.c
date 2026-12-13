#include "interrupts.h"

#include "compositor.h"
#include "console.h"
#include "context.h"
#include "drivers/sd.h"
#include "drivers/timer.h"
#include "drivers/uart.h"
#include "printf.h"
#include "proc.h"
#include "scheduling.h"
#include "types.h"
#include "utils.h"

void enable_interrupt_controller(void) {
    mmio_write32(CORE0_TIMER_IRQ_CTRL,
                 (0b1 << 1));  // enables IRQ timer for core 0
    mmio_write32(ENABLE_IRQS_2, (0b1 << PL011_UART_IRQ_BIT));
}

void peripheral_interrupt() {
    uint32 p_interrupt_source = mmio_read32(IRQ_PENDING_2);

    if (p_interrupt_source & UART_IRQ) {
        uart_interrupt();
        p_interrupt_source &= ~UART_IRQ;
    }
    if (p_interrupt_source & SD_IRQ) {
        sd_interrupt();
        p_interrupt_source &= ~SD_IRQ;
    }

    if (p_interrupt_source) {
        panic("Unexpected peripheral interrupt: %x!\r\n", p_interrupt_source);
    }
}

void handle_interrupt(context_t* trapframe) {
    uint32 interrupt_src = mmio_read32(CORE0_INTERRUPT_SOURCE);
    current_proc->context = trapframe;

    if (interrupt_src & 0b10) {
        timer_interrupt();
    } else if (interrupt_src & (0b1 << 8)) {
        peripheral_interrupt();
    } else {
        panic(
            "Unexpected non-timer interrupt: %x!\r\n PID %lu, with proc "
            "state "
            "%lx\r\n",
            interrupt_src, current_proc->pid, trapframe->spsr_el1);
    }
    restore_context(trapframe);
}

void enable_interrupts(void) {
    __asm__ volatile("msr DAIFCLR, #2" : : : "memory");
}

uint64 disable_interrupts(void) {
    uint64 curr_daif;
    __asm__ volatile("mrs %0, DAIF" : "=r"(curr_daif));
    __asm__ volatile("msr DAIFSET, #2" : : : "memory");

    return curr_daif;
}

void restore_interrupts(uint64 flags) {
    __asm__ volatile("msr DAIF, %0" : : "r"(flags) : "memory");
}

size_t refresh_ticks_left = REFRESH_TICKS;
size_t scheduler_ticks_left = QUANTUM_TICKS;

void scale_scheduler_ticks(size_t x) {
    scheduler_ticks_left = QUANTUM_TICKS * x;
}

[[noreturn]] void select_timer_interrupt() {
    refresh_ticks_left--;
    scheduler_ticks_left--;

    if (!refresh_ticks_left) {
        compositor_tick();
        refresh_ticks_left = REFRESH_TICKS;
    }

    if (!scheduler_ticks_left) {
        yield_callback();
    }
    resume(current_proc);
}
