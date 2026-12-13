#include "uart.h"

#include "console.h"
#include "gpio.h"
#include "printf.h"
#include "utils.h"

void uart_init() {
    gpio_init();

    mmio_write32(UART_CR, 0);
    mmio_write32(UART_IBRD, 26);
    mmio_write32(UART_FBRD, 3);
    mmio_write32(UART_LCRH, (0b11 << 5) | (0b1 << 4));
    // enables 8 bit words (0b11); enables FIFOs (0b1)
    mmio_write32(UART_CR, (0b1 << 15) | (0b1 << 9) | (0b1 << 8) | 0b1);
    // enables Clear-To-Send, Recieve, Transmit, UART

    mmio_write32(UART_IMSC, (0b1 << UART_RXI_POS) | (0b1 << UART_RTI_POS));
}

void uart_send_char(char c) {
    uint8 txff;
    do {
        txff = mmio_read32(UART_FR) & (0b1 << 5);
    } while (txff);

    mmio_write32(UART_DR, c);
}

void uart_send_string(const char* s) {
    while (s[0] != '\0') {
        uart_send_char(s[0]);
        s++;
    }
}

void uart_interrupt() {
    mmio_write32(UART_ICR, (0b1 << UART_RTI_POS) | (0b1 << UART_RXI_POS));
    uint8 rxfe = mmio_read32(UART_FR) & (0b1 << 4);
    uint8 data;
    while (!rxfe) {
        data = mmio_read32(UART_DR) & 0xFF;
        console_handle_input(data);
        rxfe = mmio_read32(UART_FR) & (0b1 << 4);
    }
}
