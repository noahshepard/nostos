#include "syscall.h"

#include "compositor.h"
#include "console.h"
#include "context.h"
#include "debug.h"
#include "drivers/fb.h"
#include "drivers/timer.h"
#include "drivers/uart.h"
#include "file.h"
#include "fs/fs_selftest.h"
#include "fs/vfs.h"
#include "init.h"
#include "kalloc.h"
#include "limits.h"
#include "memlayout.h"
#include "pipe.h"
#include "printf.h"
#include "proc.h"
#include "ringbuf.h"
#include "scheduling.h"
#include "signal.h"
#include "uaccess.h"
#include "vm/mmu_init.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_map.h"
#include "vm/mmu_switch.h"

[[noreturn]] int64 sys_yield(context_t* ctx) {
    (void)ctx;
    current_proc->yield_origin = YO_MANUAL;
    yield();
}

int64 sys_ticks(context_t* ctx) {
    (void)ctx;
    return (int64)get_uptime_ms();
}

#define RW_CHUNK_SIZE 128

int64 sys_write(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    const void* buf = (const void*)(ctx->gprs[1]);
    size_t n = (size_t)(ctx->gprs[2]);

    if (!check_fd(fd)) {
        return -1;
    }

    file_t* f = current_proc->fds[fd];

    switch (f->type) {
        case F_FILE:
        case F_DIR:
            return file_write(f, buf, n);
        case F_PIPE:
            return pipe_write(f, buf, n);
        case F_CONSOLE:
            return console_write(f, buf, n);
        default:
            return -1;
    }
}

int64 sys_read(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    void* buf = (void*)(ctx->gprs[1]);
    size_t n = (size_t)(ctx->gprs[2]);

    if (!check_fd(fd)) {
        return -1;
    }

    file_t* f = current_proc->fds[fd];

    switch (f->type) {
        case F_FILE:
        case F_DIR:
            return file_read(f, buf, n);
        case F_PIPE:
            return pipe_read(f, buf, n);
        case F_CONSOLE:
            return console_read(f, buf, n);
        default:
            return -1;
    }
}

int64 sys_peek(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);

    if (!check_fd(fd)) {
        return -1;
    }

    file_t* f = current_proc->fds[fd];

    switch (f->type) {
        case F_PIPE:
            return pipe_peek(f);
        case F_CONSOLE:
            return console_peek(f);
        default:
            return -1;
    }
}

// freepages(uint64* total): returns how many kalloc pages are free; if total
// is non-null, also stores the size of the whole kalloc pool (in pages) there.
int64 sys_freepages(context_t* ctx) {
    uint64* total = (uint64*)ctx->gprs[0];
    if (total != nullptr) {
        uint64 n = KALLOC_PAGES;
        if (!copy_to_user(total, &n, sizeof(n))) return -1;
    }
    return (int64)kalloc_nfree();
}

int64 sys_getpid(context_t* ctx) {
    (void)ctx;
    return (int64)current_proc->pid;
}

int64 sys_process_info(context_t* ctx) {
    proc_info_t* proc_info = (proc_info_t*)(ctx->gprs[0]);
    int max = (int)(ctx->gprs[1] & 0xFFFFFFFF);

    if (max < 0) return -1;

    if (!user_range_ok(proc_info, max * sizeof(proc_info_t))) {
        return -1;
    }

    int slot = 0;

    for (size_t i = 0; i < N_PROC && slot < max; i++) {
        if (proc_table[i].state != UNUSED) {
            proc_info[slot].pid = proc_table[i].pid;
            proc_info[slot].ppid = proc_table[i].ppid;
            proc_info[slot].state = proc_table[i].state;
            strcpy_s(proc_info[slot].name, PROC_MAX_NAME_SIZE,
                     proc_table[i].name);
            slot++;
        }
    }
    return slot;
}

int64 sys_init_canvas(context_t* ctx) {
    (void)ctx;

    if (!alloc_canvas(current_proc)) {
        return (int64)(uintptr_t)NULL;
    }

    return (int64)USER_CANVAS_BASE;
}

