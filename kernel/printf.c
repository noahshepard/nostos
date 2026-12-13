#include "printf.h"

#include "drivers/uart.h"
#include "interrupts.h"

#define PRINT_BUF_SIZE 64

typedef struct {
    char buf[PRINT_BUF_SIZE + 1]; /* +1 for the NUL uart_send_string needs */
    uint32 len;
} sink_t;

static void sink_flush(sink_t* s) {
    if (s->len == 0) {
        return;
    }
    s->buf[s->len] = '\0';
    // uint64 flags = disable_interrupts();
    uart_send_string(s->buf);
    // restore_interrupts(flags);
    s->len = 0;
}

static void sink_putc(sink_t* s, char c) {
    if (c == '\0') {
        /* uart_send_string would stop at an embedded NUL, so send it raw. */
        sink_flush(s);
        // uint64 flags = disable_interrupts();
        uart_send_char(c);
        // restore_interrupts(flags);
        return;
    }
    s->buf[s->len++] = c;
    if (s->len == PRINT_BUF_SIZE) {
        sink_flush(s);
    }
}

static void sink_puts(sink_t* s, const char* str) {
    while (*str) {
        sink_putc(s, *str++);
    }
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

int vprintf(const char* restrict format, va_list args) {
    sink_t s;
    s.len = 0;

    if (!format) {
        return 1;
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
                char* str = va_arg(args, char*);
                sink_puts(&s, str ? str : "(null)");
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
                char n = format[1];
                if (n == 'd') {
                    print_l(&s, va_arg(args, int64));
                    format++;
                } else if (n == 'u') {
                    print_lu(&s, va_arg(args, uint64));
                    format++;
                } else if (n == 'x') {
                    print_lx(&s, va_arg(args, uint64));
                    format++;
                } else {
                    sink_puts(&s,
                              "\nprintf: unrecognized format specifier 'l'\n");
                    sink_flush(&s);
                    return 1;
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
                sink_puts(&s, "\nprintf: dangling '%'\n");
                sink_flush(&s);
                return 1;
            default:
                sink_puts(&s, "\nprintf: unrecognized format specifier '");
                sink_putc(&s, *format);
                sink_puts(&s, "'\n");
                sink_flush(&s);
                return 1;
        }
        format++;
    }

    sink_flush(&s);
    return 0;
}

int printf(const char* restrict format, ...) {
    va_list args;
    va_start(args, format);
    int ret = vprintf(format, args);
    va_end(args);
    return ret;
}
