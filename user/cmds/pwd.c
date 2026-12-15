// pwd: print the working directory (inherited from the shell across fork).

#include "cmd_util.h"

int main(int argc, char* argv[]) {
    (void)argv;
    if (argc > 1) {
        err_puts("usage: pwd\n");
        return 1;
    }

    char cwd[PATH_MAX];
    int ret = getcwd(cwd, sizeof(cwd));
    if (ret < 0) {
        err_printf("pwd: %s\n", strerror(ret));
        return 1;
    }
    out_puts(cwd);
    out_puts("\n");
    return 0;
}
