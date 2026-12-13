// fstrace.c - make the kernel read part of a file, so that you can follow
// the read with GDB (Project 6, Quest 1). The kernel does the reading, and
// prints what it read, in fs_trace() (kernel/fs/fs_selftest.c).

#include "u_common.h"
#include "u_fs.h"
#include "u_syscalls.h"

int main(void) {
  int err = fs_trace();
  if (err < 0) {
    printf("fstrace: %s\r\n", strerror(err));
    return 1;
  }
  return 0;
}
