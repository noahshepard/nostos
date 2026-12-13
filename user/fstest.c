// fstest.c - test the file system calls (Project 6, Quest 6), on / (your
// file system) and /fat (FAT).
//
// Each run works in its own directory, named after its PID, and removes it
// at the end, so several can run at once (`fstest & fstest & fstest`). With
// anything on standard input (`fstest < /README`), it prints only the
// checks that fail.

#include "u_common.h"
#include "u_fs.h"
#include "u_sterm.h"
#include "u_syscalls.h"

static struct sterm out;
static int failures;
static int checks;
static bool quiet;  // only print failures

#define CHECK(cond, ...)                           \
  do {                                             \
    checks++;                                      \
    if (!(cond)) {                                 \
      failures++;                                  \
      sterm_printf(&out, "fstest %d: FAIL ", pid); \
      sterm_printf(&out, __VA_ARGS__);             \
      sterm_putc(&out, '\n');                      \
    } else if (!quiet) {                           \
      sterm_printf(&out, "fstest %d: ok   ", pid); \
      sterm_printf(&out, __VA_ARGS__);             \
      sterm_putc(&out, '\n');                      \
    }                                              \
  } while (0)

static int pid;
static char buf[4096];

// Our own string helpers, so as not to depend on your user/lib/u_string.
static uint64 str_len(const char* s) {
  uint64 n = 0;
  while (s[n] != '\0') {
    n++;
  }
  return n;
}

static bool str_eq(const char* a, const char* b) {
  while (*a != '\0' && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

static bool mem_eq(const char* a, const char* b, uint64 n) {
  for (uint64 i = 0; i < n; i++) {
    if (a[i] != b[i]) {
      return false;
    }
  }
  return true;
}

// "<root>/fst<pid>" ("/fst<pid>" for the root itself).
static void test_dir(char* out, const char* root, int n) {
  uint64 len = 0;
  if (root[1] != '\0') {
    for (; root[len] != '\0'; len++) {
      out[len] = root[len];
    }
  }
  const char* name = "/fst";
  for (int i = 0; name[i] != '\0'; i++) {
    out[len++] = name[i];
  }
  char digits[12];
  int k = 0;
  do {
    digits[k++] = (char)('0' + n % 10);
    n /= 10;
  } while (n > 0);
  while (k > 0) {
    out[len++] = digits[--k];
  }
  out[len] = '\0';
}

static uint8 pattern(uint64 i, uint8 seed) {
  return (uint8)(i * 13 + i / 509 + seed);
}

static int count_dir(const char* path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    return fd;
  }
  struct dirent d;
  int n = 0;
  while (readdir(fd, &d) == 1) {
    n++;
  }
  close(fd);
  return n;
}

static bool dir_has(const char* path, const char* name, uint32 type) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    return false;
  }
  struct dirent d;
  bool found = false;
  while (!found && readdir(fd, &d) == 1) {
    found =
        str_eq(d.name, name) && d.type == type && d.namelen == str_len(name);
  }
  close(fd);
  return found;
}

