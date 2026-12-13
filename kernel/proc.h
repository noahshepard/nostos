#ifndef PROC_H
#define PROC_H

#include <stdnoreturn.h>

#include "constant.h"
#include "file.h"
#include "limits.h"
#include "ringbuf.h"
#include "types.h"
#include "vm/mmu_map.h"

typedef enum proc_state {
    UNUSED = 0,
    USED,
    RUNNABLE,
    RUNNING,
    BLOCKED,
    ZOMBIE
} proc_state_t;

typedef enum proc_yield_origin {
    YO_NONE = 0,
    YO_INTERRUPT,
    YO_MANUAL
} proc_yield_origin_t;

typedef struct context {
    uint64 fp;
    uint64 lr;
    uint64 gprs[29];
    uint64 elr_el1;
    uint64 spsr_el1;
    uint64 sp_el0;
} context_t;

_Static_assert(sizeof(context_t) == S_FRAME_SIZE,
               "context_t must be S_FRAME_SIZE");

typedef struct canvas {
    uint32* pixels;
    uint32 width;
    uint32 height;
    uint32 pitch;  // bytes
    uint32 pitch_w;
    volatile uint32 changed;
    uint32 in_sync0;
    uint32 in_sync1;
} canvas_t;

typedef void (*usignal_handler_t)(void);

typedef struct proc {
    uint64 pid;
    uint64 ppid;
    proc_state_t state;
    proc_yield_origin_t yield_origin;
    uint64 mlfq_level;
    uint64 total_runtime;
    uint64 start_time;
    int64 exit_status;
    pagetable_t pt_l0;
    file_t* fds[N_FDS];
    void* entry_point;
    uint64 prev_foreground;
    void* blocked_on;
    context_t* context;
    canvas_t* canvas;
    struct vnode* wd;
    uint32* pixels_kptr;
    usignal_handler_t signal_handlers[32];
    uint32 signals;
    uint8 window;
    rbuf_t input_buf;
    bool reads_keyboard;
    bool uses_vsync;
    char name[PROC_MAX_NAME_SIZE];
} proc_t;

typedef struct proc_info {
    uint64 pid;
    uint64 ppid;
    uint64 state;
    char name[PROC_MAX_NAME_SIZE];
} proc_info_t;

extern proc_t proc_table[N_PROC];
extern proc_t* current_proc;

proc_t* alloc_proc();
proc_t* get_proc(uint64 pid);

[[noreturn]] void cleanup_proc(proc_t* proc, int status);

void print_proc_table();

bool check_fd(int fd);

// Installs f in the lowest free slot of p's fd table and returns that fd, or
// -EMFILE if the table is full. Does not touch f->ref_count: the caller takes
// the reference before calling and drops it if this fails.
int alloc_fd(proc_t* p, file_t* f);

#endif
