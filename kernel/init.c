#include "init.h"

#include "aarch64.h"
#include "drivers/fb.h"
#include "elf.h"
#include "file.h"
#include "fs/path.h"
#include "kalloc.h"
#include "limits.h"
#include "memlayout.h"
#include "printf.h"
#include "proc.h"
#include "queue.h"
#include "scheduling.h"
#include "utils.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_map.h"
#include "vm/mmu_regs.h"
#include "vm/tlb.h"

// Program entry points (given by the linker)
extern unsigned char _binary_user_squares_elf_start[];
extern unsigned char _binary_user_pi_elf_start[];

// Added in Project 3. Each of these exists only once you have created the
// corresponding user/<name>.c -- the linker generates one of these symbols
// per user program automatically.
extern unsigned char _binary_user_idle_elf_start[];     // Quest 2
extern unsigned char _binary_user_keytest_elf_start[];  // Quest 2
extern unsigned char _binary_user_basic_elf_start[];    // Quest 2 (provided)
extern unsigned char _binary_user_logo_elf_start[];     // Quest 3
extern unsigned char _binary_user_term_elf_start[];     // Quest 3
extern unsigned char _binary_user_pong_elf_start[];     // Quest 3 (provided)
extern unsigned char _binary_user_clock_elf_start[];    // Quest 4 (provided)

// Added in Project 4. The diab_* programs (in user/diabolical/) misbehave on
// purpose (Quest 1); snake is a program we compiled for you (Quest 4, Part D),
// which the build embeds from user/prebuilt/snake.elf. basic_serial exists
// once you create user/basic_serial.c (Quest 3).
extern unsigned char _binary_user_diab_brk_elf_start[];
extern unsigned char _binary_user_diab_irqoff_elf_start[];
extern unsigned char _binary_user_diab_timer_elf_start[];
extern unsigned char _binary_user_diab_vectors_elf_start[];
extern unsigned char _binary_user_diab_crash_elf_start[];
extern unsigned char _binary_user_diab_stack_elf_start[];
extern unsigned char _binary_user_basic_serial_elf_start[];  // Quest 3
extern unsigned char _binary_user_snake_elf_start[];  // Quest 4 (provided)

extern unsigned char _binary_user_primecheck_elf_start[];
extern unsigned char _binary_user_hello_elf_start[];
extern unsigned char _binary_user_counter_elf_start[];

/*unsigned char* executables[] = {
    _binary_user_idle_elf_start,  _binary_user_term_elf_start,
    _binary_user_basic_elf_start, _binary_user_clock_elf_start,
    _binary_user_pong_elf_start,  nullptr};

char* executable_names[] = {"idle", "term", "basic", "clock", "pong",
nullptr};*/

const char* boot_programs[] = {"/bin/idle", "/bin/vtty"};

#define N_BOOT_PROGS (sizeof(boot_programs) / sizeof(boot_programs[0]))

#define N_WINDOWS 4

bool used_windows[N_WINDOWS + 1] = {
    true};  // initalizes dummy window '0' to true, rest to false

_Static_assert(N_PROC < QUEUE_MAX_SIZE,
               "QUEUE_MAX_SIZE must be at least N_PROC");

uint8 alloc_canvas(proc_t* proc) {
    if (!proc) return 0;

    uint8 window = 0;
    for (uint8 i = 1; i <= N_WINDOWS; i++) {
        if (!used_windows[i]) {
            window = i;
            used_windows[i] = true;
            break;
        }
    }

    if (!window) return 0;

    uint32 width = (FB_WIDTH / 2) - 4;
    uint32 height = (FB_HEIGHT / 2) - 4;

    size_t canvas_size = width * height * sizeof(uint32);

    if (pagetable_add_range_mapping(proc->pt_l0, USER_CANVAS_BASE,
                                    CANVASES_BASE + proc->pid * CANVAS_SIZE,
                                    CANVAS_SIZE, DESC_RW_PAGE_ATTR) < 0)
        return 0;
    tlb_flush_all();

    canvas_t* canvas =
        (canvas_t*)mmu_pa_to_ptr(CANVASES_BASE + proc->pid * CANVAS_SIZE);
    uint32* pixels = (uint32*)((uint8*)canvas + PAGE_SIZE);

    canvas->pixels = (uint32*)(USER_CANVAS_BASE + PAGE_SIZE);
    canvas->height = height;
    canvas->width = width;
    canvas->changed = true;
    canvas->pitch = width * sizeof(uint32);
    canvas->pitch_w = width;
    canvas->in_sync0 = false;
    canvas->in_sync1 = false;

    memset(pixels, 0xFF, canvas_size);

    proc->canvas = canvas;
    proc->window = window;
    proc->pixels_kptr = pixels;

    return window;
}

