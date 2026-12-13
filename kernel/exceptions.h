#ifndef EXCEPTIONS_H
#define EXCEPTIONS_H

#include "proc.h"

extern void exception_vector_table();
void handle_el0_sync(context_t* ctx);
void handle_el1_sync();

#endif  // EXCEPTIONS_H
