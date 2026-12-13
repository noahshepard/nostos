// fsworker.c - one of fsstress's workers (Project 6, Quest 7). See
// fsstress.c. Exits with the number of problems it found.

#include "u_common.h"
#include "u_fs.h"
#include "u_syscalls.h"

#define ROUNDS 30  // how many files each worker creates, in turn
#define FILES 4    // how many of them it keeps at a time

static int pid;
static int problems;
static char data[8192];
static char back[8192];
static uint32 sizes[FILES];

static uint8 pattern(uint32 i, uint32 seed) {
  return (uint8)(i * 7 + i / 97 + seed);
}

static void problem(const char* what, const char* name, int err) {
  printf("fsworker %d: %s %s: %s\r\n", pid, what, name,
         err < 0 ? strerror(err) : "wrong");
  problems++;
}

// Append `s`, and then the number `n` (if n >= 0), to the string at `out`.
static void append(char* out, const char* s, int n) {
  while (*out != '\0') {
    out++;
  }
  while (*s != '\0') {
    *out++ = *s++;
  }
  if (n >= 0) {
    char digits[12];
    int k = 0;
    do {
      digits[k++] = (char)('0' + n % 10);
      n /= 10;
    } while (n > 0);
    while (k > 0) {
      *out++ = digits[--k];
    }
  }
  *out = '\0';
}

// "/stress/w<pid>_<k>"
static void file_name(char* out, int k) {
  out[0] = '\0';
  append(out, "/stress/w", pid);
  append(out, "_", k);
}

// Check that file k holds what we wrote, and remove it.
static void check_and_remove(int k) {
  char name[32];
  file_name(name, k);
  int fd = open(name, O_RDONLY);
  if (fd < 0) {
    problem("open", name, fd);
    return;
  }
  int64 n = read(fd, back, sizeof(back));
  close(fd);
  bool same = n == (int64)sizes[k];
  for (uint32 i = 0; same && i < sizes[k]; i++) {
    same = (uint8)back[i] == pattern(i, (uint32)(pid * 16 + k));
  }
  if (!same) {
    problem("read back", name, n < 0 ? (int)n : 0);
  }
  int err = unlink(name);
  if (err < 0) {
    problem("unlink", name, err);
  }
}

// Write file k: the first part with O_TRUNC, the rest with O_APPEND.
static void write_file(int k, uint32 size) {
  char name[32];
  file_name(name, k);
  for (uint32 i = 0; i < size; i++) {
    data[i] = (char)pattern(i, (uint32)(pid * 16 + k));
  }
  uint32 first = size / 3;
  int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC);
  if (fd < 0 || write(fd, data, first) != (int64)first) {
    problem("create and write", name, fd < 0 ? fd : 0);
  }
  if (fd >= 0) {
    close(fd);
  }
  fd = open(name, O_WRONLY | O_APPEND);
  if (fd < 0 ||
      write(fd, data + first, size - first) != (int64)(size - first)) {
    problem("append to", name, fd < 0 ? fd : 0);
  }
  if (fd >= 0) {
    close(fd);
  }
  sizes[k] = size;
}

int main(void) {
  pid = getpid();
  char dir[32] = "";
  append(dir, "/stress/d", pid);
  for (int r = 0; r < ROUNDS; r++) {
    int k = r % FILES;
    if (r >= FILES) {
      check_and_remove(k);
    }
    write_file(k, 1000 + (uint32)(r * 733 + pid * 211) % 7000);

    // A directory of our own, and one that every worker wants.
    int err = mkdir(dir);
    if (err < 0) {
      problem("mkdir", dir, err);
    } else if ((err = unlink(dir)) < 0) {
      problem("rmdir", dir, err);
    }
    err = mkdir("/stress/common");
    if (err < 0 && err != -EEXIST) {
      problem("mkdir", "/stress/common", err);
    }
    err = unlink("/stress/common");
    if (err < 0 && err != -ENOENT && err != -EBUSY) {
      problem("rmdir", "/stress/common", err);
    }
  }
  for (int k = 0; k < FILES && k < ROUNDS; k++) {
    check_and_remove(k);
  }
  return problems;
}