bool free_canvas(proc_t* proc) {
    if (!proc) return false;

    if (proc->window) {
        used_windows[proc->window] = false;
        proc->window = 0;
    }

    return true;
}

void init(void) {
    for (size_t i = 0; i < N_BOOT_PROGS; i++) {
        proc_t* proc = alloc_proc();

        proc->ppid = -1;

        if (load_elf(boot_programs[i], proc) < 0) {
            proc->state = UNUSED;
            return;
        }

        proc->fds[0] = &console_file;
        proc->fds[1] = &console_file;
        console_file.ref_count += 2;

        if (N_FDS > 2) {
            memset(&proc->fds[2], 0, (N_FDS - 2) * sizeof(file_t*));
        }

        proc->window = 0;

        path_lookup(nullptr, "/", &proc->wd);

        if (i != 0) queue_push(&fqs[0], proc);
        proc->mlfq_level = 0;
        proc->state = RUNNABLE;
    }
    print_proc_table();
}

int64 k_spawn(const char* path, int stdin_fd, int stdout_fd, uint64 ppid) {
    if (!check_fd(stdin_fd) || !check_fd(stdout_fd)) {
        return -1;
    }

    proc_t* proc = alloc_proc();
    if (!proc) return -1;

    if (load_elf(path, proc) < 0) {
        proc->state = UNUSED;
        return -1;
    }

    proc->ppid = ppid;
    proc->window = 0;
    proc->fds[0] = current_proc->fds[stdin_fd];
    proc->fds[0]->ref_count++;
    proc->fds[1] = current_proc->fds[stdout_fd];
    proc->fds[1]->ref_count++;

    if (N_FDS > 2) {
        memset(&proc->fds[2], 0, (N_FDS - 2) * sizeof(file_t*));
    }

    proc->wd = current_proc->wd;
    vfs_ref(proc->wd);

    queue_push(&fqs[0], proc);
    proc->state = RUNNABLE;
    return (int64)proc->pid;
}

int64 k_fork(uint64 ppid) {
    proc_t* proc = alloc_proc();
    if (!proc) goto err;

    proc->ppid = ppid;

    // copy pagetables!
    proc->pt_l0 = pagetable_copy(current_proc->pt_l0);
    if (!proc->pt_l0) {
        goto err_proc;
    }

    if (current_proc->window) {
        proc->window = alloc_canvas(proc);
        if (!proc->window) {
            goto err_pt;
        }
    }

    for (size_t i = 0; i < N_FDS; i++) {
        proc->fds[i] = current_proc->fds[i];
        if (proc->fds[i]) {
            proc->fds[i]->ref_count++;
        }
    }

    context_t* ctx =
        (context_t*)((KSTACK_START + (proc->pid + 1) * KSTACK_SIZE) -
                     sizeof(context_t));

    memcpy(ctx, current_proc->context, sizeof(context_t));
    ctx->gprs[0] = 0;
    proc->context = ctx;

    proc->wd = current_proc->wd;
    vfs_ref(proc->wd);

    queue_push(&fqs[0], proc);
    proc->state = RUNNABLE;
    return (int64)proc->pid;
err_pt:
    pagetable_destroy(proc->pt_l0);
err_proc:
    memset(proc, 0, sizeof(struct proc));
err:
    return -1;
}
