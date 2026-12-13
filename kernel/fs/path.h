#ifndef _FS_PATH_H
#define _FS_PATH_H

#include "fs/vfs.h"

// Paths and mount points (Quest 5).
//
// Our code (fs_init(), and the self-tests) calls the three functions
// below, so please keep their names and what they do. Add whatever else
// you need.

// Build the tree of file systems: make the root directory of myfs_mnt
// (or, if that is nullptr, of fat_mnt) the root of the tree, and mount
// FAT on /fat. fs_init() calls this once, at boot.
void path_init(void);

// The vnode for `path`, with a new reference, in *out. A path that starts
// with '/' starts at the root; any other path starts at `start` (a
// directory; nullptr means the root). Returns 0, or a negative error code:
// -ENOENT if a name does not exist (or the path is ""), -ENOTDIR if a name
// before the last is not a directory, -ENAMETOOLONG if the path or a name
// in it is too long.
int path_lookup(struct vnode* start, const char* path, struct vnode** out);

// Like path_lookup(), but for the directory that holds the last name of
// `path`: returns that directory (with a new reference) in *dir, and copies
// the last name into `name` (VFS_NAME_MAX + 1 bytes). For "/a/b/c", that
// is the vnode for "/a/b", and "c". Fails with -EINVAL if the last name is
// "." or "..", or if the path has no last name (like "/").
int path_parent(struct vnode* start, const char* path, struct vnode** dir,
                char* name);

// Like path_lookup(), but if the last name of `path` does not exist, creates
// it (an empty file or directory, as `type` says) in the directory that
// should hold it, and returns that. *out gets a new reference either way.
// If `created` is not nullptr, it is set to whether a new file was made, so
// a caller can tell (e.g., for O_EXCL, or to skip O_TRUNC). Returns 0, or
// any error from path_lookup(), path_parent() or vfs_create().
int path_create(struct vnode* start, const char* path, enum vtype type,
                struct vnode** out, bool* created);

int path_of(struct vnode* v, char* buf, uint64 size);

#endif  // _FS_PATH_H
