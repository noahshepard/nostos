// ls [path]: list a directory (default: the working directory).

#include "cmd_util.h"

int main(int argc, char* argv[]) {
    if (argc > 2) {
        err_puts("usage: ls [path]\n");
        return 1;
    }
    const char* path = argc == 2 ? argv[1] : ".";

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        err_printf("ls: %s: %s\n", path, strerror(fd));
        return 1;
    }

    struct stat st;
    int ret = fstat(fd, &st);
    if (ret < 0) {
        err_printf("ls: %s: %s\n", path, strerror(ret));
        close(fd);
        return 1;
    }

    if (st.type != T_DIR) {
        out_puts(path);
        out_puts("\n");
        close(fd);
        return 0;
    }

    struct dirent d;
    while ((ret = readdir(fd, &d)) > 0) {
        out_puts(d.name);
        out_puts(d.type == T_DIR ? "/\n" : "\n");
    }
    close(fd);

    if (ret < 0) {
        err_printf("ls: %s: %s\n", path, strerror(ret));
        return 1;
    }
    return 0;
}
