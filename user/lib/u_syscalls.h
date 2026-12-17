#ifndef U_SYSCALL_H
#define U_SYSCALL_H

#include "u_canvas.h"
#include "u_types.h"

typedef struct proc_info {
    uint64 pid;
    uint64 ppid;
    uint64 state;
    char name[16];
} proc_info_t;

int yield(void);
uint64 ticks(void);

int getpid(void);

int write(int fd, const void* buf, size_t n);

int read(int fd, void* buf, size_t n);

int peek(int fd);

int getpid(void);

int process_info(proc_info_t* buf, int max);

canvas_t* init_canvas(void);

int wait_for_vsync(void);

int spawn(const char* name, int stdin_fd, int stdout_fd);

int fork(void);
int execv(const char* path, const char* argv[]);
int dup(int old_fd);
int dup2(int old_fd, int new_fd);

// Blocks until child `pid` exits; returns its exit status, or -1 on error.
int wait(int pid);

[[noreturn]] void exit(int status);

int pipe(int fds[2]);

int close(int fd);

int open_console(void);

// Returns the number of free kalloc pages, or -1 on error. If total is
// non-null, the kalloc pool's total size in pages is stored there.
long freepages(uint64* total);

int kill(uint64 pid, int status);
int killpg(uint64 pgid, int status);
int sysaction(int signal, void (*handler)(void));

#endif  // U_SYSCALL_H
