#ifndef CMD_UTIL_H
#define CMD_UTIL_H

// Helpers shared by the shell's command programs (user/cmds/*.c).
//
// sh runs each command by fork() + dup2() + execv(), so a command finds:
//   fd 0: its input (the console, a file from "< f", or a pipe)
//   fd 1: its output (the console, a file from "> f", or a pipe)
//   fd 2: the console, for error messages, even when fd 1 is redirected
//
// The console needs "\r\n" for a newline, and so does a pipe (whatever is at
// the far end may well print it to the console); a file gets the bytes
// unchanged.

#include "lib/u_fs.h"
#include "lib/u_string.h"
#include "lib/u_syscalls.h"
#include "lib/u_types.h"

#define STDIN_FD 0
#define STDOUT_FD 1
#define STDERR_FD 2

static inline void write_all(int fd, const char* buf, size_t n) {
    while (n > 0) {
        int w = write(fd, buf, n);
        if (w <= 0) return;
        buf += w;
        n -= w;
    }
}

// 1 if newlines written to fd must become "\r\n", 0 if not, -1 if unknown.
static int crlf_cache[3] = {-1, -1, -1};

static inline bool needs_crlf(int fd) {
    if (fd < 0 || fd > 2) return false;
    if (crlf_cache[fd] < 0) {
        struct stat st;
        crlf_cache[fd] = fstat(fd, &st) == 0 && st.type == T_OTHER;
    }
    return crlf_cache[fd];
}

static inline void fd_write(int fd, const char* buf, size_t n) {
    if (!needs_crlf(fd)) {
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

static inline void fd_puts(int fd, const char* s) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    fd_write(fd, s, n);
}

__attribute__((format(printf, 2, 3))) static inline void fd_printf(
    int fd, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof(buf)) n = sizeof(buf) - 1;
    fd_write(fd, buf, (size_t)n);
}

#define out_puts(s) fd_puts(STDOUT_FD, (s))
#define out_printf(...) fd_printf(STDOUT_FD, __VA_ARGS__)
#define err_puts(s) fd_puts(STDERR_FD, (s))
#define err_printf(...) fd_printf(STDERR_FD, __VA_ARGS__)

// Parses a non-negative decimal number; -1 if s is not one.
static inline int parse_uint(const char* s) {
    int v = 0;
    size_t i = 0;
    for (; s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10 + (s[i] - '0');
        if (v > 1000000) return -1;  // guard against overflow
    }
    if (i == 0 || s[i] != '\0') return -1;
    return v;
}

#endif  // CMD_UTIL_H
