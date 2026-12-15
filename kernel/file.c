#include "file.h"

#include "fs/path.h"
#include "fs/vfs.h"
#include "proc.h"
#include "sleeplock.h"
#include "uaccess.h"

file_t console_file =
    (file_t){.type = F_CONSOLE, .ref_count = 0, .flags = O_RDWR};

#define N_OPEN_FILES 128

file_t disk_files[N_OPEN_FILES] = {
    [0 ...(N_OPEN_FILES - 1)] = {.type = F_FREE,
                                 .ref_count = 0,
                                 .offset = 0,
                                 .v = nullptr,
                                 .flags = 0,
                                 .lock = {.name = "file", .locked = false}}};

file_t* alloc_file() {
    for (size_t i = 0; i < N_OPEN_FILES; i++) {
        if (disk_files[i].ref_count == 0) {
            disk_files[i].ref_count = 1;
            return disk_files + i;
        }
    }
    return nullptr;
}

void free_file(file_t* f) {
    if (f >= (disk_files + N_OPEN_FILES) || f < disk_files) return;

    f->ref_count = (f->ref_count) ? f->ref_count - 1 : 0;
}

static int copy_path_from_user(char* kpath, const char* upath) {
    if (copy_string_from_user(kpath, upath, PATH_MAX) >= 0) return 0;
    return user_range_ok(upath, PATH_MAX) ? -ENAMETOOLONG : -EFAULT;
}

int64 file_open(const char* upath, int flags) {
    char path[PATH_MAX];
    int ret = copy_path_from_user(path, upath);
    if (ret != 0) return ret;

    struct vnode* v;
    ret = (flags & O_CREAT)
              ? path_create(current_proc->wd, path, V_FILE, &v, nullptr)
              : path_lookup(current_proc->wd, path, &v);
    if (ret != 0) {
        return ret;
    }

    file_type_e type;
    switch (v->type) {
        case V_FILE:
            type = F_FILE;
            break;
        case V_DIR:
            if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) {
                vfs_put(v);
                return -EISDIR;
            }
            type = F_DIR;
            break;
        default:
            vfs_put(v);
            return -EINVAL;
    }

    file_t* f = alloc_file();
    if (!f) {
        vfs_put(v);
        return -ENFILE;
    }

    int fd = alloc_fd(current_proc, f);
    if (fd < 0) {
        free_file(f);
        vfs_put(v);
        return fd;
    }

    if (type == F_FILE && (flags & O_TRUNC)) {
        ret = vfs_truncate(v);
        if (ret != 0) {
            current_proc->fds[fd] = nullptr;
            free_file(f);
            vfs_put(v);
            return ret;
        }
    }

    f->type = type;
    f->flags = flags;
    f->v = v;  // f now owns the reference from the lookup
    sleeplock_acquire(&v->lock);
    f->offset = (type == F_FILE && (flags & O_APPEND)) ? v->size : 0;
    sleeplock_release(&v->lock);
    return fd;
}

int file_close(file_t* f) {
    if (!f) return -1;

    if (f->ref_count > 1) {
        f->ref_count--;
        return 0;
    }

    vfs_put(f->v);
    memset(f, 0, sizeof(file_t));

    return 0;
}

#define FILE_RW_CHUNK 128

int64 file_read(file_t* f, uint8* ubuf, size_t n) {
    if (!f || f->type == F_DIR) return f ? -EISDIR : -EBADF;
    if (f->type != F_FILE) return -EBADF;
    if (!file_readable(f)) return -1;
    if (n == 0) return 0;
    if (!user_writable_range_ok(ubuf, n)) return -EFAULT;

    sleeplock_acquire(&f->lock);

    uint8 kbuf[FILE_RW_CHUNK];
    size_t done = 0;

    while (done < n) {
        size_t want = n - done;
        if (want > FILE_RW_CHUNK) want = FILE_RW_CHUNK;

        int64 r = vfs_read(f->v, f->offset, kbuf, want);
        if (r < 0) {
            sleeplock_release(&f->lock);
            return done ? (int64)done : r;
        }
        if (r == 0) break;

        if (!copy_to_user(ubuf + done, kbuf, (size_t)r)) {
            sleeplock_release(&f->lock);
            return done ? (int64)done : -EFAULT;
        }

        done += (size_t)r;
        f->offset += (uint64)r;
        if ((size_t)r < want) break;
    }
    sleeplock_release(&f->lock);
    return (int64)done;
}

int64 file_write(file_t* f, const uint8* ubuf, size_t n) {
    if (!f || f->type == F_DIR) return f ? -EISDIR : -EBADF;
    if (f->type != F_FILE) return -EBADF;
    if (!file_writable(f)) return -1;
    if (n == 0) return 0;
    if (!user_range_ok(ubuf, n)) return -EFAULT;

    sleeplock_acquire(&f->lock);

    uint8 kbuf[FILE_RW_CHUNK];
    size_t done = 0;

    while (done < n) {
        size_t want = n - done;
        if (want > FILE_RW_CHUNK) want = FILE_RW_CHUNK;

        if (!copy_from_user(kbuf, ubuf + done, want)) {
            sleeplock_release(&f->lock);
            return done ? (int64)done : -EFAULT;
        }

        if (f->flags & O_APPEND) f->offset = f->v->size;

        int64 r = vfs_write(f->v, f->offset, kbuf, want);
        if (r < 0) {
            sleeplock_release(&f->lock);
            return done ? (int64)done : r;
        }
        done += (size_t)r;
        f->offset += (uint64)r;
        if ((size_t)r < want) break;
    }
    sleeplock_release(&f->lock);
    return (int64)done;
}

