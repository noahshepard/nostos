#include "lib/u_fs.h"
#include "lib/u_signal.h"
#include "lib/u_sterm.h"
#include "lib/u_string.h"
#include "lib/u_syscalls.h"

#define STDIN_FD 0
#define STDOUT_FD 1

// Mirrors kernel/limits.h
#define PS_MAX_PROCS 16

// Mirrors kernel/proc.h
static const char* proc_state_names[] = {"UNUSED",  "USED",    "RUNNABLE",
                                         "RUNNING", "BLOCKED", "ZOMBIE"};

// Mirrors kernel/proc.h
#define PROC_STATE_ZOMBIE 5

#define LINE_MAX 256

#define MAX_PIPELINE 8

static int bg_pids[PS_MAX_PROCS];
static int n_bg = 0;

static void write_all(int fd, const char* buf, size_t n) {
    while (n > 0) {
        int w = write(fd, buf, n);
        if (w <= 0) return;
        buf += w;
        n -= w;
    }
}

// The console needs "\r\n" for a newline; a redirected file gets the bytes
// unchanged.
static void out_write(int fd, const char* buf, size_t n) {
    if (fd != STDOUT_FD) {
        write_all(fd, buf, n);
        return;
    }

    size_t start = 0;
    for (size_t k = 0; k < n; k++) {
        if (buf[k] == '\n') {
            write_all(fd, buf + start, k - start);
            write_all(fd, "\r\n", 2);
            start = k + 1;
        }
    }
    write_all(fd, buf + start, n - start);
}

static void out_puts(int fd, const char* s) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    out_write(fd, s, n);
}

static char* next_word(char** s) {
    char* p = *s;
    while (*p == ' ') p++;
    if (*p == '\0') return NULL;

    char* w = p;
    while (*p != '\0' && *p != ' ') p++;
    if (*p != '\0') *p++ = '\0';
    *s = p;
    return w;
}

static void show_prompt(struct sterm* t) {
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) < 0) {
        sterm_puts(t, "? > ");
        return;
    }
    sterm_puts(t, cwd);
    sterm_puts(t, " > ");
}

static void cmd_help(struct sterm* t) {
    sterm_puts(t, "Commands:\n");
    sterm_puts(t, "  help            show this message\n");
    sterm_puts(t, "  clear           clear the screen\n");
    sterm_puts(t, "  echo [text]     print text\n");
    sterm_puts(t, "  ps              list processes\n");
    sterm_puts(t, "  uptime          time since boot\n");
    sterm_puts(t, "  cd [dir]        change directory (default /)\n");
    sterm_puts(t, "  pwd             print working directory\n");
    sterm_puts(t, "  ls [path]       list a directory\n");
    sterm_puts(t, "  cat [file...]   print files (or stdin with <)\n");
    sterm_puts(t, "  mkdir <dir...>  create directories\n");
    sterm_puts(t, "  rm <path...>    remove files or empty dirs\n");
    sterm_puts(t, "  whoami          print this shell's name and pid\n");
    sterm_puts(t, "  wait <pid>      wait for a bg program\n");
    sterm_puts(t, "  kill <pid>      send SIGKILL to a process\n");
    sterm_puts(t, "  exit [status]   leave the shell\n");
    sterm_puts(t, "  <prog> [&]      run a program [& = bg]\n");
    sterm_puts(t, "  run <prog> [&]  run a program [& = bg]\n");
    sterm_puts(t, "  <p1> | <p2>     pipe p1's output into p2\n");
    sterm_puts(t, "  cmd < f         read stdin from f\n");
    sterm_puts(t, "  cmd > f, >> f   write (append) stdout to f\n");
}

static void cmd_echo(int out, const char* args) {
    out_puts(out, args);
    out_puts(out, "\n");
}

