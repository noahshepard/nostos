#ifndef CONTEXT_H
#define CONTEXT_H
#include "proc.h"

[[noreturn]] void restore_context(context_t* c);
[[noreturn]] void signal_tmp();
void yield_entry(void);
#endif  // CONTEXT_H
