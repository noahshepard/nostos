// sh: a small shell.
//
// Only the commands that must change the shell's own state are built in
// (cd, exit, wait, help). Every other command is a program in /bin (most of
// them built from user/cmds/*.c), which the shell runs like this:
//
//   pid = fork();
//   child:  dup2(in, 0); dup2(out, 1); close the rest; execv(name, argv);
//   parent: wait(pid), unless the command ends in '&'.
//
// Pipelines (a | b | c) fork one child per stage, joined by pipes. Every
// child also inherits the console as fd 2, for error messages.

#include "lib/u_fs.h"
#include "lib/u_sterm.h"
#include "lib/u_string.h"
#include "lib/u_syscalls.h"

#define STDIN_FD 0
#define STDOUT_FD 1
#define STDERR_FD 2

// Mirrors kernel/limits.h
#define PS_MAX_PROCS 16
#define MAX_ARGS 8      // PROC_MAX_ARGS: argv[0] included
#define MAX_ARG_LEN 31  // PROC_MAX_ARG_SIZE, less the NUL

// Mirrors kernel/proc.h
#define PROC_STATE_ZOMBIE 5

#define LINE_MAX 256
#define MAX_PIPELINE 8

// A child that could not exec its program exits with this status, after
// saying so itself.
#define EXIT_NOT_FOUND 127

static int bg_pids[PS_MAX_PROCS];
static int n_bg = 0;

struct command {
    char* argv[MAX_ARGS + 1];  // nullptr-terminated
    int argc;
};

static void show_prompt(struct sterm* t) {
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) < 0) {
        sterm_puts(t, "? > ");
        return;
    }
    sterm_puts(t, cwd);
    sterm_puts(t, " > ");
}

static int parse_uint(const char* s) {
    int v = 0;
    size_t i = 0;
    for (; s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10 + (s[i] - '0');
        if (v > 1000000) return -1;  // guard against overflow
    }
    if (i == 0 || s[i] != '\0') return -1;
    return v;
}

// ---------------------------------------------------------------------------
// Built-in commands
// ---------------------------------------------------------------------------

static void builtin_help(struct sterm* o) {
    sterm_puts(o, "Built-in commands:\n");
    sterm_puts(o, "  help            show this message\n");
    sterm_puts(o, "  cd [dir]        change directory (default /)\n");
    sterm_puts(o, "  wait <pid>      wait for a bg program\n");
    sterm_puts(o, "  exit [status]   leave the shell\n");
    sterm_puts(o, "Programs in /bin:\n");
    sterm_puts(o, "  echo [text]     print text\n");
    sterm_puts(o, "  clear           clear the screen\n");
    sterm_puts(o, "  ps              list processes\n");
    sterm_puts(o, "  uptime          time since boot\n");
    sterm_puts(o, "  free            free kalloc pages\n");
    sterm_puts(o, "  pwd             print working directory\n");
    sterm_puts(o, "  ls [path]       list a directory\n");
    sterm_puts(o, "  cat [file...]   print files (or stdin)\n");
    sterm_puts(o, "  mkdir <dir...>  create directories\n");
    sterm_puts(o, "  rm <path...>    remove files or empty dirs\n");
    sterm_puts(o, "  whoami          print this shell's name and pid\n");
    sterm_puts(o, "  kill <pid...>   send SIGKILL to processes\n");
    sterm_puts(o, "  ... and any other program in /bin\n");
    sterm_puts(o, "Syntax:\n");
    sterm_puts(o, "  <prog> [args] [&]  run a program [& = bg]\n");
    sterm_puts(o, "  run <prog> [args]  same as <prog> [args]\n");
    sterm_puts(o, "  <p1> | <p2>        pipe p1's output into p2\n");
    sterm_puts(o, "  cmd < f            read stdin from f\n");
    sterm_puts(o, "  cmd > f, >> f      write (append) stdout to f\n");
}

