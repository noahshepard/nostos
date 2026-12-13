#ifndef TIMER_H
#define TIMER_H

#include "types.h"

#define TIMER_HZ 600
#define REFRESH_TICKS 10
#define QUANTUM_TICKS 6

int timer_init(void (*callback)(void));

int timer_set(uint64 interval_ticks);

void timer_interrupt(void);

uint64 get_timer_interval();

uint64 get_freq();

uint64 get_tick_count();

uint64 get_uptime_ms();

#endif  // TIMER_H
