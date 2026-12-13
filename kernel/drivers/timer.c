#include "timer.h"

#include "types.h"

static void (*timer_callback)(void) = NULL;
static uint64 quantum_ticks;

int timer_init(void (*callback)(void)) {
    if (!callback) return 1;

    uint64 cntfrq;
    __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(cntfrq));
    cntfrq &= (uint64)0xFFFFFFFF;

    quantum_ticks = cntfrq / TIMER_HZ;

    timer_callback = callback;

    if (timer_set(quantum_ticks)) return 1;

    uint64 ctl = 1;  // enables timer, unmasks interrupt.
    __asm__ volatile("msr CNTP_CTL_EL0, %0" ::"r"(ctl));

    return 0;
}

int timer_set(uint64 interval_ticks) {
    if (!interval_ticks) return 1;

    uint64 tc;
    __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(tc));

    __asm__ volatile("msr CNTP_CVAL_EL0, %0" ::"r"(interval_ticks + tc));
    __asm__ volatile("isb" ::: "memory");
    return 0;
}

void timer_interrupt(void) {
    // timer_set(quantum_ticks);  // with MLFQ scheduler we re-arm with
    // different
    //  times.
    if (timer_callback == NULL) {
        return;
    }

    timer_set(quantum_ticks);

    timer_callback();
}

uint64 get_timer_interval() {
    return quantum_ticks;
}

uint64 get_freq() {
    uint64 cntfrq;
    __asm__ volatile("mrs %0, CNTFRQ_EL0" : "=r"(cntfrq));
    cntfrq &= (uint64)0xFFFFFFFF;
    return cntfrq;
}

uint64 get_tick_count() {
    uint64 tc;
    __asm__ volatile("mrs %0, CNTPCT_EL0" : "=r"(tc));
    return tc;
}

uint64 get_uptime_ms() {
    return (get_tick_count() * 1000) / get_freq();
}
