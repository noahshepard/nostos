#include "lib/u_common.h"

int main(void) {
    for (;;) {
        char c = getc();
        printf("keytest got: %c\r\n", c);
    }
}
