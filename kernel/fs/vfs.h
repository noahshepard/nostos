#ifndef _FS_VFS_H
#define _FS_VFS_H

#include "sleeplock.h"
#include "types.h"

// The virtual file system (VFS): one interface to every file system.
//
// The rest of the kernel works on *vnodes*, the VFS's in-memory objects
// for files and directories, without knowing what kind of file system they
// are on. Each file system (FAT, yours) implements the same small set of
// operations, `struct fs_ops`, and the VFS calls them.
//
//   system calls ──► paths and mounts ──► vfs_dirlookup(),   ──► fs_ops ──► FAT
//   (kernel/file.c,   (kernel/fs/path.c)   vfs_read(), ...           └──► yours
//    syscall.c)                                          buffer cache, SD card
//
// The VFS knows nothing about paths: it looks up one name in one directory
// at a time (vfs_dirlookup()). Turning a path into a vnode, and crossing
// from one file system into another at mount points, is the job of
// kernel/fs/path.c, which uses the `covered` and `mounted_here` fields
// below.
//
// What the VFS takes care of, so that file systems need not:
//
//  - One vnode per file. If two processes open the same file, they share
//    its vnode, so that both see the same size and contents. Vnodes are
//    reference-counted; the VFS keeps unreferenced ones cached, and reuses
//    the least recently used.
//
//  - One operation per vnode at a time. Each VFS function locks the vnode
//    that it works on (for vfs_create() and vfs_unlink(), the directory)
//    while it calls the file system, so two operations on the same file or
//    directory never overlap -- even though each may block in the middle,
//    waiting for the SD card. In particular, a name in a directory cannot
//    appear or disappear between the moment it is looked up and the moment
//    the lookup's result is used. But the VFS cannot know what a file
//    system shares *between* files (free-space tracking, counters in the
//    superblock, a block that holds several inodes): protecting that is the
//    file system's job.
//
//  - The rules that are the same everywhere: you cannot read a directory
//    as a file, write to a read-only mount, create a file that exists,
//    remove a file that is in use, and so on.

// ---------------------------------------------------------------------------
// Errors. Every VFS function that can fail returns one of these, negated
// (-ENOENT, ...). The numbers are Linux's.
// ---------------------------------------------------------------------------
#define EPERM 1          // not allowed (e.g., removing a mount point)
#define ENOENT 2         // no such file or directory
#define EIO 5            // the SD card failed, or the disk is corrupt
#define EBADF 9          // bad file descriptor
#define ENOMEM 12        // out of kernel memory (or vnodes)
#define EBUSY 16         // the file is open
#define EEXIST 17        // the file already exists
#define ENOTDIR 20       // a path component is not a directory
#define EISDIR 21        // it is a directory
#define EINVAL 22        // invalid argument (e.g., a name FAT cannot hold)
#define EFAULT 14        // a bad pointer (from a process)
#define ENFILE 23        // the kernel has no free struct file
#define EMFILE 24        // the process has no free file descriptor
#define EFBIG 27         // the file would be too big
#define ENOSPC 28        // the disk is full
#define ESPIPE 29        // cannot seek on a pipe or the console
#define EROFS 30         // read-only file system
#define ERANGE 34        // the buffer is too small
#define ENAMETOOLONG 36  // a name or path is too long
#define ENOSYS 38        // not implemented
#define ENOTEMPTY 39     // the directory is not empty

// A path is at most VFS_PATH_MAX bytes including the NUL, and each name in
// it at most VFS_NAME_MAX bytes (not including a NUL).
#define VFS_PATH_MAX 256
#define VFS_NAME_MAX 255

enum vtype {
    V_NONE = 0,
    V_FILE = 1,   // a regular file
    V_DIR = 2,    // a directory
    V_OTHER = 3,  // something else (a symbolic link, a device, ...)
};

// What stat() returns. Part of the system call ABI: user/lib/u_fs.h has an
// identical copy.
struct vfs_stat {
    uint32 type;   // enum vtype
    uint32 nlink;  // hard links (always 1 on FAT)
    uint64 size;   // bytes
    uint64 ino;    // the file's number on its file system
};

// One directory entry, as readdir() returns it. Part of the system call
// ABI, too.
struct vfs_dirent {
    uint64 ino;   // the file that the entry names
    uint32 type;  // enum vtype
    uint32 namelen;
    char name[VFS_NAME_MAX + 1];  // NUL-terminated
};

