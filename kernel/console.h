#ifndef CONSOLE_H
#define CONSOLE_H

#include "proc.h"
#include "types.h"

void console_handle_input(char c);

proc_t* get_foreground_proc();
void set_foreground_proc(proc_t* proc);

void update_exit_foreground(proc_t* proc);
void become_keyboard_reader();

int console_write(file_t* f, const uint8* ubuf, size_t n);
int console_read(file_t* f, uint8* ubuf, size_t n);
int console_peek(file_t* f);

extern bool foreground_proc_update;

#endif  // CONSOLE_H
