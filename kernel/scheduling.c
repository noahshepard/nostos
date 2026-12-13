#include "scheduling.h"

#include "context.h"
#include "drivers/timer.h"
#include "interrupts.h"
#include "printf.h"
#include "proc.h"
#include "queue.h"
#include "signal.h"
#include "utils.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_switch.h"

queue_t fqs[N_FQS];
uint64 next_priority_boost;

int pq_count = 0;

void mlfq_init() {
    for (size_t i = 0; i < N_FQS; i++) {
        reset_queue(&fqs[i]);
    }
    next_priority_boost =
        get_tick_count() + PRIOTY_BOOST_QUANTUM * get_timer_interval();
}

[[noreturn]] void resume(proc_t* proc) {
    current_proc = proc;
    proc->state = RUNNING;
    proc->start_time = get_tick_count();
    mmu_switch_pagetable(mmu_ptr_to_pa(proc->pt_l0));
    handle_signals(proc);
    restore_context(proc->context);
}

// Round Robin Scheduler
proc_t* pick_next() {
    if (current_proc->pid >= N_PROC) {
        panic("Unexpected pid %lu >N_PROC\r\n", current_proc->pid);
    }

    size_t idx;
    for (size_t i = 1; i <= N_PROC; i++) {
        idx = (current_proc->pid + i) % N_PROC;
        if (proc_table[idx].state == RUNNABLE && idx != 0) {
            return &proc_table[idx];
        }
    }
    if (proc_table[0].state != RUNNABLE) {
        panic("[kernel]: idle processess should always be runnable!\r\n");
    }

    return &proc_table[0];
}

[[noreturn]] void scheduler() {
    proc_t* p = pick_next();
    scale_scheduler_ticks(1);
    resume(p);
}

// MLFQ Scheduler
static void mlfq_handle_current_proc() {
    if (current_proc->yield_origin == YO_MANUAL ||
        current_proc->mlfq_level == N_FQS - 1) {
        queue_push(&fqs[current_proc->mlfq_level], current_proc);
        return;
    }

    if (current_proc->yield_origin == YO_INTERRUPT) {
        queue_push(&fqs[++current_proc->mlfq_level], current_proc);
        return;
    }

    panic("Undefined Yield Origin!\r\n");
}

static void mlfq_priorty_boost() {
    for (size_t i = 1; i < N_FQS; i++) {
        while (!queue_empty(&fqs[i])) {
            proc_t* p = queue_front(&fqs[i]);
            queue_pop(&fqs[i]);
            if (queue_push(&fqs[0], p) != 0) {
                panic("FQ0 is unexpectedly full!\n");
            }
        }
    }
}

static proc_t* mlfq_pick_next() {
    for (size_t i = 0; i < N_FQS; i++) {
        while (!queue_empty(&fqs[i])) {
            proc_t* proc = queue_front(&fqs[i]);
            queue_pop(&fqs[i]);
            // a proc may have been terminated (e.g. by a signal) while still
            // queued; drop the stale entry and pick again
            if (proc->state == ZOMBIE || proc->state == UNUSED) {
                continue;
            }
            return proc;
        }
    }
    return &proc_table[0];
}

[[noreturn]] void mlfq_scheduler() {
    mlfq_handle_current_proc();

    size_t tc = get_tick_count();
    if (tc >= next_priority_boost) {
        mlfq_priorty_boost();
        next_priority_boost = tc + PRIOTY_BOOST_QUANTUM * get_timer_interval();
        pq_count++;
    }
    proc_t* proc = mlfq_pick_next();
    scale_scheduler_ticks(proc->mlfq_level + 1);
    resume(proc);
}

[[noreturn]] void yield(void) {
    current_proc->state =
        (current_proc->state == RUNNING) ? RUNNABLE : current_proc->state;
    current_proc->total_runtime +=
        (get_tick_count() - current_proc->start_time);
    scheduler();
}

[[noreturn]] void handle_yield(context_t* ctx) {
    current_proc->context = ctx;
    current_proc->yield_origin = YO_MANUAL;
    yield();
}

[[noreturn]] void yield_callback() {
    current_proc->yield_origin = YO_INTERRUPT;
    yield();
}

// Blocking
void block(void* chan) {
    current_proc->state = BLOCKED;
    current_proc->blocked_on = chan;
    yield_entry();
}

void wakeup(void* chan) {
    for (size_t i = 0; i < N_PROC; i++) {
        if (proc_table[i].state == BLOCKED &&
            proc_table[i].blocked_on == chan) {
            proc_table[i].state = RUNNABLE;
            proc_table[i].blocked_on = NULL;
        }
    }
}
