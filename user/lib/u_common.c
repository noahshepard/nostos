#include "u_common.h"

#include "u_klib.h"
#include "u_string.h"
#include "u_syscalls.h"
#include "u_types.h"

#define PRINTF_BUF_SIZE 1024

void printf(const char* fmt, ...) {
    char buf[PRINTF_BUF_SIZE];

    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    // On error, vsnprintf leaves its message in buf; on truncation, len is
    // larger than what fit. Either way, print what's actually in buf.
    if (len < 0 || (size_t)len >= sizeof(buf)) {
        len = 0;
        while (buf[len] != '\0') {
            len++;
        }
    }

    int off = 0;
    while (off < len) {
        int n = write(1, buf + off, (size_t)(len - off));
        if (n <= 0) {
            break;
        }
        off += n;
    }
}

char getc() {
    char c;
    if (!read(0, &c, 1)) {
        return 0;
    }
    return c;
}

unsigned long hasc() {
    int ret = peek(0);
    if (ret < 0) {
        return 0;
    }
    return (unsigned long)ret;
}
