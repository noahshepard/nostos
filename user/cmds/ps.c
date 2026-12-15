// ps: list processes.

#include "cmd_util.h"

// Mirrors kernel/limits.h
#define PS_MAX_PROCS 16

// Mirrors kernel/proc.h
static const char* proc_state_names[] = {"UNUSED",  "USED",    "RUNNABLE",
                                         "RUNNING", "BLOCKED", "ZOMBIE"};

// Writes s, padded with spaces to `width` characters, then one more space.
// (The user library's vsnprintf has no field widths.)
static void out_field(const char* s, size_t width) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    out_puts(s);
    while (n++ < width) out_puts(" ");
    out_puts(" ");
}

static void out_num_field(uint64 v, size_t width) {
    char buf[24];
    snprintf(buf, sizeof(buf), "%lu", v);
    out_field(buf, width);
}

int main(void) {
    proc_info_t procs[PS_MAX_PROCS];
    int n = process_info(procs, PS_MAX_PROCS);
    if (n < 0) {
        err_puts("ps: process_info failed\n");
        return 1;
    }

    out_puts("PID  PPID STATE    NAME\n");
    for (int i = 0; i < n; i++) {
        uint64 state = procs[i].state;
        const char* state_name =
            state < sizeof(proc_state_names) / sizeof(*proc_state_names)
                ? proc_state_names[state]
                : "UNKNOWN";

        out_num_field(procs[i].pid, 4);
        if (procs[i].ppid == (uint64)-1) {
            out_field("-", 4);
        } else {
            out_num_field(procs[i].ppid, 4);
        }
        out_field(state_name, 8);
        out_puts(procs[i].name);
        out_puts("\n");
    }
    return 0;
}
