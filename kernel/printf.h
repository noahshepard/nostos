#ifndef _PRINTF_H
#define _PRINTF_H

#include "types.h"

static const char hex_table[] = "0123456789abcdef";

int vprintf(const char* restrict format, va_list args);

int printf(const char* restrict format, ...);

#endif  // _PRINTF_H
