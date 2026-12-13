#include "u_string.h"

#include "u_types.h"

static const char hex_table[] = "0123456789abcdef";

typedef struct {
    char* buf;  /* destination buffer (may be NULL if cap == 0) */
    size_t cap; /* total size of buf, including room for the NUL */
    size_t len; /* chars that would have been written so far */
} sink_t;

static void sink_putc(sink_t* s, char c) {
    /* Always count the char, but only store it if there is room left for it
     * plus the terminating NUL. */
    if (s->len + 1 < s->cap) {
        s->buf[s->len] = c;
    }
    s->len++;
}

static void sink_puts(sink_t* s, const char* str) {
    while (*str) {
        sink_putc(s, *str++);
    }
}

static void sink_terminate(sink_t* s) {
    if (s->cap == 0) {
        return;
    }
    s->buf[s->len < s->cap ? s->len : s->cap - 1] = '\0';
}

static void print_lu(sink_t* s, uint64 n) {
    char tmp[20]; /* UINT64_MAX has 20 digits */
    int32 i = 0;
    do {
        tmp[i++] = (char)((n % 10) + '0');
        n /= 10;
    } while (n);
    while (i > 0) {
        sink_putc(s, tmp[--i]);
    }
}

static void print_l(sink_t* s, int64 n) {
    uint64 u = (uint64)n;
    if (n < 0) {
        sink_putc(s, '-');
        u = 0 - u;
    }
    print_lu(s, u);
}

static void print_u(sink_t* s, uint32 n) {
    print_lu(s, (uint64)n);
}

static void print_d(sink_t* s, int32 n) {
    print_l(s, (int64)n);
}

static void print_lx(sink_t* s, uint64 n) {
    sink_putc(s, '0');
    sink_putc(s, 'x');
    for (int32 i = 60; i >= 0; i -= 4) {
        sink_putc(s, hex_table[(n >> i) & 0x0F]);
    }
}

static void print_x(sink_t* s, uint32 n) {
    sink_putc(s, '0');
    sink_putc(s, 'x');
    for (int32 i = 28; i >= 0; i -= 4) {
        sink_putc(s, hex_table[(n >> i) & 0x0F]);
    }
}

int vsnprintf(char* str, size_t n, const char* format, va_list args) {
    sink_t s;
    s.buf = str;
    s.cap = str ? n : 0;
    s.len = 0;

    if (!format) {
        sink_terminate(&s);
        return -1;
    }

    while (*format != '\0') {
        if (*format != '%') {
            sink_putc(&s, *format++);
            continue;
        }

        format++; /* skip '%' */
        switch (*format) {
            case 'c': {
                char c = (char)va_arg(args, int);
                sink_putc(&s, c);
                break;
            }
            case 's': {
                char* arg = va_arg(args, char*);
                sink_puts(&s, arg ? arg : "(null)");
                break;
            }
            case 'd': {
                int32 d = va_arg(args, int32);
                print_d(&s, d);
                break;
            }
            case 'u': {
                uint32 u = va_arg(args, uint32);
                print_u(&s, u);
                break;
            }
            case 'x': {
                uint32 x = va_arg(args, uint32);
                print_x(&s, x);
                break;
            }
            case 'l': {
                char next = format[1];
                if (next == 'd') {
                    print_l(&s, va_arg(args, int64));
                    format++;
                } else if (next == 'u') {
                    print_lu(&s, va_arg(args, uint64));
                    format++;
                } else if (next == 'x') {
                    print_lx(&s, va_arg(args, uint64));
                    format++;
                } else {
                    sink_puts(&s,
                              "\nsnprintf: unrecognized format specifier "
                              "'l'\n");
                    sink_terminate(&s);
                    return -1;
                }
                break;
            }
            case 'p': {
                void* p = va_arg(args, void*);
                print_lx(&s, (uint64)p);
                break;
            }
            case '%':
                sink_putc(&s, '%');
                break;
            case '\0':
                /* Format ended right after '%'. Bail before format++ walks
                 * past the terminator. */
                sink_puts(&s, "\nsnprintf: dangling '%'\n");
                sink_terminate(&s);
                return -1;
            default:
                sink_puts(&s, "\nsnprintf: unrecognized format specifier '");
                sink_putc(&s, *format);
                sink_puts(&s, "'\n");
                sink_terminate(&s);
                return -1;
        }
        format++;
    }

    sink_terminate(&s);
    return (int)s.len;
}

int snprintf(char* s, size_t n, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int ret = vsnprintf(s, n, fmt, args);
    va_end(args);
    return ret;
}

void* memmove(void* dest, const void* src, size_t n) {
    uint8* d = (uint8*)dest;
    const uint8* s = (const uint8*)src;

    if (d == s || n == 0) {
        return dest;
    }

    /* Words can only be used if dest and src share the same alignment, so
     * that aligning one aligns the other. */
    const size_t wsz = sizeof(uint64);
    int word_ok = (((uintptr_t)d ^ (uintptr_t)s) & (wsz - 1)) == 0;

    if ((uintptr_t)d < (uintptr_t)s) {
        /* dest is below src: a forward copy never overwrites a source byte
         * before it has been read. */
        if (word_ok) {
            /* Bytes up to the first word boundary. */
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
        /* Remaining tail bytes (or everything, if misaligned). */
        while (n > 0) {
            *d++ = *s++;
            n--;
        }
    } else {
        /* dest is above src: copy backward so the overlapping tail of src
         * is read before it is clobbered. Work from the end pointers. */
        d += n;
        s += n;
        if (word_ok) {
            /* Bytes down to the last word boundary. */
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
        /* Remaining head bytes (or everything, if misaligned). */
        while (n > 0) {
            *--d = *--s;
            n--;
        }
    }

    return dest;
}

int str_cmp(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8)*a - (int)(uint8)*b;
}
