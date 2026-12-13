#include "pipe.h"

#include "file.h"
#include "proc.h"
#include "scheduling.h"
#include "signal.h"
#include "uaccess.h"
#include "utils.h"

struct pipe {
    file_t r;
    file_t w;
    size_t rh;
    size_t wh;
    size_t size;
    uint8 mem[PIPE_SIZE];
    bool in_use;
};

struct pipe pipes[N_PIPE] = {
    [0 ... N_PIPE - 1] = {
        .r = (file_t){.ref_count = 0, .type = F_PIPE, .flags = O_RDONLY},
        .w = (file_t){.ref_count = 0, .type = F_PIPE, .flags = O_WRONLY},
        .rh = 0,
        .wh = 0,
        .size = 0,
        .in_use = false,
        .mem = {0}}};

int alloc_pipe(file_t* fs[2]) {
    for (size_t i = 0; i < N_PIPE; i++) {
        if (!pipes[i].in_use) {
            pipes[i].in_use = true;
            pipes[i].r.ref_count++;
            pipes[i].w.ref_count++;
            fs[0] = &pipes[i].r;
            fs[1] = &pipes[i].w;
            return 0;
        }
    }
    return -1;
}

int close_pipe(file_t* f) {
    if (!f) return -1;

    if (f->type != F_PIPE) {
        return -1;
    }

    if (!f->ref_count) return -1;
    f->ref_count--;

    struct pipe* pipe =
        file_readable(f) ? (struct pipe*)((uint8*)f - offsetof(struct pipe, r))
                         : (struct pipe*)((uint8*)f - offsetof(struct pipe, w));

    wakeup(f);  // wakes up for EOF

    if (!pipe->in_use) {
        panic("User had unalloced pipe!\r\n");
    }

    if (!pipe->r.ref_count && !pipe->w.ref_count) {
        pipe->in_use = false;
        pipe->size = 0;
        pipe->rh = 0;
        pipe->wh = 0;
        memset(pipe->mem, 0, PIPE_SIZE);
    }

    return 0;
}

#define PIPE_RW_CHUNK_SZ 128

int pipe_write(file_t* f, const uint8* ubuf, size_t n) {
    if (f->type != F_PIPE || !file_writable(f) || f->ref_count == 0) return -1;

    struct pipe* pipe = (struct pipe*)((uint8*)f - offsetof(struct pipe, w));

    if (!pipe->in_use) {
        panic("User had unalloced pipe!\r\n");
    }

    if (!user_range_ok(ubuf, n)) return -1;

    if (n == 0) return 0;

    if (pipe->r.ref_count == 0) {
        current_proc->signals |= (1u << SIGPIPE);
        return -1;
    }

    uint8 kbuf[PIPE_RW_CHUNK_SZ];

    for (size_t i = 0; i < (n / PIPE_RW_CHUNK_SZ); i++) {
        if (!copy_from_user(kbuf, ubuf + (i * PIPE_RW_CHUNK_SZ),
                            PIPE_RW_CHUNK_SZ))
            return -1;
        for (size_t j = 0; j < PIPE_RW_CHUNK_SZ; j++) {
            while (pipe->size == PIPE_SIZE) {
                if (pipe->r.ref_count == 0) {
                    current_proc->signals |= (1u << SIGPIPE);
                    return (i * PIPE_RW_CHUNK_SZ + j)
                               ? (int)(i * PIPE_RW_CHUNK_SZ + j)
                               : -1;
                }
                wakeup(&pipe->w);
                block(&pipe->r);
            }
            pipe->mem[pipe->wh] = kbuf[j];
            pipe->wh = (pipe->wh + 1) % PIPE_SIZE;
            pipe->size++;
        }
    }

    size_t end_chunks = (n / PIPE_RW_CHUNK_SZ) * PIPE_RW_CHUNK_SZ;
    if (!copy_from_user(kbuf, ubuf + end_chunks, n - end_chunks)) return -1;
    for (size_t j = 0; j < n - end_chunks; j++) {
        while (pipe->size == PIPE_SIZE) {
            if (pipe->r.ref_count == 0) {
                current_proc->signals |= (1u << SIGPIPE);
                return (end_chunks + j) ? (int)(end_chunks + j) : -1;
            }
            wakeup(&pipe->w);
            block(&pipe->r);
        }
        pipe->mem[pipe->wh] = kbuf[j];
        pipe->wh = (pipe->wh + 1) % PIPE_SIZE;
        pipe->size++;
    }

    wakeup(&pipe->w);

    return (int)n;
}

int pipe_read(file_t* f, uint8* ubuf, size_t n) {
    if (f->type != F_PIPE || !file_readable(f) || f->ref_count == 0) return -1;

    struct pipe* pipe = (struct pipe*)((uint8*)f - offsetof(struct pipe, r));

    if (!pipe->in_use) {
        panic("User had unalloced pipe!\r\n");
    }

    if (!user_range_ok(ubuf, n)) {
        return -1;
    }

    if (n == 0) return 0;

    while (pipe->size == 0) {
        if (pipe->w.ref_count == 0) {
            return 0;
        }
        wakeup(&pipe->r);
        block(&pipe->w);
    }

    uint8 kbuf[PIPE_RW_CHUNK_SZ];

    size_t i = 0, j = 0;
    while (pipe->size != 0 && i < n) {
        if (j == PIPE_RW_CHUNK_SZ) {
            if (!copy_to_user(ubuf + (i - j), kbuf, PIPE_RW_CHUNK_SZ)) {
                return -1;
            }
            j = 0;
        }

        kbuf[j] = pipe->mem[pipe->rh];
        pipe->rh = (pipe->rh + 1) % PIPE_SIZE;
        pipe->size--;

        i++;
        j++;
    }

    if (!copy_to_user(ubuf + (i - j), kbuf, j)) {
        return -1;
    }

    return (int)i;
}

int pipe_peek(file_t* f) {
    if (f->type != F_PIPE || !file_readable(f) || f->ref_count == 0) return -1;

    struct pipe* pipe = (struct pipe*)((uint8*)f - offsetof(struct pipe, r));

    if (!pipe->in_use) {
        panic("User had unalloced pipe!\r\n");
    }

    // regardless of write head state, if there are
    // bytes in the pipe, return them.
    if (pipe->size > 0) return (int)pipe->size;

    if (pipe->w.ref_count == 0) return -1;

    return 0;
}
