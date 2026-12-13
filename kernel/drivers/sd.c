#include "drivers/sd.h"

#include "drivers/mbox.h"
#include "printf.h"
#include "scheduling.h"
#include "sleeplock.h"

#ifndef SD_POLLED
#define SD_POLLED 0  // the Makefile sets this: make SD_POLLED=1
#endif
#include "utils.h"

// This file is self-contained on purpose: it defines every register it
// uses, including the GPIO and interrupt controller ones, so that it does
// not depend on (or collide with) your own gpio.h and interrupts.h. From
// the rest of the kernel it needs only mmio_read32/mmio_write32, printf,
// mbox_call(), and block()/wakeup().

// ---------------------------------------------------------------------------
// EMMC controller registers (BCM2835 ARM Peripherals, §5.4). The layout is
// the standard SDHCI one, but the BCM2835 only allows 32-bit accesses, so
// several 8- and 16-bit SDHCI registers are merged into one 32-bit register
// here.
// ---------------------------------------------------------------------------
#define EMMC_BASE (PERIPHERALS_BASE + 0x300000)
#define EMMC_BLKSIZECNT (EMMC_BASE + 0x04)   // block size and count
#define EMMC_ARG1 (EMMC_BASE + 0x08)         // command argument
#define EMMC_CMDTM (EMMC_BASE + 0x0C)        // command and transfer mode
#define EMMC_RESP0 (EMMC_BASE + 0x10)        // response, bits 31:0
#define EMMC_RESP1 (EMMC_BASE + 0x14)        // ... 63:32 (136-bit responses)
#define EMMC_RESP2 (EMMC_BASE + 0x18)        // ... 95:64
#define EMMC_RESP3 (EMMC_BASE + 0x1C)        // ... 127:96
#define EMMC_DATA (EMMC_BASE + 0x20)         // data port (32 bits at a time)
#define EMMC_STATUS (EMMC_BASE + 0x24)       // what the controller is doing
#define EMMC_CONTROL0 (EMMC_BASE + 0x28)     // bus width, ...
#define EMMC_CONTROL1 (EMMC_BASE + 0x2C)     // clock, timeouts, resets
#define EMMC_INTERRUPT (EMMC_BASE + 0x30)    // events (write 1 to clear)
#define EMMC_IRPT_MASK (EMMC_BASE + 0x34)    // which events are recorded
#define EMMC_IRPT_EN (EMMC_BASE + 0x38)      // which events raise the IRQ
#define EMMC_SLOTISR_VER (EMMC_BASE + 0xFC)  // SDHCI version (bits 23:16)

// EMMC_CMDTM: the command index, what kind of response to expect, and
// whether (and which way) data follows.
#define CMD_INDEX(n) ((uint32)(n) << 24)
#define CMD_RSP_136 (1u << 16)      // 136-bit response (R2)
#define CMD_RSP_48 (2u << 16)       // 48-bit response
#define CMD_RSP_48_BUSY (3u << 16)  // 48-bit response, then card busy
#define CMD_RSP_MASK (3u << 16)
#define CMD_CRCCHK (1u << 19)      // check the response's CRC
#define CMD_IXCHK (1u << 20)       // check the response's command index
#define CMD_ISDATA (1u << 21)      // a data transfer follows
#define TM_DAT_DIR_READ (1u << 4)  // ... from the card to us

// Response types, from the SD Physical Layer spec (§4.9).
#define RESP_R1 (CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK)
#define RESP_R1b (CMD_RSP_48_BUSY | CMD_CRCCHK | CMD_IXCHK)
#define RESP_R2 (CMD_RSP_136 | CMD_CRCCHK)
#define RESP_R3 (CMD_RSP_48)  // the OCR: no CRC, no index
#define RESP_R6 RESP_R1
#define RESP_R7 RESP_R1

// The commands we use. ACMDs are "application" commands: each must be
// preceded by CMD55 (APP_CMD).
#define GO_IDLE_STATE (CMD_INDEX(0))
#define ALL_SEND_CID (CMD_INDEX(2) | RESP_R2)
#define SEND_RELATIVE_ADDR (CMD_INDEX(3) | RESP_R6)
#define SELECT_CARD (CMD_INDEX(7) | RESP_R1b)
#define SEND_IF_COND (CMD_INDEX(8) | RESP_R7)
#define SEND_CSD (CMD_INDEX(9) | RESP_R2)
#define SET_BLOCKLEN (CMD_INDEX(16) | RESP_R1)
#define READ_SINGLE_BLOCK \
    (CMD_INDEX(17) | RESP_R1 | CMD_ISDATA | TM_DAT_DIR_READ)
