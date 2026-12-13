#ifndef _UTILS_H
#define _UTILS_H

#include "types.h"

// Memory-mapped I/O helper macros for operating on 32-bit memory-mapped I/O
// "registers". `mmio_register32` returns a pointer to the register,
// `mmio_read32` reads the value of the register, and `mmio_write32` writes
// a value to the register.
//
// The cast to `volatile` is important because it tells the compiler that the
// value in the memory address can change at any time (since the address is
// wired to hardware device, rather than actual memory). This also prevents
// the compiler from optimizing away reads or writes to the MMIO register.
#define mmio_register32(reg) ((volatile uint32*)(reg))
#define mmio_read32(reg) (*(mmio_register32(reg)))
#define mmio_write32(reg, v) (*(mmio_register32(reg)) = (v))

#define ALIGN_DOWN(x, a) ((x) & ~((uintptr_t)(a) - 1))

#define offsetof(type, member) __builtin_offsetof(type, member)

// Spin the CPU for at least `ctr` cycles. Returns the number of cycles
// remaining (should be 0).
unsigned int delay_cycles(uint64 ctr);

// Copy n bytes from memory at `src` into memory at `dest`
// (works with overlapping memory).
void* memmove(void* dest, const void* src, uint64 n);

// Copy n bytes from memory at `src` into memory at `dest`. The regions must
// NOT overlap (use memmove for that); this lets it always copy forward.
void* memcpy(void* dest, const void* src, uint64 n);

// Fills the first n bytes of the memory pointed by src with the constant byte c
void* memset(void* src, char c, uint64 n);

void strcpy_s(char* dest, uint64 dest_sz, const char* src);

int strcmp(const char* a, const char* b);

// The length of the NUL-terminated string `s`, not counting the NUL.
size_t strlen(const char* s);

void panic(const char* fmt, ...);

#endif  // _UTILS_H
