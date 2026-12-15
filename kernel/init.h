#ifndef INIT_H
#define INIT_H

#include "proc.h"
#include "types.h"

void init(void);

uint8 alloc_canvas(proc_t* proc);
bool free_canvas(proc_t* proc);

int64 k_spawn(const char* path, int stdin_fd, int stdout_fd, uint64 ppid);
int64 k_fork(uint64 ppid);
int64 k_exec(const char* path, const char** argv, int argc, size_t argv_size);

#endif  // INIT_H
