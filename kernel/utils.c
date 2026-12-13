#include "utils.h"

#include "interrupts.h"
#include "printf.h"

unsigned int delay_cycles(uint64 ctr) {
    while (ctr--) {
        __asm__ volatile("nop");
    }
    return ctr;
}

void* memmove(void* dest, const void* src, uint64 n) {
    uint8* d = dest;
    const uint8* s = src;

    if (d == s || n == 0) {
        return dest;
    }

    // Words can only be used if dest and src share the same alignment, so
    // that aligning one aligns the other.
    const uint64 wsz = sizeof(uint64);
    int word_ok = (((uintptr_t)d ^ (uintptr_t)s) & (wsz - 1)) == 0;

    if (d < s) {
        // dest is below src: a forward copy never overwrites a source byte
        // before it has been read.
        if (word_ok) {
            // Bytes up to the first word boundary.
            while (n > 0 && ((uintptr_t)d & (wsz - 1)) != 0) {
                *d++ = *s++;
                n--;
            }
            uint64* dw = (uint64*)d;
            const uint64* sw = (const uint64*)s;
            for (; n >= wsz; n -= wsz) {
                *dw++ = *sw++;
            }
            d = (uint8*)dw;
            s = (const uint8*)sw;
        }
        // Remaining tail bytes (or everything, if misaligned).
        while (n > 0) {
            *d++ = *s++;
            n--;
        }
    } else {
        // dest is above src: copy backward so the overlapping tail of src
        // is read before it is clobbered. Work from the end pointers.
        d += n;
        s += n;
        if (word_ok) {
            // Bytes down to the last word boundary.
            while (n > 0 && ((uintptr_t)d & (wsz - 1)) != 0) {
                *--d = *--s;
                n--;
            }
            uint64* dw = (uint64*)d;
            const uint64* sw = (const uint64*)s;
            for (; n >= wsz; n -= wsz) {
                *--dw = *--sw;
            }
            d = (uint8*)dw;
            s = (const uint8*)sw;
        }
        // Remaining head bytes (or everything, if misaligned).
        while (n > 0) {
            *--d = *--s;
            n--;
        }
    }

    return dest;
}

void* memcpy(void* dest, const void* src, uint64 n) {
    // Assumes the regions do not overlap, so we can always copy forward and
    // skip memmove's direction check.
    uint8* d = dest;
    const uint8* s = src;
    const uint64 wsz = sizeof(uint64);

    // Copy bytes until dest is word aligned.
    while (n > 0 && ((uintptr_t)d & (wsz - 1)) != 0) {
        *d++ = *s++;
        n--;
    }

    uint64* dw = (uint64*)d;
    uint64 off = (uintptr_t)s & (wsz - 1);

    if (off == 0) {
        // src is also aligned: copy word for word.
        const uint64* sw = (const uint64*)s;
        for (; n >= wsz; n -= wsz) {
            *dw++ = *sw++;
        }
        s = (const uint8*)sw;
    } else if (n >= wsz) {
        // src is misaligned. With the MMU off, memory is Device memory and
        // unaligned word accesses fault, so read aligned words from src and
        // shift adjacent pairs together (little-endian) into each dest word.
        const uint64* sw = (const uint64*)(s - off);
        uint64 lo_shift = off * 8;
        uint64 hi_shift = 64 - lo_shift;
        uint64 prev = *sw++;
        for (; n >= wsz; n -= wsz) {
            uint64 cur = *sw++;
            *dw++ = (prev >> lo_shift) | (cur << hi_shift);
            prev = cur;
        }
        // sw is one word past the last word read; step back to the next
        // unconsumed source byte.
        s = (const uint8*)(sw - 1) + off;
    }
    d = (uint8*)dw;

    // Remaining tail bytes.
    while (n > 0) {
        *d++ = *s++;
        n--;
    }

    return dest;
}

void* memset(void* src, char c, uint64 n) {
    char* s = src;
    for (uint64 i = 0; i < n; ++i) {
        s[i] = c;
    }

    return src;
}

void strcpy_s(char* dest, uint64 dest_sz, const char* src) {
    if (!dest || !src || !dest_sz) return;

    size_t i = 0;
    for (; src[i] != '\0' && i < (dest_sz - 1); i++) {
        dest[i] = src[i];
    }

    dest[i] = '\0';
}

void panic(const char* fmt, ...) {
    disable_interrupts();
    printf("[PANIC] ");
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);

    disable_interrupts();

    for (;;);
}

int strcmp(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8)*a - (int)(uint8)*b;
}

size_t strlen(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}
