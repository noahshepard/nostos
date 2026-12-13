#ifndef _U_STRING_H
#define _U_STRING_H

#include "u_types.h"

int snprintf(char* s, size_t n, const char* fmt, ...);

int vsnprintf(char* str, size_t n, const char* format, va_list args);

void* memmove(void* dest, const void* src, size_t n);

// Returns <0, 0, or >0 if a sorts before, equal to, or after b
int str_cmp(const char* a, const char* b);

#endif  // _U_STRING_H
