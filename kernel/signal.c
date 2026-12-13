#include "signal.h"

#include "aarch64.h"
#include "context.h"
#include "proc.h"
#include "utils.h"

typedef void (*ksignal_handler_t)(proc_t*);

ksignal_handler_t signal_table[32] = {
    [SIGINT] = action_term,  [SIGQUIT] = action_term, [SIGKILL] = action_term,
    [SIGPIPE] = action_term, [SIGALRM] = action_term, [SIGCHLD] = action_ign,
    [SIGCONT] = action_cont, [SIGSTOP] = action_stop, [SIGTSTP] = action_stop};

uint32 no_handle_signals = (1 << SIGKILL) | (1 << SIGSTOP);

void handle_signals(proc_t* proc) {
    uint32 signals = proc->signals;

    for (size_t i = 0; i < 32; i++) {
        if ((signals >> i) & 0b1) {
            if (!((no_handle_signals >> i) & 1) && proc->signal_handlers[i]) {
                proc->signals &= ~(1u << i);
                context_t* sig_ctx = proc->context - 1;
                memset(sig_ctx, 0, sizeof(context_t));
                sig_ctx->lr = (uint64)signal_tmp;
                sig_ctx->elr_el1 = (uint64)proc->signal_handlers[i];
                sig_ctx->spsr_el1 = SPSR_USER;
                sig_ctx->sp_el0 = proc->context->sp_el0;
                restore_context(
                    sig_ctx);  // enters userspace for signal handling.
            } else if (signal_table[i]) {
                signal_table[i](proc);
            } else {
                panic("unimplemented signal!\r\n");
            }
        }
    }
    proc->signals = 0;
}

void send_signal(proc_t* proc, int sig) {
    proc->signals |= (1u << sig);
    if (proc->state == BLOCKED) {
        proc->state = RUNNABLE;
        proc->blocked_on = NULL;
    }
}

void action_term(proc_t* proc) {
    cleanup_proc(proc, 1);
}

void action_core(proc_t* proc) {
    // we have no filesystem, so we cannot write a coredump yet
    // for now just terminate
    action_term(proc);
}

void action_stop(proc_t* proc) {
    (void)proc;
    // stopping not yet implemented!
    return;
}

void action_cont(proc_t* proc) {
    (void)proc;
    // continuing not yet implemented!
    return;
}

void action_ign(proc_t* proc) {
    (void)proc;
    return;
}
