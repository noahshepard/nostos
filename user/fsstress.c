// fsstress.c - many processes, one file system (Project 6, Quest 7).
//
// Starts NPROCS copies of fsworker, which all create, write, append to,
// read back, and remove files in one shared directory, /stress, at the
// same time. Each checks that it reads back what it wrote, and exits with
// the number of problems it found. When the workers are done, so is
// /stress, which fsstress removes.
//
// While one worker waits for the SD card, another runs: so if your file
// system has state that two operations on different files share, and an
// operation reads it, blocks, and then writes it back, this is where it
// goes wrong. Your workers may well all pass, though: run `make fsck`
// afterwards, too.
//
// To stress harder, raise NPROCS here, and ROUNDS in fsworker.c, and
// rebuild. (Our programs have no command-line arguments.)

#include "u_common.h"
#include "u_fs.h"
#include "u_syscalls.h"

#define NPROCS 4

int main(void) {
  int err = mkdir("/stress");
  if (err < 0 && err != -EEXIST) {
    printf("fsstress: mkdir /stress: %s\r\n", strerror(err));
    return 1;
  }
  int pids[NPROCS];
  int failed = 0;
  for (int i = 0; i < NPROCS; i++) {
    pids[i] = spawn("fsworker", 0, 1);
    if (pids[i] < 0) {
      printf("fsstress: cannot start fsworker\r\n");
      failed++;
    }
  }
  for (int i = 0; i < NPROCS; i++) {
    if (pids[i] < 0) {
      continue;
    }
    int status = wait(pids[i]);
    if (status != 0) {
      printf("fsstress: worker %d found %d problems\r\n", pids[i], status);
      failed++;
    }
  }
  err = unlink("/stress");
  if (err < 0) {
    printf("fsstress: rmdir /stress: %s\r\n", strerror(err));
    failed++;
  }
  printf("fsstress: %s (%d processes)\r\n", failed ? "FAILED" : "PASSED",
         NPROCS);
  return failed;
}
