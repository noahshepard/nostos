// appendw.c - one of appendtest's writers (Project 6, Quest 7). Writes
// LINES lines of LINE_LEN bytes to its standard output, one write() each.

#include "u_common.h"
#include "u_fs.h"
#include "u_syscalls.h"

#define LINES 50  // must match appendtest.c

static void put3(char* p, int n) {
  p[0] = (char)('0' + n / 100 % 10);
  p[1] = (char)('0' + n / 10 % 10);
  p[2] = (char)('0' + n % 10);
}

int main(void) {
  char line[] = "pid 000 line 000\n";
  put3(line + 4, getpid());
  for (int i = 0; i < LINES; i++) {
    put3(line + 13, i);
    if (write(1, line, sizeof(line) - 1) != (int64)sizeof(line) - 1) {
      return 1;
    }
  }
  return 0;
}
