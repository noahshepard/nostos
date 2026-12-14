#ifndef LIMITS_H
#define LIMITS_H

#include "memlayout.h"
#include "types.h"

// Process Size/Count
#define PROC_MAX_NAME_SIZE 16lu
#define PROC_MAX_PATH_SIZE 256lu
#define PROC_MAX_ARGS 8lu
#define PROC_MAX_ARG_SIZE 32lu

#define N_PROC 16lu
#define PROC_STACK_SIZE 0x8000lu

#define N_FDS 32

#endif
