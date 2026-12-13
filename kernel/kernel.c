#include <stdint.h>

#include "aarch64.h"
#include "context.h"
#include "debug.h"
#include "drivers/fb.h"
#include "drivers/sd.h"
#include "drivers/timer.h"
#include "drivers/uart.h"
#include "exceptions.h"
#include "fs/fs_init.h"
#include "fs/fs_selftest.h"
#include "init.h"
#include "interrupts.h"
#include "kalloc.h"
#include "memcpy_test.h"
#include "memlayout.h"
#include "printf.h"
#include "proc.h"
#include "scheduling.h"
#include "types.h"
#include "uaccess.h"
#include "utils.h"
#include "vm/mmu_init.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_switch.h"
#include "vm/mmu_test.h"

void exception_init(void* exception_table) {
    __asm__ volatile("msr VBAR_EL1, %0" : : "r"(exception_table));
}

void kernel_main() {
    uart_init();
    exception_init((void*)exception_vector_table);

    DEBUG(printf("Hello world from nostOS!\r\n"));

    kalloc_init();

    DEBUG(mmu_run_tests());

    int fb_ret;
    if ((fb_ret = fb_init())) {
        DEBUG(printf(
            "Framebuffer init sucessful!\r\nWidth: %u, Height: %u\r\nPitch: "
            "%u, "
            "Pitch Words: %u\r\nDepth: %u\r\nFB Addr: %p\r\n",
            fb_info->width, fb_info->height, fb_info->pitch, fb_info->pitch_w,
            fb_info->depth, fb_info->pixels));

        for (size_t i = 0; i < fb_info->height * 2 * fb_info->pitch_w; i++) {
            fb_info->pixels[i] = 0xFF000000;
        }
    } else {
        DEBUG(printf("Framebuffer init failed!\r\n"));
    }

    mmu_init();

    fs_init();
    fs_selftest();

    // uncomment to see memcpy tests run
    // memcpy_test_run();
    mlfq_init();

    init();

    if (timer_init(select_timer_interrupt) != 0) {
        panic("Timer Initialization Failed!\r\n");
    }

    __asm__ volatile("msr CNTKCTL_EL1, %0" : : "r"((uint64)CNTKCTL_VALUE));

    enable_interrupt_controller();
    enable_interrupts();

    sd_start_interrupts();

    current_proc = &proc_table[0];
    current_proc->state = RUNNING;
    current_proc->start_time = get_tick_count();
    mmu_switch_pagetable(mmu_ptr_to_pa(current_proc->pt_l0));
    restore_context(current_proc->context);
}
