// free: how many kalloc pages are free.

#include "cmd_util.h"

#define PAGE_KB 4  // kalloc pages are 4 KiB

int main(void) {
    uint64 total = 0;
    long nfree = freepages(&total);
    if (nfree < 0) {
        err_printf("free: freepages failed\n");
        return 1;
    }

    unsigned long used = total - (unsigned long)nfree;
    out_printf("pages: %lu free, %lu used, %lu total\n", (unsigned long)nfree,
               used, (unsigned long)total);
    out_printf("KiB:   %lu free, %lu used, %lu total\n",
               (unsigned long)nfree * PAGE_KB, used * PAGE_KB,
               (unsigned long)total * PAGE_KB);
    return 0;
}