struct vnode;
struct mount;
struct blkdev;

// ---------------------------------------------------------------------------
// The interface that a file system implements.
//
// A file system identifies each file and directory by a number, its `ino`
// (an inode number, on an inode file system), which must stay the same for
// as long as the file exists. The VFS asks the file system to load a vnode
// for an ino, and from then on passes the vnode to every operation on that
// file.
//
// The VFS calls these without any lock of its own but the lock of the
// vnode that the operation works on (the directory, for create and
// unlink), so several processes may be in a file system at once, in
// operations on different files. It checks what it can first: `dir` is
// always a directory, a vnode for read/write/truncate is always a regular
// file, and the mount is not read-only when an operation would change
// anything. Each returns 0 (or a count) on success and a negative error
// code on failure.
// ---------------------------------------------------------------------------
struct fs_ops {
    const char* name;  // "fat32", ...

    // Check that m->dev holds this kind of file system and get ready to use
    // it: read the superblock, choose the block size, ... Sets m->root_ino
    // and, if it wants per-mount state, m->fs. May set m->readonly.
    int (*mount)(struct mount* m);

    // Fill in v->type, v->size, v->nlink and the file system's private part
    // of v (see vnode_private()) for the file numbered v->ino.
    int (*read_vnode)(struct vnode* v);

    // Find `name` in directory `dir`, and store its ino in *ino. `name` may
    // be "." (dir itself) or ".." (its parent; the root's parent is the root
    // itself). Returns 0, or -ENOENT if there is no such entry.
    int (*lookup)(struct vnode* dir, const char* name, uint64* ino);

    // Read n bytes, starting at byte `off`, into the kernel buffer `buf`.
    // The VFS has already made sure that off + n <= v->size. Returns the
    // number of bytes read (n, unless there was an error).
    int64 (*read)(struct vnode* v, uint64 off, void* buf, uint64 n);

    // Write n bytes from the kernel buffer `buf`, starting at byte `off`,
    // growing the file (and v->size) if it ends past the end of the file.
    // The VFS makes sure that off <= v->size, so there are never holes.
    // Returns the number of bytes written, which may be fewer than n if the
    // disk filled up, or an error if it wrote nothing.
    int64 (*write)(struct vnode* v, uint64 off, const void* buf, uint64 n);

    // Make v empty: size 0, all its data blocks freed.
    int (*truncate)(struct vnode* v);

    // The directory entry at or after position *cookie in `dir`. Returns 1
    // and fills in *d (including d->ino), and moves *cookie past that entry;
    // or returns 0 if there are no more entries. *cookie is 0 to start with,
    // and otherwise means whatever the file system wants (a byte offset, an
    // entry index). It may return "." and "..": vfs_readdir() skips them.
    int (*readdir)(struct vnode* dir, uint64* cookie, struct vfs_dirent* d);

    // Create an empty file (type V_FILE) or directory (V_DIR) called `name`
    // in `dir`, and store its ino in *ino. `dir` has no entry by that name
    // (and cannot get one meanwhile: the VFS holds dir's lock). `name` is not
    // "", "." or "..", has no '/', and is at most VFS_NAME_MAX bytes. A new
    // directory gets its "." and "..".
    int (*create)(struct vnode* dir, const char* name, enum vtype type,
                  uint64* ino);

    // Remove the entry `name` from `dir`, and free the file (or directory)
    // that it names, whose vnode is `v`. Nobody else is using v (the VFS
    // checked), and the VFS forgets it afterwards. A directory must be empty
    // but for "." and ".." (-ENOTEMPTY otherwise).
    int (*unlink)(struct vnode* dir, const char* name, struct vnode* v);
};

// A mounted file system.
struct mount {
    bool used;
    const struct fs_ops* ops;
    struct blkdev* dev;  // the partition it lives on
    uint64 root_ino;     // its root directory (set by ops->mount)
    bool readonly;       // refuse to change anything (ops->mount may set it)
    void* fs;            // the file system's own state (set by ops->mount)

    // The directory that this file system is mounted on (holding a
    // reference to it), or nullptr if it is not mounted on one (the root of
    // the tree, or not in the tree at all). Set by path.c.
    struct vnode* covered;
};

// Bytes in each vnode for the file system's own use (see vnode_private()).
#define VNODE_PRIVATE_SIZE 160

