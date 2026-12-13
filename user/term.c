#include "lib/u_canvas.h"
#include "lib/u_common.h"
#include "lib/u_string.h"
#include "lib/u_vterm.h"

// Mirrors N_PROC in kernel/limits.h
#define PS_MAX_PROCS 16

// Mirrors proc_state_t in kernel/proc.h
static const char* proc_state_names[] = {"UNUSED",  "USED",    "RUNNABLE",
                                         "RUNNING", "BLOCKED", "ZOMBIE"};

// Mirrors ZOMBIE in kernel/proc.h
#define PROC_STATE_ZOMBIE 5

// Background children that have been spawned but not yet waited on
static int bg_pids[PS_MAX_PROCS];
static int n_bg = 0;

static void cmd_help(term_t* term) {
    term_printf(term, "Commands:\n");
    term_printf(term, "  help         show this message\n");
    term_printf(term, "  clear        clear the screen\n");
    term_printf(term, "  echo [text]  print text\n");
    term_printf(term, "  ps           list processes\n");
    term_printf(term, "  uptime       time since boot\n");
    term_printf(term, "  wait <pid>   wait for a bg program\n");
    term_printf(term, "  <prog> [&]   run a program [& = bg]\n");
    term_printf(term, "  run <prog> [&]  run a program [& = bg]");
}

// Prints `s` followed by enough spaces to fill `width` columns (at least one).
static void print_padded(term_t* term, const char* s, size_t width) {
    size_t len = 0;
    while (s[len] != '\0') len++;

    term_printf(term, "%s ", s);
    for (size_t i = len + 1; i < width; i++) term_putc(term, ' ');
}

static void cmd_clear(term_t* term) {
    fill_rect(term->canvas, 0, 0, term->canvas->width, term->canvas->height,
              term->background_color);
    term->row_number = 0;
    term->column_number = 0;
}

static void cmd_echo(term_t* term, const char* args) {
    term_printf(term, "%s\n", args);
}

static void cmd_ps(term_t* term) {
    proc_info_t procs[PS_MAX_PROCS];
    int n = process_info(procs, PS_MAX_PROCS);

    if (n < 0) {
        term_printf(term, "ps: process_info failed\n");
        return;
    }

    term_printf(term, "PID  PPID STATE    NAME\n");
    for (int i = 0; i < n; i++) {
        uint64 state = procs[i].state;
        const char* state_name =
            state < sizeof(proc_state_names) / sizeof(*proc_state_names)
                ? proc_state_names[state]
                : "UNKNOWN";

        char col[16];

        snprintf(col, sizeof(col), "%lu", procs[i].pid);
        print_padded(term, col, 5);

        // Processes with no parent (started at boot) have ppid == -1
        if (procs[i].ppid == (uint64)-1) {
            print_padded(term, "-", 5);
        } else {
            snprintf(col, sizeof(col), "%lu", procs[i].ppid);
            print_padded(term, col, 5);
        }

        print_padded(term, state_name, 9);
        term_printf(term, "%s\n", procs[i].name);
    }
}

// Removes `pid` from the list of background children, if it is there.
// Returns true if it was found.
static bool forget_background(int pid) {
    for (int b = 0; b < n_bg; b++) {
        if (bg_pids[b] == pid) {
            bg_pids[b] = bg_pids[--n_bg];
            return true;
        }
    }
    return false;
}

static int cmd_wait(term_t* term, const char* args) {
    // Parse a non-negative decimal pid
    int pid = 0;
    size_t i = 0;
    for (; args[i] >= '0' && args[i] <= '9'; i++) {
        pid = pid * 10 + (args[i] - '0');
        if (pid > 1000000) break;  // guard against overflow; no such pid
    }
    while (args[i] == ' ') i++;

    if (i == 0 || args[i] != '\0') {
        term_printf(term, "usage: wait <pid>\n");
        return -1;
    }

    // wait() returns -1 both for "not my child" and for a child that exited
    // with status -1; only the background list can tell those apart.
    bool was_background = forget_background(pid);
    int status = wait(pid);
    if (status < 0 && !was_background) {
        term_printf(term, "wait: %d is not a child of this terminal\n", pid);
        return -1;
    }

    term_printf(term, "[%d] done (status %d)\n", pid, status);
    return 0;
}

static void cmd_uptime(term_t* term) {
    unsigned long ms = ticks();
    unsigned long s = ms / 1000;
    unsigned long m = s / 60;
    unsigned long h = m / 60;

    term_printf(term, "up %luh %lum %lus (%lu ms)\n", h, m % 60, s % 60, ms);
}

