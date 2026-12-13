// appendtest.c - many processes, one open file (Project 6, Quest 7).
//
// Opens /appendtest.txt, and starts NPROCS copies of appendw with that
// descriptor as their standard output. Each writes LINES lines to it, one
// write() per line, all at the same time: they share one open file, and so
// one offset. Then appendtest checks that every line arrived, exactly once,
// and that nothing else did.

#include "u_common.h"
#include "u_fs.h"
#include "u_syscalls.h"

#define NPROCS 4
#define LINES 50     // must match appendw.c
#define LINE_LEN 17  // "pid 012 line 034\n"

static char text[NPROCS * LINES * LINE_LEN + 1];
static bool seen[NPROCS][LINES];

static int number(const char* s) {
    int n = 0;
    for (int i = 0; i < 3; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        n = n * 10 + (s[i] - '0');
    }
    return n;
}

int main(void) {
    const char* path = "/appendtest.txt";
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        printf("appendtest: open %s: %s\r\n", path, strerror(fd));
        return 1;
    }
    int pids[NPROCS];
    for (int i = 0; i < NPROCS; i++) {
        pids[i] = spawn("appendw", 0, fd);
    }
    close(fd);
    for (int i = 0; i < NPROCS; i++) {
        if (pids[i] < 0 || wait(pids[i]) != 0) {
            printf("appendtest: appendw %d failed\r\n", pids[i]);
        }
    }

    fd = open(path, O_RDONLY);
    int64 n = fd < 0 ? fd : read(fd, text, sizeof(text));
    if (fd >= 0) {
        close(fd);
    }
    int good = 0;
    int bad = 0;
    for (int64 off = 0; off + LINE_LEN <= n; off += LINE_LEN) {
        const char* line = text + off;
        int pid = number(line + 4);
        int i = number(line + 13);
        int who = -1;
        for (int j = 0; j < NPROCS; j++) {
            if (pids[j] == pid) {
                who = j;
            }
        }
        if (who < 0 || i < 0 || i >= LINES || seen[who][i] ||
            line[LINE_LEN - 1] != '\n') {
            bad++;
            continue;
        }
        seen[who][i] = true;
        good++;
    }
    int want = NPROCS * LINES;
    bool ok = n == want * LINE_LEN && good == want && bad == 0;
    printf("appendtest: %d of %d lines arrived, %d bytes (want %d)%s\r\n", good,
           want, (int)n, want * LINE_LEN, bad ? ", and some garbage" : "");
    printf("appendtest: %s\r\n", ok ? "PASSED" : "FAILED");
    unlink(path);
    return ok ? 0 : 1;
}