int64 sys_wait_for_vsync(context_t* ctx) {
    (void)ctx;
    current_proc->uses_vsync = true;
    if (!current_proc->canvas) {
        return 0;
    }
    block((void*)fb_info);
    return 0;
}

int64 sys_spawn(context_t* ctx) {
    const char* name = (const char*)(ctx->gprs[0]);
    int stdin_fd = (int)(ctx->gprs[1] & 0xFFFFFFFF);
    int stdout_fd = (int)(ctx->gprs[2] & 0xFFFFFFFF);

    char k_name[PROC_MAX_PATH_SIZE];

    if (copy_string_from_user(k_name, name, PROC_MAX_PATH_SIZE) < 0) {
        return -1;
    }

    return k_spawn(k_name, stdin_fd, stdout_fd, current_proc->pid);
}

int64 sys_exit(context_t* ctx) {
    cleanup_proc(current_proc, (int)(ctx->gprs[0] & 0xFFFFFFFF));
    return 0;
}

int64 sys_wait(context_t* ctx) {
    int cpid = (int)(ctx->gprs[0] & 0xFFFFFFFF);

    if (cpid < 0 || cpid >= (int)N_PROC) return -1;

    if (proc_table[cpid].state == UNUSED ||
        proc_table[cpid].ppid != current_proc->pid) {
        return -1;
    }

    while (proc_table[cpid].state != ZOMBIE) {
        block(current_proc);
    }

    proc_table[cpid].state = UNUSED;

    return proc_table[cpid].exit_status;
}

int64 sys_pipe(context_t* ctx) {
    int* fds = (int*)(ctx->gprs[0]);

    if (!user_range_ok(fds, 2 * sizeof(int))) {
        return -1;
    }

    file_t* files[2];
    if (alloc_pipe(files) == -1) {
        return -1;
    }

    int fd1 = alloc_fd(current_proc, files[0]);  // read head
    if (fd1 < 0) {
        close_pipe(files[0]);
        close_pipe(files[1]);
        return fd1;
    }

    int fd2 = alloc_fd(current_proc, files[1]);  // write head
    if (fd2 < 0) {
        current_proc->fds[fd1] = nullptr;
        close_pipe(files[0]);
        close_pipe(files[1]);
        return fd2;
    }

    fds[0] = fd1;
    fds[1] = fd2;

    return 0;
}

int64 sys_close(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);

    if (!check_fd(fd)) return -1;

    file_t* f = current_proc->fds[fd];

    current_proc->fds[fd] = NULL;

    switch (f->type) {
        case F_FILE:
            return file_close(f);
        case F_DIR:
            return file_close(f);
        case F_PIPE:
            return close_pipe(f);
        default:
            f->ref_count--;
            return 0;
    }
}

int64 sys_open(context_t* ctx) {
    const char* path = (const char*)(ctx->gprs[0]);
    int flags = (int)(ctx->gprs[1] & 0xFFFFFFFF);

    return file_open(path, flags);
}

int64 sys_lseek(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    int64 off = (int64)(ctx->gprs[1]);
    int whence = (int)(ctx->gprs[2] & 0xFFFFFFFF);

    if (!check_fd(fd)) return -EBADF;

    file_t* f = current_proc->fds[fd];

    switch (f->type) {
        case F_FILE:
            return file_lseek(f, off, whence);
        case F_DIR:
            return file_lseek(f, off,
                              whence);  // should this be a seperate func?
        default:
            return -ESPIPE;
    }
}

int64 sys_stat(context_t* ctx) {
    const char* path = (const char*)(ctx->gprs[0]);
    struct stat* st = (struct stat*)(ctx->gprs[1]);

    return file_stat(path, st);
}

int64 sys_fstat(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    struct stat* st = (struct stat*)(ctx->gprs[1]);

    if (!check_fd(fd)) return -EBADF;

    file_t* f = current_proc->fds[fd];

    switch (f->type) {
        case F_FILE:
            return file_fstat(f, st);
        case F_DIR:
            return file_fstat(f, st);
        case F_CONSOLE:
        case F_PIPE: {
            struct stat kst = {0};
            kst.type = T_OTHER;
            return copy_to_user(st, &kst, sizeof(kst)) ? 0 : -EFAULT;
        }
        default:
            return -EBADF;
    }
}

