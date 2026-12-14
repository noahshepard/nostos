#include "proc.h"

#include "compositor.h"
#include "console.h"
#include "debug.h"
#include "file.h"
#include "fs/vfs.h"
#include "init.h"
#include "limits.h"
#include "pipe.h"
#include "printf.h"
#include "ringbuf.h"
#include "scheduling.h"
#include "types.h"
#include "utils.h"
#include "vm/mmu_init.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_switch.h"

proc_t proc_table[N_PROC];
proc_t* current_proc;

proc_t* alloc_proc() {
    proc_t* proc = NULL;
    for (size_t i = 0; i < N_PROC; i++) {
        if (proc_table[i].state == UNUSED) {
            proc = &proc_table[i];
            proc->yield_origin = YO_NONE;
            proc->pid = (uint64)i;
            proc->exit_status = 0;
            proc->total_runtime = 0;
            proc->signals = 0;
            memset(proc->signal_handlers, 0, 32 * sizeof(usignal_handler_t));
            reset_rbuf(&proc->input_buf);
            proc->reads_keyboard = false;
            proc->uses_vsync = false;
            proc->prev_foreground = (uint64)-1;
            break;
        }
    }
    return proc;
}

proc_t* get_proc(uint64 pid) {
    for (size_t i = 0; i < N_PROC; i++) {
        if (proc_table[i].state != UNUSED && proc_table[i].pid == pid) {
            return &proc_table[i];
        }
    }
    return NULL;
}

void print_proc_table() {
    for (size_t i = 0; i < N_PROC; i++) {
        if (proc_table[i].state != UNUSED) {
            printf("pid %lu \"%s\"", proc_table[i].pid, proc_table[i].name);
            if (proc_table[i].window != 0) {
                printf("window: %u ", proc_table[i].window);
            } else {
                printf("(no window) ");
            }

            switch (proc_table[i].state) {
                case (USED):
                    printf("USED\r\n");
                    break;
                case (RUNNABLE):
                    printf("RUNNABLE\r\n");
                    break;
                case (RUNNING):
                    printf("RUNNING\r\n");
                    break;
                case (BLOCKED):
                    printf("BLOCKED\r\n");
                    break;
                default:
                    printf("UNKNOWN\r\n");
                    break;
            }
        }
    }
}

bool check_fd(int fd) {
    if (fd >= N_FDS || fd < 0) {
        DEBUG(printf("Unsupported file descriptor: %d\n", fd));
        return false;
    }

    if (!current_proc->fds[fd]) {
        DEBUG(printf("Unassigned FD: %d\n", fd));
        return false;
    }

    return true;
}

int alloc_fd(proc_t* p, file_t* f) {
    for (int fd = 0; fd < N_FDS; fd++) {
        if (!p->fds[fd]) {
            p->fds[fd] = f;
            return fd;
        }
    }

    DEBUG(printf("Process %d has no free file descriptor\n", (int)p->pid));
    return -EMFILE;
}

[[noreturn]] void cleanup_proc(proc_t* proc, int status) {
    proc->exit_status = status;
    proc->reads_keyboard = false;

    for (int i = 0; i < N_FDS; i++) {
        if (proc->fds[i]) {
            switch (proc->fds[i]->type) {
                case F_FILE:
                    file_close(proc->fds[i]);
                    break;
                case F_DIR:
                    file_close(proc->fds[i]);
                    break;
                case F_PIPE:
                    close_pipe(proc->fds[i]);
                    break;
                default:
                    proc->fds[i]->ref_count--;
                    break;
            }
        }
    }

    vfs_put(proc->wd);

    if (get_foreground_proc() == proc) {
        update_exit_foreground(proc);
    }

    kill_window(proc->window);
    free_canvas(proc);

    for (size_t i = 0; i < N_PROC; i++) {
        if (proc_table[i].ppid == proc->pid) {
            if (proc_table[i].state == ZOMBIE) {
                proc_table[i].state = UNUSED;
            }
            proc_table[i].ppid = (uint64)-1;
        }
        if (proc_table[i].prev_foreground == proc->pid) {
            proc_table[i].prev_foreground = (uint64)-1;
        }
    }

    if (proc->ppid == (uint64)-1 || proc_table[proc->ppid].state == ZOMBIE ||
        proc_table[proc->ppid].state == UNUSED) {
        proc->state = UNUSED;
    } else {
        proc->state = ZOMBIE;
        wakeup(&proc_table[proc->ppid]);
    }

    mmu_switch_ttbr0(mmu_ptr_to_pa(kernel_ttbr0));
    pagetable_destroy(proc->pt_l0);
    proc->pt_l0 = nullptr;
    scheduler();
}
