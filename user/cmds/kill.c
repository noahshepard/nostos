// kill <pid...>: send SIGKILL to processes.

#include "cmd_util.h"
#include "lib/u_signal.h"

int main(int argc, char* argv[]) {
    if (argc < 2) {
        err_puts("usage: kill <pid...>\n");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        int pid = parse_uint(argv[i]);
        if (pid < 0) {
            err_printf("kill: %s: not a pid\n", argv[i]);
            status = 1;
        } else if (kill((uint64)pid, SIGKILL) < 0) {
            err_printf("kill: (%d) - no such process\n", pid);
            status = 1;
        }
    }
    return status;
}
