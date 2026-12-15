// rm <path...>: remove files or empty directories.

#include "cmd_util.h"

int main(int argc, char* argv[]) {
    if (argc < 2) {
        err_puts("usage: rm <path...>\n");
        return 1;
    }

    int status = 0;
    for (int i = 1; i < argc; i++) {
        int ret = unlink(argv[i]);
        if (ret < 0) {
            err_printf("rm: %s: %s\n", argv[i], strerror(ret));
            status = 1;
        }
    }
    return status;
}