int64 file_lseek(file_t* f, int64 off, int whence) {
    if (!f) return -EBADF;

    sleeplock_acquire(&f->lock);
    int64 base;
    switch (whence) {
        case SEEK_SET:
            base = 0;
            break;
        case SEEK_CUR:
            base = (int64)f->offset;
            break;
        case SEEK_END:
            base = (int64)f->v->size;
            break;
        default:
            sleeplock_release(&f->lock);
            return -EINVAL;
    }

    int64 new_off = base + off;
    if (new_off < 0) {
        sleeplock_release(&f->lock);
        return -EINVAL;
    }
    f->offset = (uint64)new_off;

    sleeplock_release(&f->lock);
    return new_off;
}

static void stat_from_vnode(struct vnode* v, struct stat* st) {
    struct vfs_stat vs;
    vfs_stat(v, &vs);
    st->type = vs.type;
    st->nlink = vs.nlink;
    st->size = vs.size;
    st->ino = vs.ino;
}

int file_stat(const char* upath, struct stat* ust) {
    if (!user_writable_range_ok(ust, sizeof(struct stat))) return -EFAULT;

    char path[PATH_MAX];
    int ret = copy_path_from_user(path, upath);
    if (ret != 0) return ret;

    struct vnode* v;
    ret = path_lookup(current_proc->wd, path, &v);
    if (ret != 0) return ret;

    struct stat st;
    stat_from_vnode(v, &st);
    vfs_put(v);

    return copy_to_user(ust, &st, sizeof(st)) ? 0 : -EFAULT;
}

int file_fstat(file_t* f, struct stat* ust) {
    if (!f) return -EBADF;
    if (f->type != F_FILE && f->type != F_DIR) return -EBADF;
    if (!user_writable_range_ok(ust, sizeof(struct stat))) return -EFAULT;

    struct stat st;
    stat_from_vnode(f->v, &st);

    return copy_to_user(ust, &st, sizeof(st)) ? 0 : -EFAULT;
}

int file_readdir(file_t* f, struct dirent* ud) {
    if (!f) return -EBADF;
    if (f->type != F_DIR) return -ENOTDIR;
    if (!file_readable(f)) return -EBADF;
    if (!user_writable_range_ok(ud, sizeof(struct dirent))) return -EFAULT;

    struct vfs_dirent vd;
    uint64 cookie = f->offset;
    int r = vfs_readdir(f->v, &cookie, &vd);
    if (r <= 0) return r;

    struct dirent d = {0};
    d.ino = vd.ino;
    d.type = vd.type;
    d.namelen = vd.namelen;
    memmove(d.name, vd.name, sizeof(d.name));
    d.name[NAME_MAX] = '\0';

    if (!copy_to_user(ud, &d, sizeof(d))) return -EFAULT;
    f->offset = cookie;
    return 1;
}

int file_mkdir(const char* upath) {
    char path[PATH_MAX];
    int ret = copy_path_from_user(path, upath);
    if (ret != 0) return ret;

    struct vnode* dir;
    char name[NAME_MAX + 1];
    ret = path_parent(current_proc->wd, path, &dir, name);
    if (ret != 0) return ret;

    ret = vfs_create(dir, name, V_DIR, nullptr);
    vfs_put(dir);
    return ret;
}

int file_unlink(const char* upath) {
    char path[PATH_MAX];
    int ret = copy_path_from_user(path, upath);
    if (ret != 0) return ret;

    struct vnode* dir;
    char name[NAME_MAX + 1];
    ret = path_parent(current_proc->wd, path, &dir, name);
    if (ret != 0) return ret;

    ret = vfs_unlink(dir, name);
    vfs_put(dir);
    return ret;
}

int file_chdir(const char* upath) {
    char path[PATH_MAX];
    int ret = copy_path_from_user(path, upath);
    if (ret != 0) return ret;

    struct vnode* dir;
    ret = path_lookup(current_proc->wd, path, &dir);
    if (ret != 0) return ret;

    if (dir->type != V_DIR) {
        vfs_put(dir);
        return -ENOTDIR;
    }

    vfs_put(current_proc->wd);

    current_proc->wd = dir;
    return 0;
}

int file_getcwd(char* ubuf, uint64 size) {
    uint64 ksize = (size > 1024) ? 1024 : size;
    char kbuf[(size > 1024) ? 1024 : size];
    int ret = path_of(current_proc->wd, kbuf, ksize);
    if (ret != 0) return ret;

    if (!copy_to_user(ubuf, kbuf, ksize)) {
        return -EFAULT;
    }
    return 0;
}