int64 sys_readdir(context_t* ctx) {
    int fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    struct dirent* d = (struct dirent*)(ctx->gprs[1]);

    if (!check_fd(fd)) return -EBADF;

    file_t* f = current_proc->fds[fd];

    switch (f->type) {
        case F_DIR:
            return file_readdir(f, d);
        default:
            return -ENOTDIR;
    }
}

int64 sys_mkdir(context_t* ctx) {
    const char* path = (const char*)(ctx->gprs[0]);

    return file_mkdir(path);
}

int64 sys_unlink(context_t* ctx) {
    const char* path = (const char*)(ctx->gprs[0]);

    return file_unlink(path);
}

int64 sys_chdir(context_t* ctx) {
    const char* path = (const char*)(ctx->gprs[0]);

    return file_chdir(path);
}

int64 sys_getcwd(context_t* ctx) {
    char* buf = (char*)(ctx->gprs[0]);
    uint64 size = (uint64)(ctx->gprs[1]);
    return file_getcwd(buf, size);
}

int64 sys_open_console(context_t* ctx) {
    (void)ctx;

    if (!get_foreground_proc()) {
        set_foreground_proc(current_proc);
    }
    if (!current_proc->reads_keyboard) {
        become_keyboard_reader();
    }

    int fd = alloc_fd(current_proc, &console_file);
    if (fd < 0) return fd;

    console_file.ref_count++;

    return fd;
}

int64 sys_fork(context_t* ctx) {
    (void)ctx;
    return k_fork(current_proc->pid);
}

int64 sys_execv(context_t* ctx) {
    const char* path = (const char*)(ctx->gprs[0]);
    const char** argv = (const char**)(ctx->gprs[1]);

    char k_path[PROC_MAX_PATH_SIZE];
    char* k_argv[PROC_MAX_ARGS + 1];
    char k_args_data[PROC_MAX_ARGS * PROC_MAX_ARG_SIZE];

    if (!argv) return -1;

    size_t i = 0, j = 0;
    while (argv[i] != nullptr) {
        size_t max = (PROC_MAX_ARGS * PROC_MAX_ARG_SIZE - j < PROC_MAX_ARG_SIZE)
                         ? PROC_MAX_ARGS * PROC_MAX_ARG_SIZE - j
                         : PROC_MAX_ARG_SIZE;
        ssize_t k = copy_string_from_user(k_args_data + j, argv[i], max);
        if (k < 0) return -1;
        k_argv[i] = &k_args_data[j];
        i++;
        j += k + 1;
        if (i >= PROC_MAX_ARGS) {
            break;
        }
    }
    k_argv[i] = nullptr;

    if (copy_string_from_user(k_path, path, PROC_MAX_PATH_SIZE) < 0) {
        return -1;
    }

    return k_exec(k_path, (const char**)k_argv, (int)i,
                  i * sizeof(char*) + j * sizeof(char));
}

int64 sys_dup(context_t* ctx) {
    int old_fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);

    if (!check_fd(old_fd)) return -1;

    int new_fd = alloc_fd(current_proc, current_proc->fds[old_fd]);

    if (new_fd < 0) return new_fd;

    file_t* f = current_proc->fds[old_fd];

    f->ref_count++;
    current_proc->fds[new_fd] = f;

    return new_fd;
}

int64 sys_dup2(context_t* ctx) {
    int old_fd = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    int new_fd = (int)(ctx->gprs[1] & 0xFFFFFFFF);

    if (!check_fd(old_fd)) return -1;

    if (new_fd < 0 || new_fd >= N_FDS) return -1;

    if (old_fd == new_fd) return new_fd;

    file_t* nf = current_proc->fds[new_fd];
    if (nf != nullptr) {
        switch (nf->type) {
            case (F_FILE):
                file_close(nf);
                break;
            case (F_DIR):
                file_close(nf);
                break;
            case (F_PIPE):
                close_pipe(nf);
                break;
            default:
                nf->ref_count--;
        }
    }

    file_t* cf = current_proc->fds[old_fd];
    cf->ref_count++;
    current_proc->fds[new_fd] = cf;
    return new_fd;
}