// The VFS's object for one file or directory, shared by everyone who uses
// it.
struct vnode {
    struct mount* mnt;  // the file system it is on (nullptr: unused slot)
    uint64 ino;         // its number there
    uint32 refs;        // how many references the kernel holds (vfs_put())

    // Kept up to date by the file system.
    enum vtype type;
    uint32 nlink;
    uint64 size;  // in bytes

    // The file system mounted on this directory, or nullptr. Set by path.c,
    // which must hold a reference to the vnode for as long as it is set: the
    // VFS may throw away a vnode that nobody references, and later load a
    // fresh one for the same directory, without this.
    struct mount* mounted_here;

    // Private to vfs.c.
    struct sleeplock lock;  // held while a VFS function works on this vnode
    bool loading;           // read_vnode() is filling it in right now
    int load_error;         // ... and failed with this, if not 0
    bool dying;             // vfs_unlink() is removing its file right now
    uint64 last_use;

    // The file system's own per-file state: a copy of the inode, or, on FAT,
    // where the file's clusters and directory entry are. Get at it with
    // vnode_private(v).
    uint64 private[VNODE_PRIVATE_SIZE / sizeof(uint64)];
};

// v's file system-private part, as a pointer to `type`. Each file system
// checks, with a _Static_assert, that its type fits in VNODE_PRIVATE_SIZE.
#define vnode_private(v, type) ((type*)(v)->private)

// ---------------------------------------------------------------------------
// The VFS's interface to the rest of the kernel.
//
// Functions that return a vnode return it with a new reference, which the
// caller must drop with vfs_put().
// ---------------------------------------------------------------------------

// Mount file system `ops` on partition `dev`: set up a struct mount, and
// call ops->mount. Returns 0 and the mount in *out, or an error (-EINVAL
// if `dev` does not hold that kind of file system). The mount is not
// attached anywhere in the tree: that is path.c's job.
int vfs_mount_fs(const struct fs_ops* ops, struct blkdev* dev,
                 struct mount** out);

// The root directory of mount m, in *out.
int vfs_root(struct mount* m, struct vnode** out);

// The vnode for `name` in directory `dir`, in *out. `name` is one name
// (no '/'), which may be "." or "..". Knows nothing about mount points:
// ".." in the root directory of a file system is that root directory.
// -ENOENT if there is no such entry, -ENOTDIR if `dir` is not a directory.
int vfs_dirlookup(struct vnode* dir, const char* name, struct vnode** out);

// Create an empty file (type V_FILE) or directory (V_DIR) called `name` in
// directory `dir`, and return its vnode in *out (if `out` is not null).
// -EEXIST if there is an entry by that name already, -EINVAL if `name` is
// "", ".", "..", or has a '/' in it (or the file system cannot store it),
// -ENAMETOOLONG if it is longer than VFS_NAME_MAX.
int vfs_create(struct vnode* dir, const char* name, enum vtype type,
               struct vnode** out);

// Remove the file or (empty) directory called `name` in `dir`. -EBUSY if
// anybody holds a reference to it (it is open, somebody's working
// directory, or a mount point), -ENOTEMPTY for a directory that is not
// empty, -EINVAL for "." and "..".
int vfs_unlink(struct vnode* dir, const char* name);

// Take another reference to v, or drop one.
void vfs_ref(struct vnode* v);
void vfs_put(struct vnode* v);

// Read up to n bytes at offset `off` of file v into the kernel buffer
// `buf`. Returns how many it read (0 at or past the end of the file).
int64 vfs_read(struct vnode* v, uint64 off, void* buf, uint64 n);

// Write n bytes from the kernel buffer `buf` at offset `off` of file v.
// Writing past the end of the file fills the gap with zeros. Returns how
// many bytes it wrote.
int64 vfs_write(struct vnode* v, uint64 off, const void* buf, uint64 n);

// Make file v empty.
int vfs_truncate(struct vnode* v);

// The next entry of directory `dir` at or after position *cookie (0 for
// the first), which it moves past that entry. Returns 1 and fills in *d,
// or 0 at the end of the directory. Never returns "." or "..".
int vfs_readdir(struct vnode* dir, uint64* cookie, struct vfs_dirent* d);

// What stat() tells about v.
void vfs_stat(struct vnode* v, struct vfs_stat* st);

#endif  // _FS_VFS_H
