#include "fs/vfs.h"

#include "printf.h"
#include "scheduling.h"
#include "utils.h"

#define NMOUNT 4
#define NVNODE 64  // vnodes in use (open files, working directories) or cached

static struct mount mounts[NMOUNT];
static struct vnode vnodes[NVNODE];
static uint64 vnode_clock;  // for least-recently-used replacement

// ---------------------------------------------------------------------------
// Concurrency
//
// The VFS has no lock of its own. Each function below locks the vnode it
// works on while it calls the file system, so that two operations on one
// file or directory never overlap, even when one of them blocks in the
// middle (waiting for the SD card) and another process runs.
//
// No function ever holds two vnode locks at once, and file systems never
// call back into the VFS, so locks are always taken in the same order --
// a vnode's lock, then whatever locks the file system has -- and there
// can be no deadlock.
//
// Everything else here (the vnode table, the mount table, reference
// counts) changes only between blocking points: the kernel runs on one
// core, with interrupts masked, so nothing else runs until we block or
// return to user mode.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Small string helpers (our own, so as not to depend on the kernel's).
// ---------------------------------------------------------------------------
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

static bool is_dot_or_dotdot(const char* name) {
    return str_eq(name, ".") || str_eq(name, "..");
}

// Is `name` something that a directory entry can be called? Returns 0, or
// the error that vfs_create() and vfs_unlink() report for it.
static int check_name(const char* name) {
    if (name[0] == '\0' || is_dot_or_dotdot(name)) {
        return -EINVAL;
    }
    for (const char* c = name; *c != '\0'; c++) {
        if (*c == '/') {
            return -EINVAL;
        }
    }
    return str_len(name) > VFS_NAME_MAX ? -ENAMETOOLONG : 0;
}

// ---------------------------------------------------------------------------
// Vnodes
// ---------------------------------------------------------------------------

// Give up a reference to a vnode whose read_vnode() failed. The last one
// to let go frees the slot.
static void put_failed(struct vnode* v) {
    v->refs--;
    if (v->refs == 0) {
        v->mnt = nullptr;
    }
}

// The vnode for file `ino` of `m`, with a new reference: the cached one if
// there is one, else a fresh one that the file system fills in.
//
// Filling one in can block (read_vnode() reads the disk). Anybody who
// wants the same file meanwhile finds the vnode, and waits until it is
// filled in, so that nobody ever sees a half-loaded vnode, and there is
// never more than one vnode per file.
//
// We also wait while vfs_unlink() removes the vnode's file: the file system
// may already have freed the file's inode number and blocked, and `ino` may
// now be the number of a new file, which must not get the old file's vnode.
// Once the unlink is over, we look again: if it worked, the old vnode is
// gone; if it failed, the vnode is still the file's.
static int vget(struct mount* m, uint64 ino, struct vnode** out) {
    struct vnode* victim;
again:
    victim = nullptr;
    for (int i = 0; i < NVNODE; i++) {
        struct vnode* v = &vnodes[i];
        if (v->mnt == m && v->ino == ino && v->load_error == 0) {
            if (v->dying) {
                block(v);
                goto again;
            }
            v->refs++;
            while (v->loading) {
                block(v);
            }
            if (v->load_error != 0) {
                int err = v->load_error;
                put_failed(v);
                return err;
            }
            *out = v;
            return 0;
        }
        // Reuse an unused slot if there is one, otherwise the least recently
        // used vnode that nobody holds. Nothing is lost: file systems write
        // every change through to the disk at once.
        if (v->refs == 0 &&
            (victim == nullptr || v->mnt == nullptr ||
             (victim->mnt != nullptr && v->last_use < victim->last_use))) {
            victim = v;
        }
    }
    if (victim == nullptr) {
        return -ENOMEM;
    }
    memset(victim, 0, sizeof(*victim));
    victim->mnt = m;
    victim->ino = ino;
    victim->refs = 1;
    victim->loading = true;
    sleeplock_init(&victim->lock, "vnode");
    int err = m->ops->read_vnode(victim);
    victim->loading = false;
    wakeup(victim);
    if (err < 0) {
        victim->load_error = err;
        put_failed(victim);
        return err;
    }
    *out = victim;
    return 0;
}

// Forget v altogether: its file has been removed. We hold the only
// reference.
static void vforget(struct vnode* v) {
    v->refs = 0;
    v->mnt = nullptr;
}

void vfs_ref(struct vnode* v) {
    v->refs++;
}

void vfs_put(struct vnode* v) {
    if (v->refs == 0) {
        panic("vfs_put: vnode %d has no references", (int)v->ino);
    }
    if (--v->refs == 0) {
        v->last_use = ++vnode_clock;
    }
}

// ---------------------------------------------------------------------------
// Mounts
// ---------------------------------------------------------------------------

int vfs_mount_fs(const struct fs_ops* ops, struct blkdev* dev,
                 struct mount** out) {
    if (ops->mount == nullptr) {
        return -ENOSYS;
    }
    struct mount* m = nullptr;
    for (int i = 0; i < NMOUNT && m == nullptr; i++) {
        if (!mounts[i].used) {
            m = &mounts[i];
        }
    }
    if (m == nullptr) {
        return -ENOMEM;
    }
    memset(m, 0, sizeof(*m));
    m->ops = ops;
    m->dev = dev;
    int err = ops->mount(m);
    if (err != 0) {
        return err;
    }
    m->used = true;
    *out = m;
    return 0;
}

int vfs_root(struct mount* m, struct vnode** out) {
    return vget(m, m->root_ino, out);
}