int64 sys_fs_trace(context_t* ctx) {
    (void)ctx;
    return fs_trace();
}
int64 sys_kill(context_t* ctx) {
    uint64 pid = (uint64)(ctx->gprs[0]);
    uint32 signal = (uint32)(ctx->gprs[1] & 0xFFFFFFFF);

    if (pid == 0) return -1;

    if (pid >= N_PROC) return -1;

    if (signal > 31) return -1;

    if (proc_table[pid].state == UNUSED || proc_table[pid].state == ZOMBIE) {
        return -1;
    }

    send_signal(&proc_table[pid], (int)signal);

    return 0;
}

int64 sys_killpg(context_t* ctx) {
    // TODO: implement process groups
    (void)ctx;
    return 0;
}

int64 handle_signal_return(context_t* ctx) {
    current_proc->context = ctx + 1;
    resume(current_proc);
    return 0;  // unreachable
}

int64 sys_sigaction(context_t* ctx) {
    int signal = (int)(ctx->gprs[0] & 0xFFFFFFFF);
    void (*handler)(void) = (void (*)(void))(ctx->gprs[1]);

    if (signal < 0 || signal > 31) {
        return -1;
    }

    current_proc->signal_handlers[signal] = handler;

    return 0;
}

typedef int64 (*syscall_function_t)(context_t* ctx);

syscall_function_t syscall_table[] = {[SYS_yield] = sys_yield,
                                      [SYS_ticks] = sys_ticks,
                                      [SYS_write] = sys_write,
                                      [SYS_read] = sys_read,
                                      [SYS_peek] = sys_peek,
                                      [SYS_getpid] = sys_getpid,
                                      [SYS_process_info] = sys_process_info,
                                      [SYS_init_canvas] = sys_init_canvas,
                                      [SYS_wait_for_vsync] = sys_wait_for_vsync,
                                      [SYS_spawn] = sys_spawn,
                                      [SYS_exit] = sys_exit,
                                      [SYS_wait] = sys_wait,
                                      [SYS_pipe] = sys_pipe,
                                      [SYS_close] = sys_close,
                                      [SYS_open] = sys_open,
                                      [SYS_lseek] = sys_lseek,
                                      [SYS_stat] = sys_stat,
                                      [SYS_fstat] = sys_fstat,
                                      [SYS_readdir] = sys_readdir,
                                      [SYS_mkdir] = sys_mkdir,
                                      [SYS_unlink] = sys_unlink,
                                      [SYS_chdir] = sys_chdir,
                                      [SYS_getcwd] = sys_getcwd,
                                      [SYS_freepages] = sys_freepages,
                                      [SYS_open_console] = sys_open_console,
                                      [SYS_fork] = sys_fork,
                                      [SYS_execv] = sys_execv,
                                      [SYS_dup] = sys_dup,
                                      [SYS_dup2] = sys_dup2,
                                      [SYS_fs_trace] = sys_fs_trace,
                                      [SYS_kill] = sys_kill,
                                      [SYS_killpg] = sys_killpg,
                                      [signal_ret] = handle_signal_return,
                                      [SYS_sigaction] = sys_sigaction};

#define N_SYSCALLS sizeof(syscall_table) / sizeof(syscall_table[0])

[[noreturn]] void handle_syscall(context_t* ctx, uint16 syscall_no) {
    if (syscall_no >= N_SYSCALLS) {
        ctx->gprs[0] = -1;
    } else {
        syscall_function_t syscall = syscall_table[syscall_no];
        ctx->gprs[0] = (syscall) ? syscall_table[syscall_no](ctx) : -1;
    }

    restore_context(ctx);
}
