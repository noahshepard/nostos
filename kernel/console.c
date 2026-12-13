#include "console.h"

#include "context.h"
#include "debug.h"
#include "drivers/uart.h"
#include "file.h"
#include "printf.h"
#include "proc.h"
#include "ringbuf.h"
#include "scheduling.h"
#include "signal.h"
#include "uaccess.h"
#include "utils.h"

proc_t* foreground_proc = nullptr;

typedef enum console_state {
    NORMAL = 0,
    RECV_ESC,
    RECV_BRACKET,
} console_state_t;

console_state_t state = NORMAL;
bool foreground_proc_update = true;

proc_t* pick_next_foreground() {
    if (foreground_proc && foreground_proc->pid >= N_PROC) {
        panic("Unexpected pid %lu >N_PROC\r\n", foreground_proc->pid);
    }
    uint64 pid = (foreground_proc) ? foreground_proc->pid : 0;

    size_t idx;
    for (size_t i = 1; i <= N_PROC; i++) {
        idx = (pid + i) % N_PROC;
        if (proc_table[idx].state != UNUSED && proc_table[idx].reads_keyboard &&
            idx != 0) {
            set_foreground_proc(&proc_table[idx]);
            return &proc_table[idx];
        }
    }
    return nullptr;
}

void update_exit_foreground(proc_t* proc) {
    uint64 prev = proc->prev_foreground;
    if (prev < N_PROC && proc_table[prev].state != ZOMBIE &&
        proc_table[prev].state != UNUSED) {
        set_foreground_proc(&proc_table[prev]);
        return;
    }

    set_foreground_proc(pick_next_foreground());
}

void deliver_input(char c) {
    if (!foreground_proc) return;

    rbuf_push(&foreground_proc->input_buf, c);
    wakeup(&foreground_proc->input_buf);
}

void console_handle_input(char c) {
    if (c == 0x3 && foreground_proc) {
        send_signal(foreground_proc, SIGINT);
        return;
    }

    switch (state) {
        case NORMAL:
            if (c == 0x1B) {
                state = RECV_ESC;
                return;
            }
            deliver_input(c);
            return;
        case RECV_ESC:
            if (c == '[') {
                state = RECV_BRACKET;
                return;
            }
            deliver_input(0x1B);
            deliver_input(c);
            state = NORMAL;
            return;
        case RECV_BRACKET:
            state = NORMAL;
            if (c == 'Z') {
                pick_next_foreground();
                foreground_proc_update = true;
                return;
            }
            deliver_input(0x1B);
            deliver_input('[');
            deliver_input(c);
            return;
    }
}

proc_t* get_foreground_proc() {
    return foreground_proc;
}

void set_foreground_proc(proc_t* proc) {
    if (!proc) return;
    proc->reads_keyboard = true;
    printf("NEW FOREGROUND PROCESS: pid: %lu (%s)\r\n", proc->pid, proc->name);
    foreground_proc = proc;
    foreground_proc_update = true;
}

#define RW_CHUNK_SIZE 128

int console_write(file_t* f, const uint8* ubuf, size_t n) {
    if (!f) {
        return -1;
    }

    if (f->type != F_CONSOLE) {
        DEBUG(printf("Write only supported for console FDs\n"));
        return -1;
    }

    if (!user_range_ok(ubuf, n)) {
        return -1;
    }

    char write_buf[RW_CHUNK_SIZE];

    for (size_t i = 0; i < (n / RW_CHUNK_SIZE); i++) {
        copy_from_user(write_buf, ubuf + (i * RW_CHUNK_SIZE), RW_CHUNK_SIZE);
        for (size_t j = 0; j < RW_CHUNK_SIZE; j++) {
            uart_send_char(write_buf[j]);
        }
    }

    size_t end_chunks = (n / RW_CHUNK_SIZE) * RW_CHUNK_SIZE;
    copy_from_user(write_buf, ubuf + end_chunks, n - end_chunks);
    for (size_t i = 0; i < n - end_chunks; i++) {
        uart_send_char(write_buf[i]);
    }

    return (int64)n;
}

void become_keyboard_reader() {
    uint64 ppid = current_proc->ppid;
    while (ppid != (uint64)-1) {
        if (get_foreground_proc() == &proc_table[ppid]) {
            current_proc->prev_foreground = ppid;
            set_foreground_proc(current_proc);
            break;
        }
        ppid = proc_table[ppid].ppid;
    }
    current_proc->reads_keyboard = true;
}

int console_read(file_t* f, uint8* ubuf, size_t n) {
    if (f->type != F_CONSOLE) {
        DEBUG(printf("Read only supported for console FDs\n"));
        return -1;
    }

    if (n == 0) {
        return 0;
    }

    if (!get_foreground_proc()) {
        set_foreground_proc(current_proc);
    }
    if (!current_proc->reads_keyboard) {
        become_keyboard_reader();
    }

    while (rbuf_empty(&current_proc->input_buf)) {
        block(&current_proc->input_buf);
    }

    char read_buf[RW_CHUNK_SIZE];
    size_t i = 0, j = 0;
    while (!rbuf_empty(&current_proc->input_buf) && i < n) {
        if (j == RW_CHUNK_SIZE) {
            if (!copy_to_user(ubuf + (i - j), read_buf, RW_CHUNK_SIZE)) {
                return -1;
            }
            j = 0;
        }

        read_buf[j] = rbuf_front(&current_proc->input_buf);
        rbuf_pop(&current_proc->input_buf);

        i++;
        j++;
    }

    if (!copy_to_user(ubuf + (i - j), read_buf, j)) {
        return -1;
    }

    return (int)i;
}

int console_peek(file_t* f) {
    if (f->type != F_CONSOLE) {
        DEBUG(printf("Peek only supported for console FDs\n"));
        return -1;
    }

    if (!get_foreground_proc()) {
        set_foreground_proc(current_proc);
    }
    if (!current_proc->reads_keyboard) {
        become_keyboard_reader();
    }

    return (int)rbuf_size(&current_proc->input_buf);
}
