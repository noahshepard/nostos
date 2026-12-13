#ifndef _DRIVERS_SD_H
#define _DRIVERS_SD_H

#include "memlayout.h"
#include "types.h"

// SD card driver for the Raspberry Pi 3's "EMMC" controller: an Arasan SD
// host controller that follows the SD Host Controller (SDHCI) standard,
// with a few Broadcom quirks. See the BCM2835 ARM Peripherals datasheet,
// chapter 5, and the SD Association's simplified Physical Layer and Host
// Controller specifications (free from sdcard.org).
//
// The card is an array of 512-byte *sectors*, numbered from 0. Everything
// above this driver (the partition table, the buffer cache, and the file
// systems) talks to it in sectors.
//
// Two ways to wait for the card:
//
//  - Polling, at boot. sd_init() and any transfer before
//    sd_start_interrupts() spin on the controller's status register. There
//    is no process yet that could block, and nothing else to run.
//
//  - Interrupts, once processes run. A transfer starts the first command,
//    then block()s the calling process. The controller interrupts when it
//    needs attention (a command finished, the next 512 bytes can be moved,
//    or something went wrong), and sd_interrupt() moves the data and starts
//    the next command, all at interrupt time. Only when the whole transfer
//    is done (or failed) does it wakeup() the process. Meanwhile, other
//    processes run.

#define SD_SECTOR_SIZE 512

// The EMMC controller is peripheral IRQ 62, i.e. bit 62 - 32 = 30 of bank 2
// (IRQ_PENDING_2 / ENABLE_IRQS_2 in interrupts.h).
#define SD_IRQ (1u << 30)

// Initialize the controller and the card, by polling. Returns 0, or -1 if
// there is no card or it does not work. Call it once, at boot, before any
// other function here.
int sd_init(void);

// The card's size, in sectors (0 if there is no card).
uint64 sd_num_sectors(void);

// Read `count` sectors, starting at sector `sector`, into `buf`
// (count * 512 bytes). Returns 0, or -1 on an error (including sectors
// past the end of the card).
//
// Once sd_start_interrupts() has been called, this blocks the calling
// process, so it must only be called from a process's system call, and
// never from an interrupt handler.
int sd_read(uint64 sector, uint32 count, void* buf);

// Write `count` sectors from `buf` to the card, starting at sector
// `sector`. Returns 0, or -1 on an error. The same rules as sd_read().
int sd_write(uint64 sector, uint32 count, const void* buf);

// Switch from polling to interrupts. Call this once, just before the first
// process starts running: from then on, every transfer blocks its caller.
// Also enables the EMMC's interrupt in the interrupt controller. In a
// kernel built with SD_POLLED=1, it does nothing, and the driver polls
// forever.
void sd_start_interrupts(void);

// The EMMC's interrupt handler. Call it from handle_interrupt() whenever
// IRQ_PENDING_2 has SD_IRQ set. Never blocks.
void sd_interrupt(void);

// Statistics, for testing: how many transfers (calls to sd_read() and
// sd_write()) waited for an interrupt, how many polled, and how many
// interrupts the driver handled.
struct sd_stats {
  uint64 irq_transfers;
  uint64 polled_transfers;
  uint64 interrupts;
  uint64 sectors_read;
  uint64 sectors_written;
};
void sd_get_stats(struct sd_stats* out);

#endif  // _DRIVERS_SD_H
