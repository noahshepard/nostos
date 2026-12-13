#ifndef _INTERRUPTS_H
#define _INTERRUPTS_H

#include "memlayout.h"
#include "proc.h"
#include "types.h"

// Add any necessary definitions here.
#define CORE0_TIMER_IRQ_CTRL (ARM_LOCAL_PERIPHERALS_BASE + 0x40)
#define CORE0_INTERRUPT_SOURCE (ARM_LOCAL_PERIPHERALS_BASE + 0x60)

#define IRQ_PENDING_2 (PERIPHERALS_BASE + 0xB208)
#define ENABLE_IRQS_2 (PERIPHERALS_BASE + 0xB214)

#define PL011_UART_IRQ_BIT 25
#define UART_IRQ (1u << PL011_UART_IRQ_BIT)

// Declare public functions like `handle_interrupt` and `enable_interrupts`
// here!
void enable_interrupt_controller(void);
void handle_interrupt(context_t* trapframe);

void select_timer_interrupt();

void enable_interrupts(void);
uint64 disable_interrupts(void);
void restore_interrupts(uint64 flags);

void scale_scheduler_ticks(size_t x);

#endif  // _INTERRUPTS_H