// Spawns `name` with the terminal's stdin/stdout. In the foreground, waits for
// it to exit; in the background, records its pid so it can be reaped later.
// Returns the spawned pid, or -1 if the program could not be spawned.
static int run_program(term_t* term, const char* name, bool background) {
    int pid = spawn(name, 0, 1);
    if (pid < 0) return -1;

    if (background) {
        if (n_bg < PS_MAX_PROCS) bg_pids[n_bg++] = pid;
        term_printf(term, "[%d] %s\n", pid, name);
        return pid;
    }

    int status = wait(pid);
    if (status != 0) {
        term_printf(term, "%s: exited with status %d\n", name, status);
    }
    return pid;
}

// Waits on any background children that have already exited (zombies), so
// that the call to wait() returns immediately instead of blocking the shell.
static void reap_background(term_t* term) {
    if (n_bg == 0) return;

    proc_info_t procs[PS_MAX_PROCS];
    int n = process_info(procs, PS_MAX_PROCS);
    if (n < 0) return;

    for (int b = 0; b < n_bg;) {
        bool exited = true;  // not in the table at all => already gone
        for (int i = 0; i < n; i++) {
            if ((int)procs[i].pid == bg_pids[b]) {
                exited = procs[i].state == PROC_STATE_ZOMBIE;
                break;
            }
        }

        if (exited) {
            int status = wait(bg_pids[b]);
            term_printf(term, "[%d] done (status %d)\n", bg_pids[b], status);
            bg_pids[b] = bg_pids[--n_bg];
        } else {
            b++;
        }
    }
}

int exec_command(term_t* term, char* cmd, size_t n) {
    size_t i = 0;

    // A trailing '&' (optionally followed by spaces) runs a program in the
    // background. Strip it, and any spaces before it, off the line.
    bool background = false;
    while (n > 0 && cmd[n - 1] == ' ') cmd[--n] = '\0';
    if (n > 0 && cmd[n - 1] == '&') {
        background = true;
        cmd[--n] = '\0';
        while (n > 0 && cmd[n - 1] == ' ') cmd[--n] = '\0';
    }

    // Skip leading whitespace
    while (i < n && cmd[i] == ' ') i++;
    if (i >= n || cmd[i] == '\0') return 0;

    // Isolate the command word
    char* word = &cmd[i];
    while (i < n && cmd[i] != ' ' && cmd[i] != '\0') i++;

    // Terminate the word in place; cmd[n] is the line's '\0'
    if (i < n) cmd[i++] = '\0';

    // Remaining text (after separating spaces) is the argument string
    while (i < n && cmd[i] == ' ') i++;
    char* args = (i < n) ? &cmd[i] : "";

    if (str_cmp(word, "help") == 0) {
        cmd_help(term);
    } else if (str_cmp(word, "clear") == 0) {
        cmd_clear(term);
    } else if (str_cmp(word, "echo") == 0) {
        cmd_echo(term, args);
    } else if (str_cmp(word, "ps") == 0) {
        cmd_ps(term);
    } else if (str_cmp(word, "uptime") == 0) {
        cmd_uptime(term);
    } else if (str_cmp(word, "wait") == 0) {
        return cmd_wait(term, args);
    } else if (str_cmp(word, "run") == 0) {
        // Isolate the program name; anything after it is ignored for now
        char* prog = args;
        size_t j = 0;
        while (prog[j] != '\0' && prog[j] != ' ') j++;
        prog[j] = '\0';

        if (prog[0] == '\0') {
            term_printf(term, "usage: run <program> [&]\n");
            return -1;
        }
        if (run_program(term, prog, background) < 0) {
            term_printf(term, "run: %s: could not spawn program\n", prog);
            return -1;
        }
    } else if (run_program(term, word, background) < 0) {
        term_printf(term, "%s: command not found\n", word);
        return -1;
    }

    return 0;
}

int main() {
    canvas_t* canvas = init_canvas();
    term_t term;

    color_t bg = {.color = {.a = 0xFF, .r = 0x00, .g = 0x00, .b = 0xFF}};
    color_t tx = {.color = {.a = 0xFF, .r = 0xFF, .g = 0xFF, .b = 0xFF}};

    if (term_init(&term, canvas, 1, bg, tx) != 0) {
        printf("TERM: Error with term init!\n");
        while (true);
    }

    char line_buffer[256];
    size_t i = 0;

    term_printf(&term, "> ");

    while (true) {
        char c = getc();

        if (c == '\r' || c == '\n') {
            term_printf(&term, "\r\n");
            line_buffer[i] = '\0';
            exec_command(&term, line_buffer, i);
            reap_background(&term);
            i = 0;
            term_printf(&term, "> ");
        } else if (c == '\b' || c == 0x7F) {
            if (i > 0) {
                i--;
                term_putc(&term, c);
            }
        } else if (i == sizeof(line_buffer) - 1) {
            term_printf(&term, "\r\nCommand too long to parse!\n> ");
            i = 0;
        } else {
            line_buffer[i] = c;
            term_putc(&term, c);
            i++;
        }
    }
}