#define WRITE_BLOCK (CMD_INDEX(24) | RESP_R1 | CMD_ISDATA)
#define APP_CMD (CMD_INDEX(55) | RESP_R1)
#define ACMD_SET_BUS_WIDTH (CMD_INDEX(6) | RESP_R1)
#define ACMD_SD_SEND_OP_COND (CMD_INDEX(41) | RESP_R3)

// EMMC_STATUS
#define SR_CMD_INHIBIT (1u << 0)  // a command is in progress
#define SR_DAT_INHIBIT (1u << 1)  // the data lines are in use (or card busy)

// EMMC_CONTROL0
#define C0_HCTL_DWIDTH (1u << 1)  // 4-bit data bus

// EMMC_CONTROL1
#define C1_CLK_INTLEN (1u << 0)        // internal clock on
#define C1_CLK_STABLE (1u << 1)        // ... and stable
#define C1_CLK_EN (1u << 2)            // SD clock (to the card) on
#define C1_CLK_DIV_MASK (0x3FFu << 6)  // 10-bit divisor, scrambled (below)
#define C1_TOUNIT_MAX (0xEu << 16)     // longest data timeout
#define C1_SRST_HC (1u << 24)          // reset the whole controller
#define C1_SRST_CMD (1u << 25)         // reset the command line
#define C1_SRST_DATA (1u << 26)        // reset the data lines

// EMMC_INTERRUPT, EMMC_IRPT_MASK, EMMC_IRPT_EN
#define INT_CMD_DONE (1u << 0)   // a command has finished
#define INT_DATA_DONE (1u << 1)  // a data transfer has finished
#define INT_WRITE_RDY (1u << 4)  // the controller can take 512 bytes
#define INT_READ_RDY (1u << 5)   // the controller has 512 bytes for us
#define INT_ERRORS 0x01FF8000u   // bits 15 to 24: timeouts, CRC errors, ...
#define INT_ALL 0xFFFFFFFFu

// What makes the controller interrupt us, once we use interrupts.
#define IRQ_EVENTS \
    (INT_CMD_DONE | INT_DATA_DONE | INT_WRITE_RDY | INT_READ_RDY | INT_ERRORS)

// ACMD41's argument and response: the card's operating conditions (OCR).
#define OCR_VOLTAGES 0x00FF8000u  // we can supply 2.7 to 3.6 V
#define OCR_HCS (1u << 30)        // we can do high capacity (SDHC/SDXC)
#define OCR_CCS (1u << 30)        // the card *is* high capacity
#define OCR_READY (1u << 31)      // the card has finished powering up

// Error bits in an R1 response (the card's status register, §4.10.1): the
// card refused the command, e.g. because the address is past its end.
#define R1_ERRORS 0xE4380000u

// The interrupt controller (BCM2835 §7.5), for our one bit in it.
#define IC_ENABLE_IRQS_2 (PERIPHERALS_BASE + 0xB214)

// GPIO registers (BCM2835 §6.1), to connect the controller to the card.
#define GPIO_BASE (PERIPHERALS_BASE + 0x200000)
#define GPIO_GPFSEL(n) (GPIO_BASE + 4 * (n))
#define GPIO_GPPUD (GPIO_BASE + 0x94)
#define GPIO_GPPUDCLK1 (GPIO_BASE + 0x9C)  // pins 32 to 53
#define GPIO_FN_INPUT 0
#define GPIO_FN_ALT3 7

// ---------------------------------------------------------------------------
// Driver state
// ---------------------------------------------------------------------------
static bool card_ok;          // sd_init() succeeded
static bool high_capacity;    // SDHC/SDXC: addressed in sectors, not bytes
static uint32 rca;            // the card's relative address, in bits 31:16
static uint64 nsectors;       // the card's capacity
static uint32 sdhci_version;  // 0: v1, 1: v2, 2: v3
static uint32 base_clock_hz;  // the controller's input clock
static bool use_irqs;         // see sd_start_interrupts()
static struct sleeplock lock = {.locked = false,
                                .name = "sd"};  // one transfer at a time
static struct sd_stats stats;

