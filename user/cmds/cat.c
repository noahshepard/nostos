// cat [file...]: print files, or standard input if none are named.

#include "cmd_util.h"

static int cat_fd(int in, const char* name) {
    struct stat st;
    if (fstat(in, &st) == 0 && st.type == T_DIR) {
        err_printf("cat: %s: %s\n", name, strerror(EISDIR));
        return -1;
    }

    char buf[512];
    int n;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        fd_write(STDOUT_FD, buf, n);
    }
    if (n < 0) {
        err_printf("cat: %s: read failed\n", name);
        return -1;
    }
    return 0;
}

int main(int argc, char* argv[]) {
    if (argc < 2) return cat_fd(STDIN_FD, "stdin") < 0 ? 1 : 0;

    int status = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            err_printf("cat: %s: %s\n", argv[i], strerror(fd));
            status = 1;
            continue;
        }
        if (cat_fd(fd, argv[i]) < 0) status = 1;
        close(fd);
    }
    return status;
}