static int builtin_cd(struct sterm* t, struct command* c) {
    if (c->argc > 2) {
        sterm_puts(t, "usage: cd [dir]\n");
        return -1;
    }
    const char* path = c->argc == 2 ? c->argv[1] : "/";

    int ret = chdir(path);
    if (ret < 0) {
        sterm_printf(t, "cd: %s: %s\n", path, strerror(ret));
        return -1;
    }
    return 0;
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

static int builtin_wait(struct sterm* t, struct command* c) {
    int pid = c->argc == 2 ? parse_uint(c->argv[1]) : -1;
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

static void close_redirects(int in, int out) {
    if (in != STDIN_FD) close(in);
    if (out != STDOUT_FD) close(out);
}

// Returns 1 if c is not a built-in; otherwise runs it and returns 0 or -1.
static int try_builtin(struct sterm* t, struct command* c, int in, int out) {
    const char* name = c->argv[0];

    if (str_cmp(name, "help") == 0) {
        struct sterm o = {.fd = out};
        builtin_help(&o);
        return 0;
    }
    if (str_cmp(name, "cd") == 0) return builtin_cd(t, c);
    if (str_cmp(name, "wait") == 0) return builtin_wait(t, c);
    if (str_cmp(name, "exit") == 0) {
        int status = 0;
        if (c->argc > 2 ||
            (c->argc == 2 && (status = parse_uint(c->argv[1])) < 0)) {
            sterm_puts(t, "usage: exit [status]\n");
            return -1;
        }
        close_redirects(in, out);
        exit(status);
    }
    return 1;
}

static bool is_builtin(const char* name) {
    return str_cmp(name, "help") == 0 || str_cmp(name, "cd") == 0 ||
           str_cmp(name, "wait") == 0 || str_cmp(name, "exit") == 0;
}

// ---------------------------------------------------------------------------
// Running programs: fork, dup2, execv
// ---------------------------------------------------------------------------

// Forks a child that runs c with `in` as fd 0 and `out` as fd 1. The child
// closes every descriptor in close_fds[] (the pipe ends and redirected files
// that it does not need once they are on 0 and 1). Returns the child's pid,
// or -1 if fork() failed.
static int start_command(struct command* c, int in, int out,
                         const int close_fds[], int n_close) {
    int pid = fork();
    if (pid != 0) return pid;  // parent (or fork failed)

    // child
    if (in != STDIN_FD && dup2(in, STDIN_FD) < 0) exit(-1);
    if (out != STDOUT_FD && dup2(out, STDOUT_FD) < 0) exit(-1);
    for (int i = 0; i < n_close; i++) {
        int fd = close_fds[i];
        if (fd > STDERR_FD) close(fd);
    }

    execv(c->argv[0], (const char**)c->argv);

    // execv() only returns if it failed.
    struct sterm err = {.fd = STDERR_FD};
    sterm_printf(&err, "%s: command not found\n", c->argv[0]);
    exit(EXIT_NOT_FOUND);
}

static void report_status(struct sterm* t, const char* name, int status) {
    if (status != 0 && status != EXIT_NOT_FOUND) {
        sterm_printf(t, "%s: exited with status %d\n", name, status);
    }
}

// Runs cmds[0] | cmds[1] | ... | cmds[n - 1], reading from `in` and writing
// to `out` at its ends.
static int run_pipeline(struct sterm* t, struct command cmds[], int n,
                        bool background, int in, int out) {
    int pipes[MAX_PIPELINE - 1][2];
    int pids[MAX_PIPELINE];

    // Every descriptor a child must close: both ends of every pipe, plus the
    // redirected files.
    int close_fds[2 * (MAX_PIPELINE - 1) + 2];
    int n_close = 0;
    if (in != STDIN_FD) close_fds[n_close++] = in;
    if (out != STDOUT_FD) close_fds[n_close++] = out;

    for (int i = 0; i < n - 1; i++) {
        if (pipe(pipes[i]) < 0) {
            sterm_puts(t, "sh: pipe failed\n");
            for (int j = 0; j < i; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            return -1;
        }
        close_fds[n_close++] = pipes[i][0];
        close_fds[n_close++] = pipes[i][1];
    }

    int status = 0;
    for (int i = 0; i < n; i++) {
        int cin = i == 0 ? in : pipes[i - 1][0];
        int cout = i == n - 1 ? out : pipes[i][1];
        pids[i] = start_command(&cmds[i], cin, cout, close_fds, n_close);
        if (pids[i] < 0) {
            sterm_printf(t, "sh: %s: fork failed\n", cmds[i].argv[0]);
            status = -1;
        }
    }

    // Our copies of the pipe ends must go, or the readers never see EOF.
    for (int i = 0; i < n - 1; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }

    for (int i = 0; i < n; i++) {
        if (pids[i] < 0) continue;

        if (background) {
            if (n_bg < PS_MAX_PROCS) bg_pids[n_bg++] = pids[i];
            sterm_printf(t, "[%d] %s\n", pids[i], cmds[i].argv[0]);
        } else {
            report_status(t, cmds[i].argv[0], wait(pids[i]));
        }
    }
    return status;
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
            sterm_printf(t, "[%d] done (status %d)\n", bg_pids[b], status);
            bg_pids[b] = bg_pids[--n_bg];
        } else {
            b++;
        }
    }
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

// Splits seg into words, in place. Returns 0, or -1 (after saying why) if
// there are too many words or one is too long for execv().
static int parse_command(struct sterm* t, char* seg, struct command* c) {
    c->argc = 0;
    char* p = seg;
    while (true) {
        while (*p == ' ') p++;
        if (*p == '\0') break;

        if (c->argc == MAX_ARGS) {
            sterm_printf(t, "sh: at most %d words in a command\n", MAX_ARGS);
            return -1;
        }
        char* w = p;
        while (*p != '\0' && *p != ' ') p++;
        if (*p != '\0') *p++ = '\0';

        size_t len = 0;
        while (w[len] != '\0') len++;
        if (len > MAX_ARG_LEN) {
            sterm_printf(t, "sh: %s: longer than %d characters\n", w,
                         MAX_ARG_LEN);
            return -1;
        }
        c->argv[c->argc++] = w;
    }
    c->argv[c->argc] = nullptr;

    // "run <prog> [args]" is the same as "<prog> [args]".
    if (c->argc > 0 && str_cmp(c->argv[0], "run") == 0) {
        if (c->argc == 1) {
            sterm_puts(t, "usage: run <program> [args] [&]\n");
            return -1;
        }
        for (int i = 0; i < c->argc; i++) c->argv[i] = c->argv[i + 1];
        c->argc--;
    }
    return 0;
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

// Splits cmd on '|' into cmds[]. Returns how many commands there are (0 for
// a blank line), or -1 (after saying why) if the line is malformed.
static int parse_pipeline(struct sterm* t, char* cmd, struct command cmds[]) {
    int n = 0;
    char* seg = cmd;
    while (true) {
        char* bar = seg;
        while (*bar != '\0' && *bar != '|') bar++;
        bool last = (*bar == '\0');
        *bar = '\0';

        if (n == MAX_PIPELINE) {
            sterm_printf(t, "sh: at most %d programs in a pipeline\n",
                         MAX_PIPELINE);
            return -1;
        }
        if (parse_command(t, seg, &cmds[n]) < 0) return -1;
        if (cmds[n].argc == 0) {
            if (last && n == 0) return 0;  // blank line
            sterm_puts(t, "usage: <prog1> | <prog2> [| <prog3> ...]\n");
            return -1;
        }
        n++;

        if (last) return n;
        seg = bar + 1;
    }
}

static int run_line(struct sterm* t, char* cmd, bool background, int in,
                    int out) {
    struct command cmds[MAX_PIPELINE];
    int n = parse_pipeline(t, cmd, cmds);
    if (n <= 0) return n;

    if (n == 1) {
        if (background && is_builtin(cmds[0].argv[0])) {
            sterm_printf(t, "sh: %s: built-ins cannot run in the background\n",
                         cmds[0].argv[0]);
            return -1;
        }
        int ret = try_builtin(t, &cmds[0], in, out);
        if (ret != 1) return ret;
    } else {
        for (int i = 0; i < n; i++) {
            if (is_builtin(cmds[i].argv[0])) {
                sterm_printf(t, "sh: %s: built-ins cannot be in a pipeline\n",
                             cmds[i].argv[0]);
                return -1;
            }
        }
    }

    return run_pipeline(t, cmds, n, background, in, out);
}

static int exec_line(struct sterm* t, char* cmd, size_t n) {
    bool background = false;
    while (n > 0 && cmd[n - 1] == ' ') cmd[--n] = '\0';
    if (n > 0 && cmd[n - 1] == '&') {
        background = true;
        cmd[--n] = '\0';
    }

    int in, out;
    if (parse_redirects(t, cmd, &in, &out) < 0) return -1;

    int ret = run_line(t, cmd, background, in, out);
    close_redirects(in, out);
    return ret;
}

int main(void) {
    struct sterm t;
    sterm_init(&t);  // output goes to fd 1

    // Children get the console as fd 2 for their error messages, even when
    // their fd 1 is redirected. Holding it here also keeps open() from
    // handing out 2 for a redirected file.
    struct stat st;
    if (fstat(STDERR_FD, &st) < 0) dup2(STDOUT_FD, STDERR_FD);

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
                exec_line(&t, line, len);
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
