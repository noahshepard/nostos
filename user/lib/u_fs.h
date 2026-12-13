#ifndef __LIB_U_FS_H
#define __LIB_U_FS_H

#include "u_types.h"

// Files and directories (Project 6): the system calls of Appendix B of the
// handout, with their constants, structures, and error codes. They are
// part of the system call ABI, so they must match the kernel's
// (kernel/fs/vfs.h, and your kernel/file.h).
//
// Every call below also has a fallback in u_fs.c that returns -ENOSYS
// ("not implemented"; -1 for close() and pipe()), so that programs that use
// them build before your kernel has them. Once you define a call's SYS_
// number in kernel/syscall.h, the build generates the real system call
// (in user/syscalls.S), which replaces the fallback.

// open()'s flags: one of the first three, ORed with any of the others.
#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR 0x002
#define O_CREAT 0x040   // create the file if it does not exist
#define O_TRUNC 0x200   // make it empty
#define O_APPEND 0x400  // every write goes to the end of the file

// lseek()'s `whence`.
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

// The longest path, including its NUL, and the longest name in it.
#define PATH_MAX 256
#define NAME_MAX 255

// What kind of thing a file is (struct stat's and struct dirent's type).
#define T_FILE 1
#define T_DIR 2
#define T_OTHER 3  // the console, a pipe, a symbolic link, ...

struct stat {
    uint32 type;   // T_*
    uint32 nlink;  // how many directory entries name it
    uint64 size;   // in bytes
    uint64 ino;    // its number on its file system
};

struct dirent {
    uint64 ino;   // the number of the file that the entry names
    uint32 type;  // T_*
    uint32 namelen;
    char name[NAME_MAX + 1];  // NUL-terminated
};

// What the file system calls return when they fail, negated: -ENOENT, ...
#define EPERM 1
#define ENOENT 2
#define EIO 5
#define EBADF 9
#define ENOMEM 12
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define ENFILE 23
#define EMFILE 24
#define EFBIG 27
#define ENOSPC 28
#define ESPIPE 29
#define EROFS 30
#define ERANGE 34
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOTEMPTY 39

// A description of error `err` (positive or negative), for messages.
const char* strerror(int err);

// ---------------------------------------------------------------------------
// The system calls (see Appendix B). Paths that do not start with '/' are
// relative to our working directory. Except for close() and pipe(), these
// return a negative error code, -ENOENT and so on, when they fail.
// ---------------------------------------------------------------------------
struct stat;
struct dirent;

// Open the file or directory at `path` (flags: O_RDONLY, O_WRONLY or O_RDWR,
// with any of O_CREAT, O_TRUNC, O_APPEND), and return a new descriptor for
// it, the lowest free one. read() and write() on it start at offset 0 and
// move the offset. Directories can only be opened O_RDONLY, and read with
// readdir().
int open(const char* path, int flags);

// Move fd's offset to `offset` from the start (SEEK_SET), the current
// offset (SEEK_CUR) or the end of the file (SEEK_END), and return the new
// offset. Writing past the end of a file fills the gap with zeros.
int64 lseek(int fd, int64 offset, int whence);

// What the file at `path` (or open as `fd`) is: its type, size, ...
int stat(const char* path, struct stat* st);
int fstat(int fd, struct stat* st);

// The next entry of the directory open as `fd`: returns 1 and fills in *d,
// or 0 at the end. Never returns "." or "..".
int readdir(int fd, struct dirent* d);

// Create a directory.
int mkdir(const char* path);

// Remove a file, or an empty directory. Not one that is in use, though.
int unlink(const char* path);

// Change our working directory, which our children start out with, too.
int chdir(const char* path);

// Our working directory, in buf (of `size` bytes).
int getcwd(char* buf, uint64 size);

// A debugging aid (Quest 1): the kernel reads 100 bytes of /fat's
// readme.txt, and prints them, and what the SD card did for the read.
int fs_trace(void);

// From Project 4 (Quest 5, for CS 1690/2670), declared here, too, for the
// programs that use them. Each returns -1 when it fails.
int close(int fd);
int pipe(int fds[2]);

#endif  // __LIB_U_FS_H
