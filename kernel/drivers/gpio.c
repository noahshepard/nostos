#include "gpio.h"

#include "utils.h"

void gpio_init() {
    uint32 func_sel = mmio_read32(GPFSEL1);
    func_sel &= ~(0b111111111 << 12);  // clears function bits.
    func_sel |= (0b111100100 << 12);
    mmio_write32(GPFSEL1, func_sel);

    mmio_write32(GPPUD, 0);
    delay_cycles(150);
    mmio_write32(GPPUDCLK0, (0b1 << 14) | (0b1 << 15) | (0b1 << 16));
    delay_cycles(150);
    mmio_write32(GPPUDCLK0, 0);
}