// The transfer in progress. One sector at a time: for each, we issue a
// single-block read or write, and the controller then tells us when it has
// finished the command (CMD_DONE), when it can move 512 bytes
// (READ_RDY/WRITE_RDY), and when the transfer is complete (DATA_DONE).
// `service()` reacts to these, whether we poll for them or the controller
// interrupts us.
enum xfer_state { XFER_IDLE, XFER_BUSY, XFER_DONE, XFER_FAILED };

static struct {
    volatile enum xfer_state state;
    bool write;
    uint8* buf;     // where the current sector's data goes (or comes from)
    uint64 sector;  // the current sector
    uint32 left;    // sectors still to go, counting the current one
    uint32 error;   // the EMMC_INTERRUPT (or R1) bits of a failure
} xfer;

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------

// The ARM generic timer's counter. We read it directly rather than through
// the timer driver, so that this file works at any point during boot.
static uint64 counter_now(void) {
    uint64 v;
    asm volatile("isb; mrs %0, CNTPCT_EL0" : "=r"(v));
    return v;
}

static uint64 counter_ticks_per_us(void) {
    uint64 hz;
    asm volatile("mrs %0, CNTFRQ_EL0" : "=r"(hz));
    hz &= 0xFFFFFFFF;
    return hz >= 1000000 ? hz / 1000000 : 1;
}

static void delay_us(uint64 us) {
    uint64 end = counter_now() + us * counter_ticks_per_us();
    while (counter_now() < end) {
    }
}

// Wait until (mmio_read32(reg) & mask) == value, for at most `us`
// microseconds. Returns true if it got there.
static bool wait_reg(uint64 reg, uint32 mask, uint32 value, uint64 us) {
    uint64 end = counter_now() + us * counter_ticks_per_us();
    while ((mmio_read32(reg) & mask) != value) {
        if (counter_now() > end) {
            return false;
        }
    }
    return true;
}

// The BCM2835's controller can lose a register write that follows another
// one within two SD clock cycles (a clock domain crossing bug that Linux's
// driver works around in the same way). At 400 kHz, two cycles are 5 us.
// The data port is not affected.
static uint32 write_delay_us = 6;