// Everything, in a fresh directory under `root`.
static void test_fs(const char* root, bool fat) {
  char dir[64];
  test_dir(dir, root, pid);
  sterm_printf(&out, "fstest %d: --- in %s ---\n", pid, dir);

  CHECK(mkdir(dir) == 0, "mkdir %s", dir);
  CHECK(mkdir(dir) == -EEXIST, "mkdir it again: EEXIST");
  CHECK(chdir(dir) == 0, "chdir into it");
  char cwd[PATH_MAX];
  CHECK(getcwd(cwd, sizeof(cwd)) == 0 && str_eq(cwd, dir), "getcwd is %s", dir);
  CHECK(getcwd(cwd, 2) == -ERANGE, "getcwd into a short buffer: ERANGE");

  // Create, write, read.
  int fd = open("a.txt", O_WRONLY | O_CREAT);
  CHECK(fd >= 0, "create a.txt (relative path)");
  CHECK(write(fd, "hello", 5) == 5, "write 5 bytes");
  CHECK(read(fd, buf, 5) == -1, "read a write-only file: -1");
  close(fd);
  fd = open("a.txt", O_RDONLY);
  CHECK(fd >= 0 && read(fd, buf, sizeof(buf)) == 5 && mem_eq(buf, "hello", 5),
        "read them back");
  CHECK(read(fd, buf, sizeof(buf)) == 0, "then end-of-file");
  CHECK(write(fd, "x", 1) == -1, "write a read-only file: -1");
  CHECK(peek(fd) == -1, "peek at end-of-file: -1");
  close(fd);

  // Append, then truncate.
  fd = open("a.txt", O_WRONLY | O_APPEND);
  CHECK(fd >= 0 && write(fd, " world", 6) == 6, "append 6 bytes");
  close(fd);
  struct stat st;
  CHECK(stat("a.txt", &st) == 0 && st.type == T_FILE && st.size == 11,
        "stat: a file of 11 bytes");
  fd = open("a.txt", O_RDWR | O_TRUNC);
  CHECK(fd >= 0 && fstat(fd, &st) == 0 && st.size == 0,
        "open with O_TRUNC: 0 bytes");

  // lseek: overwrite in the middle, read from the end, write past it.
  CHECK(write(fd, "0123456789", 10) == 10, "write 10 bytes");
  CHECK(lseek(fd, 3, SEEK_SET) == 3 && write(fd, "abc", 3) == 3,
        "lseek to 3 and overwrite");
  CHECK(lseek(fd, -4, SEEK_END) == 6 && read(fd, buf, 10) == 4 &&
            mem_eq(buf, "6789", 4),
        "lseek to 4 before the end and read");
  CHECK(lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, 10) == 10 &&
            mem_eq(buf, "012abc6789", 10),
        "read it all: 012abc6789");
  CHECK(lseek(fd, 100, SEEK_SET) == 100 && write(fd, "!", 1) == 1 &&
            fstat(fd, &st) == 0 && st.size == 101,
        "write past the end: 101 bytes");
  bool zeros = lseek(fd, 10, SEEK_SET) == 10 && read(fd, buf, 91) == 91;
  for (int i = 0; zeros && i < 90; i++) {
    zeros = buf[i] == 0;
  }
  CHECK(zeros && buf[90] == '!', "the gap reads as zeros");
  CHECK(lseek(fd, -1, SEEK_SET) == -EINVAL, "lseek before the start: EINVAL");
  CHECK(lseek(fd, 0, 7) == -EINVAL, "lseek with a bad whence: EINVAL");
  CHECK(unlink("a.txt") == -EBUSY, "remove an open file: EBUSY");
  close(fd);

  // Two descriptors for the same file see each other's writes.
  int w = open("b.txt", O_WRONLY | O_CREAT);
  int r = open("b.txt", O_RDONLY);
  CHECK(w >= 0 && r >= 0 && write(w, "shared", 6) == 6 &&
            read(r, buf, 10) == 6 && mem_eq(buf, "shared", 6),
        "two descriptors, one file");
  close(w);
  close(r);

  // A bigger file, in 4 KiB writes and reads.
  uint64 big = 300 * 1024;
  fd = open("big", O_WRONLY | O_CREAT | O_TRUNC);
  bool ok = fd >= 0;
  for (uint64 off = 0; ok && off < big; off += sizeof(buf)) {
    for (uint64 i = 0; i < sizeof(buf); i++) {
      buf[i] = (char)pattern(off + i, 5);
    }
    ok = write(fd, buf, sizeof(buf)) == sizeof(buf);
  }
  close(fd);
  CHECK(ok, "write 300 KiB");
  fd = open("big", O_RDONLY);
  ok = fd >= 0;
  for (uint64 off = 0; ok && off < big; off += sizeof(buf)) {
    ok = read(fd, buf, sizeof(buf)) == sizeof(buf);
    for (uint64 i = 0; ok && i < sizeof(buf); i++) {
      ok = (uint8)buf[i] == pattern(off + i, 5);
    }
  }
  CHECK(ok && read(fd, buf, 1) == 0, "read it back");
  close(fd);

  // Directories.
  CHECK(dir_has(".", "a.txt", T_FILE) && dir_has(".", "big", T_FILE),
        "readdir finds the files");
  CHECK(count_dir(".") == 3, "readdir: 3 entries, without . and ..");
  CHECK(mkdir("sub") == 0 && dir_has(".", "sub", T_DIR), "mkdir sub");
  CHECK(stat("sub", &st) == 0 && st.type == T_DIR, "stat: a directory");
  fd = open("sub/c.txt", O_WRONLY | O_CREAT);
  CHECK(fd >= 0, "create sub/c.txt");
  close(fd);
  CHECK(chdir("sub") == 0 && stat("../a.txt", &st) == 0 &&
            stat("./c.txt", &st) == 0,
        "chdir sub; ../a.txt and ./c.txt");
  CHECK(chdir("..") == 0 && getcwd(cwd, sizeof(cwd)) == 0 && str_eq(cwd, dir),
        "chdir ..");
  CHECK(unlink("sub") == -ENOTEMPTY, "remove a full directory: ENOTEMPTY");
  fd = open("sub", O_RDONLY);
  struct dirent d;
  CHECK(fd >= 0 && readdir(fd, &d) == 1 && readdir(fd, &d) == 0 &&
            lseek(fd, 0, SEEK_SET) == 0 && readdir(fd, &d) == 1 &&
            str_eq(d.name, "c.txt"),
        "readdir to the end, rewind, again");
  CHECK(read(fd, buf, 1) == -EISDIR, "read a directory: EISDIR");
  close(fd);
  CHECK(open("sub", O_WRONLY) == -EISDIR, "open a directory to write: EISDIR");
  CHECK(open("a.txt/x", O_RDONLY) == -ENOTDIR, "a.txt/x: ENOTDIR");
  CHECK(open("nothing", O_RDONLY) == -ENOENT, "open nothing: ENOENT");
  CHECK(chdir("a.txt") == -ENOTDIR, "chdir to a file: ENOTDIR");
  int p[2];
  if (pipe(p) == 0) {  // (CS 1670 kernels may have no pipes)
    CHECK(readdir(p[0], &d) == -ENOTDIR && lseek(p[0], 0, SEEK_SET) == -ESPIPE,
          "readdir a pipe: ENOTDIR; lseek it: ESPIPE");
    close(p[0]);
    close(p[1]);
  }

  // Bad pointers.
  CHECK(open((const char*)0x10, O_RDONLY) == -EFAULT, "open(NULL-ish): EFAULT");
  CHECK(stat("a.txt", (struct stat*)0x800000000000) == -EFAULT,
        "stat into the kernel: EFAULT");

  // Running out of descriptors.
  int fds[32];
  int n = 0;
  while (n < 32 && (fds[n] = open("a.txt", O_RDONLY)) >= 0) {
    n++;
  }
  CHECK(n < 32 && fds[n] == -EMFILE, "open until EMFILE (%d opened)", n);
  for (int i = 0; i < n; i++) {
    close(fds[i]);
  }

  if (fat) {
    CHECK(open("Mixed.txt", O_WRONLY | O_CREAT) == -EINVAL,
          "FAT: a mixed-case name: EINVAL");
    CHECK(stat("A.TXT", &st) == 0, "FAT: names are case-insensitive");
  } else {
    CHECK(stat("A.TXT", &st) == -ENOENT,
          "your file system: names are case-sensitive");
  }

  // Clean up.
  CHECK(unlink("sub/c.txt") == 0 && unlink("sub") == 0, "rm sub/c.txt, sub");
  CHECK(unlink("a.txt") == 0 && unlink("b.txt") == 0 && unlink("big") == 0,
        "rm a.txt, b.txt, big");
  CHECK(count_dir(".") == 0, "the directory is empty");
  CHECK(chdir("/") == 0 && unlink(dir) == 0, "rmdir %s", dir);
  CHECK(stat(dir, &st) == -ENOENT, "it is gone");
}

int main(void) {
  sterm_init(&out);
  pid = getpid();
  // With anything on standard input (`fstest < file`), say only what fails.
  quiet = peek(0) > 0;
  test_fs("/", false);
  test_fs("/fat", true);
  sterm_printf(&out, "fstest %d: %s: %d of %d checks failed\n", pid,
               failures ? "FAILED" : "PASSED", failures, checks);
  return failures == 0 ? 0 : 1;
}
