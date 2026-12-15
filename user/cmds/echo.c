// echo [text...]: print the arguments, separated by spaces.

#include "cmd_util.h"

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; i++) {
        if (i > 1) out_puts(" ");
        out_puts(argv[i]);
    }
    out_puts("\n");
    return 0;
}
