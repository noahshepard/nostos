#ifndef SCHEDULING_H
#define SCHEDULING_H

#include "proc.h"
#include "queue.h"

#define N_FQS 3
#define PRIOTY_BOOST_QUANTUM 16

extern queue_t fqs[N_FQS];

void mlfq_init();

[[noreturn]] void resume(proc_t* proc);

[[noreturn]] void yield(void);

[[noreturn]] void handle_yield(context_t* ctx);

[[noreturn]] void yield_callback();

[[noreturn]] void scheduler();

void block(void* chan);
void wakeup(void* chan);

#endif  // SCHEDULING_H