static void emmc_write(uint64 reg, uint32 value) {
    mmio_write32(reg, value);
    delay_us(write_delay_us);
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

static void gpio_set_function(uint32 pin, uint32 fn) {
    uint64 reg = GPIO_GPFSEL(pin / 10);
    uint32 shift = (pin % 10) * 3;
    mmio_write32(reg, (mmio_read32(reg) & ~(7u << shift)) | (fn << shift));
}

// On a Pi 3, the SD card slot is wired to GPIO pins 48 to 53, which can
// connect it to either of two controllers: the "SD host" (ALT0), which the
// firmware uses to boot, or the EMMC (ALT3), which we use. The EMMC can
// also be connected to the WiFi chip, on pins 34 to 39; we make sure it is
// not, so that only the card answers. (QEMU ignores all of this, and always
// connects the card to the EMMC.)
static void gpio_setup(void) {
    for (uint32 pin = 34; pin <= 39; pin++) {
        gpio_set_function(pin, GPIO_FN_INPUT);
    }
    for (uint32 pin = 48; pin <= 53; pin++) {
        gpio_set_function(pin, GPIO_FN_ALT3);
    }
    // Pull-ups on the clock, command and data lines, as the SD spec wants.
    // The dance with GPPUD and GPPUDCLK1 is the same as for the UART pins.
    mmio_write32(GPIO_GPPUD, 2);  // pull up
    delay_us(5);
    mmio_write32(GPIO_GPPUDCLK1, 0x3Fu << (48 - 32));
    delay_us(5);
    mmio_write32(GPIO_GPPUD, 0);
    mmio_write32(GPIO_GPPUDCLK1, 0);
}

// The controller's input clock, from the firmware (mailbox property
// "get clock rate", clock 1 = EMMC). Every clock we give the card is this
// divided by something.
static uint32 get_base_clock(void) {
    // 64 bytes, 64-byte aligned: the mailbox buffer rules (see mbox.c).
    static volatile uint32 msg[16] __attribute__((aligned(64)));
    msg[0] = sizeof(msg);
    msg[1] = MBOX_REQUEST;
    msg[2] = 0x00030002;  // get clock rate
    msg[3] = 8;           // value buffer size
    msg[4] = 0;
    msg[5] = 1;  // clock id: EMMC
    msg[6] = 0;  // the rate, in Hz, comes back here
    msg[7] = MBOX_TAG_LAST;
    if (mbox_call(msg, sizeof(msg)) && msg[6] != 0) {
        return msg[6];
    }
    printf("sd: cannot get the EMMC clock rate; assuming 50 MHz\r\n");
    return 50000000;
}

// Give the card a clock of at most `hz`. The SD clock is the base clock
// divided by 2 * d, for a 10-bit d (or by 1 for d = 0), which CONTROL1
// holds with its low 8 bits in 15:8 and its top 2 bits in 7:6. Before
// SDHCI v3, d had to be a power of two.
static int set_clock(uint32 hz) {
    if (!wait_reg(EMMC_STATUS, SR_CMD_INHIBIT | SR_DAT_INHIBIT, 0, 100000)) {
        printf("sd: set_clock: controller busy\r\n");
        return -1;
    }
    uint32 d = (base_clock_hz + 2 * hz - 1) / (2 * hz);  // round up
    if (sdhci_version < 2) {
        uint32 p = 1;
        while (p < d && p < 0x80) {
            p <<= 1;
        }
        d = p;
    }
    if (d > 0x3FF) {
        d = 0x3FF;
    }

    uint32 c1 = mmio_read32(EMMC_CONTROL1);
    c1 &= ~C1_CLK_EN;  // the clock must be off while we change it
    emmc_write(EMMC_CONTROL1, c1);
    c1 &= ~C1_CLK_DIV_MASK;
    c1 |= ((d & 0xFF) << 8) | ((d >> 8) << 6) | C1_CLK_INTLEN;
    emmc_write(EMMC_CONTROL1, c1);
    if (!wait_reg(EMMC_CONTROL1, C1_CLK_STABLE, C1_CLK_STABLE, 100000)) {
        printf("sd: set_clock: clock not stable\r\n");
        return -1;
    }
    emmc_write(EMMC_CONTROL1, c1 | C1_CLK_EN);

    uint32 actual = d == 0 ? base_clock_hz : base_clock_hz / (2 * d);
    write_delay_us = 2000000 / actual + 1;
    return 0;
}

// Reset the command and data lines, after an error. The controller will
// not take another command until we do. (One at a time: QEMU ignores a
// write that asks for both resets at once.)
static void reset_lines(void) {
    uint32 c1 = mmio_read32(EMMC_CONTROL1);
    emmc_write(EMMC_CONTROL1, c1 | C1_SRST_CMD);
    wait_reg(EMMC_CONTROL1, C1_SRST_CMD, 0, 100000);
    emmc_write(EMMC_CONTROL1, c1 | C1_SRST_DATA);
    wait_reg(EMMC_CONTROL1, C1_SRST_DATA, 0, 100000);
    emmc_write(EMMC_INTERRUPT, INT_ALL);
}

// Send a command and wait for its response, by polling. sd_init() uses
// this for everything; transfers use start_sector() and service() instead.
// Returns 0 and, if `resp` is not null, stores the response in resp[0] (or,
// for a 136-bit response, in resp[0] to resp[3]), or returns -1.
static int command(uint32 cmdtm, uint32 arg, uint32* resp) {
    uint32 inhibit = SR_CMD_INHIBIT;
    if ((cmdtm & CMD_RSP_MASK) == CMD_RSP_48_BUSY) {
        inhibit |= SR_DAT_INHIBIT;
    }
    if (!wait_reg(EMMC_STATUS, inhibit, 0, 100000)) {
        reset_lines();
        return -1;
    }
    emmc_write(EMMC_INTERRUPT, INT_ALL);
    emmc_write(EMMC_ARG1, arg);
    emmc_write(EMMC_CMDTM, cmdtm);

    // A card that is not there, or does not know the command, does not
    // answer; the controller notices (a command timeout error) after 64 SD
    // clock cycles. The software timeout is just in case.
    uint64 end = counter_now() + 100000 * counter_ticks_per_us();
    uint32 irq;
    while (
        !((irq = mmio_read32(EMMC_INTERRUPT)) & (INT_CMD_DONE | INT_ERRORS))) {
        if (counter_now() > end) {
            break;
        }
    }
    if (!(irq & INT_CMD_DONE) || (irq & INT_ERRORS)) {
        reset_lines();
        return -1;
    }
    emmc_write(EMMC_INTERRUPT, INT_CMD_DONE);
    if (resp != nullptr) {
        resp[0] = mmio_read32(EMMC_RESP0);
        if ((cmdtm & CMD_RSP_MASK) == CMD_RSP_136) {
            resp[1] = mmio_read32(EMMC_RESP1);
            resp[2] = mmio_read32(EMMC_RESP2);
            resp[3] = mmio_read32(EMMC_RESP3);
        }
    }

    // R1b: the card holds the data line low while it is busy.
    if ((cmdtm & CMD_RSP_MASK) == CMD_RSP_48_BUSY) {
        wait_reg(EMMC_STATUS, SR_DAT_INHIBIT, 0, 500000);
        emmc_write(EMMC_INTERRUPT, INT_DATA_DONE);
    }
    return 0;
}

static int app_command(uint32 cmdtm, uint32 arg, uint32* resp) {
    if (command(APP_CMD, rca, nullptr) != 0) {
        return -1;
    }
    return command(cmdtm, arg, resp);
}

// The card's capacity, from its CSD register (SD Physical Layer spec,
// §5.3). The controller hands us the 128-bit register without its last
// byte (the CRC), so CSD bit n is bit n - 8 of resp[0..3].
static uint64 csd_capacity(const uint32 csd[4]) {
    if (((csd[3] >> 22) & 3) == 1) {
        // CSD version 2.0 (SDHC, SDXC): C_SIZE is bits 69:48, in 512 KiB units.
        uint64 c_size = (csd[1] >> 8) & 0x3FFFFF;
        return (c_size + 1) * 1024;
    }
    // CSD version 1.0 (SDSC): (C_SIZE + 1) * 2^(C_SIZE_MULT + 2) blocks of
    // 2^READ_BL_LEN bytes, from bits 73:62, 49:47 and 83:80.
    uint64 c_size = ((csd[2] & 0x3) << 10) | (csd[1] >> 22);
    uint64 mult = (csd[1] >> 7) & 0x7;
    uint64 bl_len = (csd[2] >> 8) & 0xF;
    return ((c_size + 1) << (mult + 2 + bl_len)) / SD_SECTOR_SIZE;
}

// The card initialization dance (SD Physical Layer spec, §4.2): reset the
// card, agree on a voltage, wait for it to power up, give it an address,
// select it, and switch to a faster clock and a 4-bit bus.
int sd_init(void) {
    gpio_setup();
    sdhci_version = (mmio_read32(EMMC_SLOTISR_VER) >> 16) & 0xFF;

    // Reset the controller.
    emmc_write(EMMC_CONTROL0, 0);
    emmc_write(EMMC_CONTROL1, C1_SRST_HC);
    if (!wait_reg(EMMC_CONTROL1, C1_SRST_HC, 0, 100000)) {
        printf("sd: controller does not come out of reset\r\n");
        return -1;
    }
    emmc_write(EMMC_CONTROL1, C1_CLK_INTLEN | C1_TOUNIT_MAX);

    // Identification happens at 400 kHz at most.
    base_clock_hz = get_base_clock();
    if (set_clock(400000) != 0) {
        return -1;
    }
    delay_us(1000);  // the card wants 74 clock cycles before the first command

    // Record every event in EMMC_INTERRUPT, but do not interrupt (yet).
    emmc_write(EMMC_IRPT_EN, 0);
    emmc_write(EMMC_IRPT_MASK, INT_ALL);
    emmc_write(EMMC_INTERRUPT, INT_ALL);

    rca = 0;
    if (command(GO_IDLE_STATE, 0, nullptr) != 0) {
        printf("sd: no card\r\n");
        return -1;
    }

    // CMD8 asks a card that follows version 2 of the spec (all SDHC and SDXC
    // cards) to echo a check pattern. Older cards ignore it.
    uint32 resp = 0;
    bool v2 =
        command(SEND_IF_COND, 0x1AA, &resp) == 0 && (resp & 0xFFF) == 0x1AA;

    // ACMD41: tell the card which voltages we can do, and whether we can deal
    // with a high-capacity card, until it says it has finished powering up.
    // That can take up to a second.
    uint32 ocr = 0;
    for (int tries = 0; tries < 100; tries++) {
        if (app_command(ACMD_SD_SEND_OP_COND, OCR_VOLTAGES | (v2 ? OCR_HCS : 0),
                        &ocr) == 0 &&
            (ocr & OCR_READY)) {
            break;
        }
        delay_us(10000);
    }
    if (!(ocr & OCR_READY)) {
        printf("sd: card does not power up (OCR %x)\r\n", ocr);
        return -1;
    }
    high_capacity = (ocr & OCR_CCS) != 0;

    // Ask for the card's ID (which we do not need), which moves it to the
    // "identification" state, then for its address, and for its size.
    uint32 r[4];
    if (command(ALL_SEND_CID, 0, r) != 0 ||
        command(SEND_RELATIVE_ADDR, 0, r) != 0) {
        printf("sd: card does not identify itself\r\n");
        return -1;
    }
    rca = r[0] & 0xFFFF0000;
    if (command(SEND_CSD, rca, r) != 0) {
        printf("sd: card does not say how big it is\r\n");
        return -1;
    }
    nsectors = csd_capacity(r);

    // Data transfer mode: 25 MHz ("default speed"), the card selected, 512-
    // byte blocks (only older, standard capacity cards can do anything else),
    // and 4 data lines (which every SD memory card supports).
    if (set_clock(25000000) != 0 || command(SELECT_CARD, rca, nullptr) != 0 ||
        (!high_capacity &&
         command(SET_BLOCKLEN, SD_SECTOR_SIZE, nullptr) != 0) ||
        app_command(ACMD_SET_BUS_WIDTH, 2, nullptr) != 0) {
        printf("sd: cannot set the card up for data transfers\r\n");
        return -1;
    }
    emmc_write(EMMC_CONTROL0, mmio_read32(EMMC_CONTROL0) | C0_HCTL_DWIDTH);

    card_ok = true;
    printf("sd: %d MiB %s card ready (SDHCI v%d, base clock %d MHz)\r\n",
           (int)(nsectors / 2048), high_capacity ? "SDHC/SDXC" : "SDSC",
           (int)sdhci_version + 1, (int)(base_clock_hz / 1000000));
    return 0;
}

// ---------------------------------------------------------------------------
// Transfers
// ---------------------------------------------------------------------------

// Start the command for xfer.sector. Does not wait for anything: the
// controller tells service() how it goes.
static void start_sector(void) {
    // The previous sector (if any) is complete, so the lines are normally
    // free already; after a write, the card may still be busy for a moment.
    if (!wait_reg(EMMC_STATUS, SR_CMD_INHIBIT | SR_DAT_INHIBIT, 0, 500000)) {
        reset_lines();
        xfer.error = mmio_read32(EMMC_STATUS);
        xfer.state = XFER_FAILED;
        return;
    }
    emmc_write(EMMC_BLKSIZECNT, (1u << 16) | SD_SECTOR_SIZE);
    // A standard capacity card counts in bytes, all others in sectors.
    emmc_write(
        EMMC_ARG1,
        (uint32)(high_capacity ? xfer.sector : xfer.sector * SD_SECTOR_SIZE));
    emmc_write(EMMC_CMDTM, xfer.write ? WRITE_BLOCK : READ_SINGLE_BLOCK);
}

static void fail(uint32 error) {
    reset_lines();
    xfer.error = error;
    xfer.state = XFER_FAILED;
}

// React to whatever the controller has to say about the transfer in
// progress: move data, start the next sector, or finish. Called by
// sd_interrupt() at interrupt time, or in a loop when we poll. Never
// blocks, and does at most a sector's worth of work per event.
static void service(void) {
    // Several events can be pending at once (CMD_DONE and READ_RDY often
    // are), and handling one can cause the next (draining the data port
    // completes the transfer), so keep going while there is anything to do.
    for (int round = 0; round < 8 && xfer.state == XFER_BUSY; round++) {
        uint32 irq = mmio_read32(EMMC_INTERRUPT);
        if (irq & INT_ERRORS) {
            fail(irq);
            return;
        }
        uint32 events =
            irq & (INT_CMD_DONE | INT_READ_RDY | INT_WRITE_RDY | INT_DATA_DONE);
        if (events == 0) {
            return;
        }
        // Acknowledge first, then act, for the same reason as in the UART
        // driver: an event that happens while we act then raises a new
        // interrupt, rather than being cleared by our acknowledgement.
        emmc_write(EMMC_INTERRUPT, events);

        if (events & INT_CMD_DONE) {
            uint32 status = mmio_read32(EMMC_RESP0);
            if (status & R1_ERRORS) {
                fail(status);  // e.g., the sector is past the end of the card
                return;
            }
        }
        // The data port is 32 bits wide; we move the bytes one at a time so
        // that `buf` need not be aligned.
        if (events & INT_READ_RDY) {
            for (int i = 0; i < SD_SECTOR_SIZE; i += 4) {
                uint32 w = mmio_read32(EMMC_DATA);
                xfer.buf[i] = (uint8)w;
                xfer.buf[i + 1] = (uint8)(w >> 8);
                xfer.buf[i + 2] = (uint8)(w >> 16);
                xfer.buf[i + 3] = (uint8)(w >> 24);
            }
        }
        if (events & INT_WRITE_RDY) {
            for (int i = 0; i < SD_SECTOR_SIZE; i += 4) {
                uint32 w = (uint32)xfer.buf[i] | (uint32)xfer.buf[i + 1] << 8 |
                           (uint32)xfer.buf[i + 2] << 16 |
                           (uint32)xfer.buf[i + 3] << 24;
                mmio_write32(EMMC_DATA, w);
            }
        }
        if (events & INT_DATA_DONE) {
            if (xfer.write) {
                stats.sectors_written++;
            } else {
                stats.sectors_read++;
            }
            xfer.buf += SD_SECTOR_SIZE;
            xfer.sector++;
            if (--xfer.left == 0) {
                xfer.state = XFER_DONE;
            } else {
                start_sector();
            }
        }
    }
}

void sd_interrupt(void) {
    stats.interrupts++;
    if (xfer.state != XFER_BUSY) {
        // Nobody is waiting for anything. Acknowledge whatever it is, or the
        // controller keeps interrupting.
        mmio_write32(EMMC_INTERRUPT, mmio_read32(EMMC_INTERRUPT) & IRQ_EVENTS);
        return;
    }
    service();
    if (xfer.state != XFER_BUSY) {
        wakeup(&xfer);
    }
}

static int transfer(bool write, uint64 sector, uint32 count, uint8* buf) {
    if (!card_ok || sector >= nsectors || count > nsectors - sector) {
        return -1;
    }
    if (count == 0) {
        return 0;
    }
    // One transfer at a time. While one is in progress, other processes that
    // want the card block until it is done. (Before sd_start_interrupts()
    // there are no other processes, so nobody ever waits.)
    sleeplock_acquire(&lock);
    xfer.write = write;
    xfer.buf = buf;
    xfer.sector = sector;
    xfer.left = count;
    xfer.error = 0;
    xfer.state = XFER_BUSY;
    start_sector();

    if (use_irqs) {
        // Interrupts are masked in the kernel, so the controller's interrupt
        // cannot arrive between our look at xfer.state and block(): it only
        // arrives once some process runs at EL0. So we cannot miss the wakeup.
        stats.irq_transfers++;
        while (xfer.state == XFER_BUSY) {
            block(&xfer);
        }
    } else {
        stats.polled_transfers++;
        uint64 end =
            counter_now() + (uint64)count * 500000 * counter_ticks_per_us();
        while (xfer.state == XFER_BUSY) {
            service();
            if (counter_now() > end) {
                fail(mmio_read32(EMMC_INTERRUPT));
            }
        }
    }

    int result = 0;
    if (xfer.state == XFER_FAILED) {
        printf("sd: %s of sector %d failed (error %x)\r\n",
               write ? "write" : "read", (int)xfer.sector, xfer.error);
        result = -1;
    }
    xfer.state = XFER_IDLE;
    sleeplock_release(&lock);
    return result;
}

int sd_read(uint64 sector, uint32 count, void* buf) {
    return transfer(false, sector, count, (uint8*)buf);
}

int sd_write(uint64 sector, uint32 count, const void* buf) {
    return transfer(true, sector, count, (uint8*)buf);
}

void sd_start_interrupts(void) {
    // Built with SD_POLLED=1, the driver polls forever, and never blocks.
    if (SD_POLLED || !card_ok || use_irqs) {
        return;
    }
    emmc_write(EMMC_INTERRUPT, INT_ALL);
    emmc_write(EMMC_IRPT_EN, IRQ_EVENTS);
    // Writing a 1 enables that interrupt; 0s leave the others alone.
    mmio_write32(IC_ENABLE_IRQS_2, SD_IRQ);
    use_irqs = true;
}

uint64 sd_num_sectors(void) {
    return card_ok ? nsectors : 0;
}

void sd_get_stats(struct sd_stats* out) {
    *out = stats;
}
