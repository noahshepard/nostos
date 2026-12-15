// whoami: print the name and pid of the process that ran this one (when run
// from the shell: the shell itself).

#include "cmd_util.h"

// Mirrors kernel/limits.h
#define PS_MAX_PROCS 16

int main(void) {
    proc_info_t procs[PS_MAX_PROCS];
    int n = process_info(procs, PS_MAX_PROCS);
    if (n < 0) {
        err_puts("whoami: process_info failed\n");
        return 1;
    }

    // There's no getppid(), so find ourselves, then our parent, in the
    // process table.
    uint64 self = (uint64)getpid();
    uint64 ppid = (uint64)-1;
    for (int i = 0; i < n; i++) {
        if (procs[i].pid == self) ppid = procs[i].ppid;
    }

    for (int i = 0; i < n; i++) {
        if (ppid != (uint64)-1 && procs[i].pid == ppid) {
            out_printf("%s (pid %lu)\n", procs[i].name, ppid);
            return 0;
        }
    }
    out_printf("? (pid %lu)\n", ppid);
    return 0;
}
