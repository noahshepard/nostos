#ifndef FILE_H
#define FILE_H

#include "sleeplock.h"
#include "utils.h"

typedef enum file_type {
    F_FREE = 0,
    F_FILE,
    F_DIR,
    F_CONSOLE,
    F_PIPE
} file_type_e;

// Access modes for file_t.flags: the same values as open()'s flags in
#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR 0x002
#define O_CREAT 0x040   // create the file if it does not exist
#define O_TRUNC 0x200   // make the file empty
#define O_APPEND 0x400  // every write goes to the end of the file

#define O_ACCMODE 0x003  // mask for the access mode

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define PATH_MAX 256
#define NAME_MAX 255

#define T_FILE 1
#define T_DIR 2
#define T_OTHER 3

struct stat {
    uint32 type;
    uint32 nlink;
    uint64 size;
    uint64 ino;
};

struct dirent {
    uint64 ino;
    uint32 type;
    uint32 namelen;
    char name[NAME_MAX + 1];
};

typedef struct file {
    file_type_e type;
    size_t ref_count;
    uint32 flags;
    struct vnode* v;        // F_FILE / F_DIR only
    uint64 offset;          // F_FILE : bytes / F_DIR : readdir cookie
    struct sleeplock lock;  // lock for offset
} file_t;

static inline bool file_readable(const file_t* f) {
    uint32 m = f->flags & O_ACCMODE;
    return m == O_RDONLY || m == O_RDWR;
}

static inline bool file_writable(const file_t* f) {
    uint32 m = f->flags & O_ACCMODE;
    return m == O_WRONLY || m == O_RDWR;
}

extern file_t console_file;

// Regular files and directories (F_FILE / F_DIR). Each returns a negated
// errno from fs/vfs.h on failure.
int64 file_open(const char* path, int flags);  // returns the new fd
int file_close(file_t* f);
int64 file_read(file_t* f, uint8* ubuf, size_t n);
int64 file_write(file_t* f, const uint8* ubuf, size_t n);
int64 file_lseek(file_t* f, int64 off, int whence);  // returns the new offset
int file_stat(const char* upath, struct stat* ust);
int file_fstat(file_t* f, struct stat* ust);
int file_readdir(file_t* f, struct dirent* ud);  // 1: entry, 0: end
int file_mkdir(const char* upath);
int file_unlink(const char* upath);
int file_chdir(const char* upath);
int file_getcwd(char* ubuf, uint64 size);

#endif  // FILE_H
