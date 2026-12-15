#include "u_common.h"

int main(int argc, char* argv[]) {
    printf("Hello from argstest!\r\nargc: %d, with args:\r\n", argc);
    while (argv[0] != nullptr) {
        printf("%s\r\n", argv[0]);
        argv = argv + 1;
    }
    return 42;
}
