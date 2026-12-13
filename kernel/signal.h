#ifndef SIGNAL_H
#define SIGNAL_H

#include "proc.h"

#define SIGINT 2
#define SIGQUIT 3
#define SIGKILL 9
#define SIGPIPE 13
#define SIGALRM 14
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20

void handle_signals(proc_t* proc);
void send_signal(proc_t* proc, int sig);

void action_term(proc_t* proc);
void action_core(proc_t* proc);
void action_stop(proc_t* proc);
void action_cont(proc_t* proc);
void action_ign(proc_t* proc);

#endif  // SIGNAL_H
