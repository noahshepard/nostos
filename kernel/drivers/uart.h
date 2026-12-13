#ifndef _DRIVERS_UART_H
#define _DRIVERS_UART_H

#include "memlayout.h"
#include "types.h"

// PL011 UART (p. 175ff, §13; note errata)
//
// TODO: You'll need to change all offsets below from 0x0 to their true
// value (0x0 is a placeholder). We also only give you the UART_BASE
// constant and one example register (UART_DR). You will need to fill in
// the entries for the necessary registers and their offsets based on the
// information in the BCM2835 ARM Peripherals datasheet or the PL011 UART
// datasheet.
#define UART_BASE (PERIPHERALS_BASE + 0x201000U)
#define UART_DR (UART_BASE + 0x0U)     // data register
#define UART_FR (UART_BASE + 0x18U)    // flag register
#define UART_IBRD (UART_BASE + 0x24U)  // integer baud-rate divisor register
#define UART_FBRD (UART_BASE + 0x28U)  // fractional baud-rate divisor register
#define UART_LCRH (UART_BASE + 0x2cU)  // line control register
#define UART_CR (UART_BASE + 0x30U)    // control register
#define UART_IFLS (UART_BASE + 0x34U)  // interrupt FIFO level select regiter
#define UART_IMSC (UART_BASE + 0x38U)  // interrupt mask set/clear register
#define UART_MIS (UART_BASE + 0x40U)   // masked interrupt status register
#define UART_ICR (UART_BASE + 0x44U)   // interrupt clear register

#define UART_RXI_POS 4U
#define UART_RTI_POS 6U

// Declare public functions like `uart_init` here!

void uart_init();

void uart_send_char(char c);
void uart_send_string(const char* s);

void uart_interrupt();

#endif  // _DRIVERS_UART_H