static void cmd_ps(struct sterm* t) {
    proc_info_t procs[PS_MAX_PROCS];
    int n = process_info(procs, PS_MAX_PROCS);

    if (n < 0) {
        sterm_puts(t, "ps: process_info failed\n");
        return;
    }

    sterm_puts(t, "PID  PPID STATE    NAME\n");
    for (int i = 0; i < n; i++) {
        uint64 state = procs[i].state;
        const char* state_name =
            state < sizeof(proc_state_names) / sizeof(*proc_state_names)
                ? proc_state_names[state]
                : "UNKNOWN";

        sterm_printf(t, "%-4lu ", procs[i].pid);

        if (procs[i].ppid == (uint64)-1) {
            sterm_printf(t, "%-4s ", "-");
        } else {
            sterm_printf(t, "%-4lu ", procs[i].ppid);
        }

        sterm_printf(t, "%-8s %s\n", state_name, procs[i].name);
    }
}

static void cmd_uptime(struct sterm* t) {
    unsigned long ms = ticks();
    unsigned long s = ms / 1000;
    unsigned long m = s / 60;
    unsigned long h = m / 60;

    sterm_printf(t, "up %luh %lum %lus (%lu ms)\n", h, m % 60, s % 60, ms);
}

static int cmd_cd(struct sterm* t, char* args) {
    char* path = next_word(&args);
    if (next_word(&args) != NULL) {
        sterm_puts(t, "usage: cd [dir]\n");
        return -1;
    }
    if (path == NULL) path = "/";

    int ret = chdir(path);
    if (ret < 0) {
        sterm_printf(t, "cd: %s: %s\n", path, strerror(ret));
        return -1;
    }
    return 0;
}

static int cmd_pwd(struct sterm* t, int out) {
    char cwd[PATH_MAX];
    int ret = getcwd(cwd, sizeof(cwd));
    if (ret < 0) {
        sterm_printf(t, "pwd: %s\n", strerror(ret));
        return -1;
    }
    out_puts(out, cwd);
    out_puts(out, "\n");
    return 0;
}

static int cat_fd(struct sterm* t, int in, int out, const char* name) {
    struct stat st;
    if (fstat(in, &st) == 0 && st.type == T_DIR) {
        sterm_printf(t, "cat: %s: %s\n", name, strerror(EISDIR));
        return -1;
    }

    char buf[512];
    int n;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        out_write(out, buf, n);
    }
    if (n < 0) {
        sterm_printf(t, "cat: %s: read failed\n", name);
        return -1;
    }
    return 0;
}

static int cmd_cat(struct sterm* t, char* args, int in, int out) {
    char* path = next_word(&args);
    if (path == NULL) {
        if (in == STDIN_FD) {
            sterm_puts(t, "usage: cat <file...>, or cat < file\n");
            return -1;
        }
        return cat_fd(t, in, out, "stdin");
    }

    int status = 0;
    for (; path != NULL; path = next_word(&args)) {
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            sterm_printf(t, "cat: %s: %s\n", path, strerror(fd));
            status = -1;
            continue;
        }
        if (cat_fd(t, fd, out, path) < 0) status = -1;
        close(fd);
    }
    return status;
}

static int cmd_ls(struct sterm* t, char* args, int out) {
    char* path = next_word(&args);
    if (next_word(&args) != NULL) {
        sterm_puts(t, "usage: ls [path]\n");
        return -1;
    }
    if (path == NULL) path = ".";

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        sterm_printf(t, "ls: %s: %s\n", path, strerror(fd));
        return -1;
    }

    struct stat st;
    int ret = fstat(fd, &st);
    if (ret < 0) {
        sterm_printf(t, "ls: %s: %s\n", path, strerror(ret));
        close(fd);
        return -1;
    }

    if (st.type != T_DIR) {
        out_puts(out, path);
        out_puts(out, "\n");
        close(fd);
        return 0;
    }

    struct dirent d;
    while ((ret = readdir(fd, &d)) > 0) {
        out_puts(out, d.name);
        out_puts(out, d.type == T_DIR ? "/\n" : "\n");
    }
    close(fd);

    if (ret < 0) {
        sterm_printf(t, "ls: %s: %s\n", path, strerror(ret));
        return -1;
    }
    return 0;
}

static int cmd_mkdir(struct sterm* t, char* args) {
    char* path = next_word(&args);
    if (path == NULL) {
        sterm_puts(t, "usage: mkdir <dir...>\n");
        return -1;
    }

    int status = 0;
    for (; path != NULL; path = next_word(&args)) {
        int ret = mkdir(path);
        if (ret < 0) {
            sterm_printf(t, "mkdir: %s: %s\n", path, strerror(ret));
            status = -1;
        }
    }
    return status;
}

