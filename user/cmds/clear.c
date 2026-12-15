// clear: clear the screen and move the cursor to the top left.

#include "cmd_util.h"

int main(void) {
    out_puts("\x1b[2J\x1b[H");
    return 0;
}