// ---------------------------------------------------------------------------
// Names in directories
// ---------------------------------------------------------------------------

int vfs_dirlookup(struct vnode* dir, const char* name, struct vnode** out) {
    if (dir->type != V_DIR) {
        return -ENOTDIR;
    }
    if (name[0] == '\0') {
        return -ENOENT;
    }
    // The directory stays locked until we have the vnode, so that nobody can
    // remove the entry (and free, or even reuse, its file) in between.
    sleeplock_acquire(&dir->lock);
    uint64 ino;
    int err = dir->mnt->ops->lookup(dir, name, &ino);
    if (err == 0) {
        err = vget(dir->mnt, ino, out);
    }
    sleeplock_release(&dir->lock);
    return err;
}

int vfs_create(struct vnode* dir, const char* name, enum vtype type,
               struct vnode** out) {
    if (dir->type != V_DIR) {
        return -ENOTDIR;
    }
    if (type != V_FILE && type != V_DIR) {
        return -EINVAL;
    }
    int err = check_name(name);
    if (err != 0) {
        return err;
    }
    struct mount* m = dir->mnt;
    sleeplock_acquire(&dir->lock);
    uint64 ino;
    if (m->readonly) {
        err = -EROFS;
    } else if (m->ops->lookup(dir, name, &ino) == 0) {
        err = -EEXIST;
    } else {
        err = m->ops->create(dir, name, type, &ino);
    }
    if (err == 0 && out != nullptr) {
        err = vget(m, ino, out);
    }
    sleeplock_release(&dir->lock);
    return err;
}

int vfs_unlink(struct vnode* dir, const char* name) {
    if (dir->type != V_DIR) {
        return -ENOTDIR;
    }
    int err = check_name(name);
    if (err != 0) {
        return err == -ENAMETOOLONG ? -ENOENT : err;
    }
    struct mount* m = dir->mnt;
    sleeplock_acquire(&dir->lock);
    uint64 ino;
    struct vnode* v = nullptr;
    err = m->ops->lookup(dir, name, &ino);
    if (err == 0) {
        err = vget(m, ino, &v);
    }
    if (err == 0) {
        if (v->refs > 1 || v->mounted_here != nullptr) {
            // Open, somebody's working directory, or a mount point: we keep
            // things simple, and refuse. (Unix would remove the name, and free
            // the file once the last reference is gone.)
            err = -EBUSY;
        } else if (m->readonly) {
            err = -EROFS;
        } else {
            v->dying = true;  // vget() waits for us (see there)
            err = m->ops->unlink(dir, name, v);
        }
        if (err == 0) {
            vforget(v);
        } else {
            vfs_put(v);
        }
        if (v->dying) {
            v->dying = false;
            wakeup(v);
        }
    }
    sleeplock_release(&dir->lock);
    return err;
}

// ---------------------------------------------------------------------------
// Files and directories
// ---------------------------------------------------------------------------

int64 vfs_read(struct vnode* v, uint64 off, void* buf, uint64 n) {
    if (v->type == V_DIR) {
        return -EISDIR;
    }
    if (v->type != V_FILE) {
        return -EINVAL;
    }
    sleeplock_acquire(&v->lock);
    int64 result = 0;
    if (off < v->size && n > 0) {
        if (n > v->size - off) {
            n = v->size - off;
        }
        result = v->mnt->ops->read(v, off, buf, n);
    }
    sleeplock_release(&v->lock);
    return result;
}

int64 vfs_write(struct vnode* v, uint64 off, const void* buf, uint64 n) {
    static const uint8 zeros[512];
    if (v->type == V_DIR) {
        return -EISDIR;
    }
    if (v->type != V_FILE) {
        return -EINVAL;
    }
    if (off + n < off) {
        return -EFBIG;
    }
    if (n == 0) {
        return 0;
    }
    sleeplock_acquire(&v->lock);
    int64 result = 0;
    if (v->mnt->readonly) {
        result = -EROFS;
    }
    // A write past the end of the file: fill the gap with zeros first, so
    // that file systems never have to deal with holes.
    while (result == 0 && v->size < off) {
        uint64 gap = off - v->size;
        int64 r = v->mnt->ops->write(v, v->size, zeros,
                                     gap < sizeof(zeros) ? gap : sizeof(zeros));
        if (r <= 0) {
            result = r < 0 ? r : -ENOSPC;
        }
    }
    if (result == 0) {
        result = v->mnt->ops->write(v, off, buf, n);
    }
    sleeplock_release(&v->lock);
    return result;
}

int vfs_truncate(struct vnode* v) {
    if (v->type != V_FILE) {
        return v->type == V_DIR ? -EISDIR : -EINVAL;
    }
    sleeplock_acquire(&v->lock);
    int err = v->mnt->readonly ? -EROFS : v->mnt->ops->truncate(v);
    sleeplock_release(&v->lock);
    return err;
}

int vfs_readdir(struct vnode* dir, uint64* cookie, struct vfs_dirent* d) {
    if (dir->type != V_DIR) {
        return -ENOTDIR;
    }
    sleeplock_acquire(&dir->lock);
    int r;
    do {
        r = dir->mnt->ops->readdir(dir, cookie, d);
    } while (r == 1 && is_dot_or_dotdot(d->name));
    sleeplock_release(&dir->lock);
    return r;
}

void vfs_stat(struct vnode* v, struct vfs_stat* st) {
    st->type = (uint32)v->type;
    st->nlink = v->nlink;
    st->size = v->size;
    st->ino = v->ino;
}