static int cmd_rm(struct sterm* t, char* args) {
    char* path = next_word(&args);
    if (path == NULL) {
        sterm_puts(t, "usage: rm <path...>\n");
        return -1;
    }

    int status = 0;
    for (; path != NULL; path = next_word(&args)) {
        int ret = unlink(path);
        if (ret < 0) {
            sterm_printf(t, "rm: %s: %s\n", path, strerror(ret));
            status = -1;
        }
    }
    return status;
}

static void cmd_whoami(struct sterm* t) {
    int pid = getpid();

    // There's no syscall for our own name, so look ourselves up in the
    // process table.
    proc_info_t procs[PS_MAX_PROCS];
    int n = process_info(procs, PS_MAX_PROCS);
    for (int i = 0; i < n; i++) {
        if (procs[i].pid == (uint64)pid) {
            sterm_printf(t, "%s (pid %d)\n", procs[i].name, pid);
            return;
        }
    }
    sterm_printf(t, "? (pid %d)\n", pid);
}

static int parse_uint(const char* s) {
    int v = 0;
    size_t i = 0;
    for (; s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10 + (s[i] - '0');
        if (v > 1000000) return -1;  // guard against overflow
    }
    while (s[i] == ' ') i++;
    if (i == 0 || s[i] != '\0') return -1;
    return v;
}

static bool forget_background(int pid) {
    for (int b = 0; b < n_bg; b++) {
        if (bg_pids[b] == pid) {
            bg_pids[b] = bg_pids[--n_bg];
            return true;
        }
    }
    return false;
}

static int cmd_wait(struct sterm* t, const char* args) {
    int pid = parse_uint(args);
    if (pid < 0) {
        sterm_puts(t, "usage: wait <pid>\n");
        return -1;
    }

    bool was_background = forget_background(pid);
    int status = wait(pid);
    if (status < 0 && !was_background) {
        sterm_printf(t, "wait: %d is not a child of this shell\n", pid);
        return -1;
    }

    sterm_printf(t, "[%d] done (status %d)\n", pid, status);
    return 0;
}

static int cmd_kill(struct sterm* t, const char* args) {
    int pid = parse_uint(args);
    if (pid < 0) {
        sterm_puts(t, "usage: kill <pid>\n");
        return -1;
    }

    if (kill((uint64)pid, SIGKILL) < 0) {
        sterm_printf(t, "kill: (%d) - no such process\n", pid);
        return -1;
    }
    return 0;
}

static int run_program(struct sterm* t, const char* name, bool background,
                       int in, int out) {
    int pid = spawn(name, in, out);
    if (pid < 0) return -1;

    if (background) {
        if (n_bg < PS_MAX_PROCS) bg_pids[n_bg++] = pid;
        sterm_printf(t, "[%d] %s\n", pid, name);
        return pid;
    }

    int status = wait(pid);
    if (status != 0) {
        sterm_printf(t, "%s: exited with status %d\r\n", name, status);
    }
    return pid;
}

static void reap_background(struct sterm* t) {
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
            sterm_printf(t, "[%d] done (status %d)\r\n", bg_pids[b], status);
            bg_pids[b] = bg_pids[--n_bg];
        } else {
            b++;
        }
    }
}

