// uptime: time since boot.

#include "cmd_util.h"

int main(void) {
    unsigned long ms = ticks();
    unsigned long s = ms / 1000;
    unsigned long m = s / 60;
    unsigned long h = m / 60;

    out_printf("up %luh %lum %lus (%lu ms)\n", h, m % 60, s % 60, ms);
    return 0;
}
