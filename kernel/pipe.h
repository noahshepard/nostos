#ifndef PIPE_H
#define PIPE_H

#include "file.h"
#include "types.h"

#define PIPE_SIZE 0x1000
#define N_PIPE 0x10

int alloc_pipe(file_t* fs[2]);
int close_pipe(file_t* f);

int pipe_write(file_t* f, const uint8* ubuf, size_t n);
int pipe_read(file_t* f, uint8* ubuf, size_t n);
int pipe_peek(file_t* f);

#endif