// Runs procs[0] | procs[1] | ... | procs[n_procs - 1]
static int run_pipeline(struct sterm* t, const char* procs[], int n_procs,
                        int in, int out) {
    if (n_procs < 2) return -1;

    int pipes[n_procs - 1][2];
    int pids[n_procs];

    for (int i = 0; i < n_procs - 1; i++) {
        if (pipe(pipes[i]) == -1) {
            for (int j = 0; j < i; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            return -1;
        }
    }

    pids[0] = spawn(procs[0], in, pipes[0][1]);

    for (int i = 1; i < n_procs - 1; i++) {
        pids[i] = spawn(procs[i], pipes[i - 1][0], pipes[i][1]);
    }

    pids[n_procs - 1] = spawn(procs[n_procs - 1], pipes[n_procs - 2][0], out);

    for (int i = 0; i < n_procs - 1; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }

    for (int i = 0; i < n_procs; i++) {
        if (pids[i] >= 0) {
            int status = wait(pids[i]);
            if (status != 0) {
                sterm_printf(t, "%s: exited with status %d\r\n", procs[i],
                             status);
            }
        }
    }
    return 0;
}

static char* single_word(char* s) {
    while (*s == ' ') s++;
    if (*s == '\0') return NULL;

    char* end = s;
    while (*end != '\0' && *end != ' ') end++;
    char* rest = end;
    while (*rest == ' ') rest++;
    if (*rest != '\0') return NULL;  // more than one word

    *end = '\0';
    return s;
}

// Handles "prog1 | prog2 | ... | progN". Returns 1 if cmd contained no '|'
// (not a pipeline), otherwise 0 on success or -1 on error.
static int try_pipeline(struct sterm* t, char* cmd, bool background, int in,
                        int out) {
    int n_bars = 0;
    for (char* p = cmd; *p != '\0'; p++) {
        if (*p == '|') n_bars++;
    }
    if (n_bars == 0) return 1;

    if (n_bars + 1 > MAX_PIPELINE) {
        sterm_printf(t, "sh: at most %d programs in a pipeline\n",
                     MAX_PIPELINE);
        return -1;
    }

    // Split on '|' in place; each segment must be exactly one program name.
    const char* procs[MAX_PIPELINE];
    int n_procs = 0;
    char* seg = cmd;
    while (true) {
        char* bar = seg;
        while (*bar != '\0' && *bar != '|') bar++;
        bool last = (*bar == '\0');
        *bar = '\0';

        char* word = single_word(seg);
        if (word == NULL) {
            sterm_puts(t, "usage: <prog1> | <prog2> [| <prog3> ...]\n");
            return -1;
        }
        procs[n_procs++] = word;

        if (last) break;
        seg = bar + 1;
    }

    if (background) {
        sterm_puts(t, "sh: background pipelines are not supported\n");
        return -1;
    }

    if (run_pipeline(t, procs, n_procs, in, out) < 0) {
        sterm_puts(t, "sh: pipeline failed\n");
        return -1;
    }
    return 0;
}

static void close_redirects(int in, int out) {
    if (in != STDIN_FD) close(in);
    if (out != STDOUT_FD) close(out);
}

// Opens the files named by "< f", "> f" and ">> f" anywhere in cmd, and
// blanks those out of cmd. A later redirection of the same stream wins.
static int parse_redirects(struct sterm* t, char* cmd, int* in, int* out) {
    *in = STDIN_FD;
    *out = STDOUT_FD;

    for (char* p = cmd; *p != '\0'; p++) {
        if (*p != '<' && *p != '>') continue;

        char* op = p;
        int* target;
        int flags;
        if (*p == '<') {
            target = in;
            flags = O_RDONLY;
            p++;
        } else if (p[1] == '>') {
            target = out;
            flags = O_WRONLY | O_CREAT | O_APPEND;
            p += 2;
        } else {
            target = out;
            flags = O_WRONLY | O_CREAT | O_TRUNC;
            p++;
        }

        while (*p == ' ') p++;
        char* path = p;
        while (*p != '\0' && *p != ' ' && *p != '<' && *p != '>' && *p != '|')
            p++;
        if (p == path) {
            sterm_puts(t, "sh: missing file name after redirection\n");
            close_redirects(*in, *out);
            return -1;
        }

        char saved = *p;
        *p = '\0';
        int fd = open(path, flags);
        if (fd < 0) {
            sterm_printf(t, "sh: %s: %s\n", path, strerror(fd));
            close_redirects(*in, *out);
            return -1;
        }
        *p = saved;

        if (target == in && *in != STDIN_FD) close(*in);
        if (target == out && *out != STDOUT_FD) close(*out);
        *target = fd;

        while (op < p) *op++ = ' ';
        p--;
    }
    return 0;
}

static int run_command(struct sterm* t, char* cmd, bool background, int in,
                       int out) {
    int pipe_status = try_pipeline(t, cmd, background, in, out);
    if (pipe_status != 1) return pipe_status;

    char* rest = cmd;
    char* word = next_word(&rest);
    if (word == NULL) return 0;

    while (*rest == ' ') rest++;
    char* args = rest;
    size_t n = 0;
    while (args[n] != '\0') n++;
    while (n > 0 && args[n - 1] == ' ') args[--n] = '\0';

    struct sterm o = {.fd = out};

    if (str_cmp(word, "help") == 0) {
        cmd_help(&o);
    } else if (str_cmp(word, "clear") == 0) {
        sterm_clear(t);
    } else if (str_cmp(word, "echo") == 0) {
        cmd_echo(out, args);
    } else if (str_cmp(word, "ps") == 0) {
        cmd_ps(&o);
    } else if (str_cmp(word, "uptime") == 0) {
        cmd_uptime(&o);
    } else if (str_cmp(word, "cd") == 0) {
        return cmd_cd(t, args);
    } else if (str_cmp(word, "pwd") == 0) {
        return cmd_pwd(t, out);
    } else if (str_cmp(word, "ls") == 0) {
        return cmd_ls(t, args, out);
    } else if (str_cmp(word, "cat") == 0) {
        return cmd_cat(t, args, in, out);
    } else if (str_cmp(word, "mkdir") == 0) {
        return cmd_mkdir(t, args);
    } else if (str_cmp(word, "rm") == 0) {
        return cmd_rm(t, args);
    } else if (str_cmp(word, "whoami") == 0) {
        cmd_whoami(&o);
    } else if (str_cmp(word, "wait") == 0) {
        return cmd_wait(t, args);
    } else if (str_cmp(word, "kill") == 0) {
        return cmd_kill(t, args);
    } else if (str_cmp(word, "exit") == 0) {
        int status = 0;
        if (args[0] != '\0' && (status = parse_uint(args)) < 0) {
            sterm_puts(t, "usage: exit [status]\n");
            return -1;
        }
        close_redirects(in, out);
        exit(status);
    } else if (str_cmp(word, "run") == 0) {
        // Isolate the program name; anything after it is ignored
        char* prog = next_word(&args);
        if (prog == NULL) {
            sterm_puts(t, "usage: run <program> [&]\n");
            return -1;
        }
        if (run_program(t, prog, background, in, out) < 0) {
            sterm_printf(t, "run: %s: could not spawn program\n", prog);
            return -1;
        }
    } else if (run_program(t, word, background, in, out) < 0) {
        sterm_printf(t, "%s: command not found\n", word);
        return -1;
    }

    return 0;
}

static int exec_command(struct sterm* t, char* cmd, size_t n) {
    bool background = false;
    while (n > 0 && cmd[n - 1] == ' ') cmd[--n] = '\0';
    if (n > 0 && cmd[n - 1] == '&') {
        background = true;
        cmd[--n] = '\0';
    }

    int in, out;
    if (parse_redirects(t, cmd, &in, &out) < 0) return -1;

    int ret = run_command(t, cmd, background, in, out);
    close_redirects(in, out);
    return ret;
}

int main(void) {
    struct sterm t;
    sterm_init(&t);  // output goes to fd1

    char line[LINE_MAX];
    size_t len = 0;

    show_prompt(&t);

    while (true) {
        char buf[64];
        int n = read(STDIN_FD, buf, sizeof(buf));

        if (n <= 0) {
            exit(n < 0 ? -1 : 0);
        }

        for (int k = 0; k < n; k++) {
            char c = buf[k];

            if (c == '\r' || c == '\n') {
                sterm_putc(&t, '\n');
                line[len] = '\0';
                exec_command(&t, line, len);
                reap_background(&t);
                len = 0;
                show_prompt(&t);
            } else if (c == '\b' || c == 0x7F) {
                if (len > 0) {
                    len--;
                    sterm_puts(&t, "\b \b");
                }
            } else if (len == sizeof(line) - 1) {
                sterm_puts(&t, "\nCommand too long to parse!\n");
                show_prompt(&t);
                len = 0;
            } else if (c >= ' ' && c <= '~') {
                line[len++] = c;
                sterm_putc(&t, c);
            }
        }
    }
}
