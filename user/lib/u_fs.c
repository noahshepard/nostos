#include "u_fs.h"

const char* strerror(int err) {
  switch (err < 0 ? -err : err) {
    case 0:
      return "no error";
    case EPERM:
      return "not allowed";
    case ENOENT:
      return "no such file or directory";
    case EIO:
      return "I/O error";
    case EBADF:
      return "bad file descriptor";
    case ENOMEM:
      return "out of memory";
    case EFAULT:
      return "bad address";
    case EBUSY:
      return "busy (open, or a mount point)";
    case EEXIST:
      return "already exists";
    case ENOTDIR:
      return "not a directory";
    case EISDIR:
      return "is a directory";
    case EINVAL:
      return "invalid argument";
    case ENFILE:
      return "too many open files in the system";
    case EMFILE:
      return "too many open files";
    case EFBIG:
      return "file too big";
    case ENOSPC:
      return "no space left";
    case ESPIPE:
      return "cannot seek";
    case EROFS:
      return "read-only file system";
    case ERANGE:
      return "buffer too small";
    case ENAMETOOLONG:
      return "name too long";
    case ENOSYS:
      return "not implemented";
    case ENOTEMPTY:
      return "directory not empty";
    default:
      return "unknown error";
  }
}

// ---------------------------------------------------------------------------
// Fallbacks for system calls that your kernel does not have yet (see
// u_fs.h). They are *weak*: once the build generates a real system call by
// the same name (because kernel/syscall.h defines its SYS_ number), the
// linker uses that one instead.
// ---------------------------------------------------------------------------

#define FALLBACK __attribute__((weak))

FALLBACK int open(const char* path, int flags) {
  (void)path;
  (void)flags;
  return -ENOSYS;
}

FALLBACK int64 lseek(int fd, int64 offset, int whence) {
  (void)fd;
  (void)offset;
  (void)whence;
  return -ENOSYS;
}

FALLBACK int stat(const char* path, struct stat* st) {
  (void)path;
  (void)st;
  return -ENOSYS;
}

FALLBACK int fstat(int fd, struct stat* st) {
  (void)fd;
  (void)st;
  return -ENOSYS;
}

FALLBACK int readdir(int fd, struct dirent* d) {
  (void)fd;
  (void)d;
  return -ENOSYS;
}

FALLBACK int mkdir(const char* path) {
  (void)path;
  return -ENOSYS;
}

FALLBACK int unlink(const char* path) {
  (void)path;
  return -ENOSYS;
}

FALLBACK int chdir(const char* path) {
  (void)path;
  return -ENOSYS;
}

FALLBACK int getcwd(char* buf, uint64 size) {
  (void)buf;
  (void)size;
  return -ENOSYS;
}

FALLBACK int fs_trace(void) {
  return -ENOSYS;
}

FALLBACK int close(int fd) {
  (void)fd;
  return -1;
}

FALLBACK int pipe(int fds[2]) {
  (void)fds;
  return -1;
}
