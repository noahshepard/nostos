#ifndef _FS_FS_INIT_H
#define _FS_FS_INIT_H

#include "fs/vfs.h"

// Your file system's operations (kernel/fs/myfs.c). fs_init() mounts it on
// partition 2 as soon as myfs_ops.mount is set.
extern const struct fs_ops myfs_ops;

// The mounted file systems: FAT on partition 1, and yours on partition 2.
// Either is nullptr if it is not there, or did not mount. Our self-tests
// use these directly, and your path_init() (kernel/fs/path.c) builds the
// tree out of them.
extern struct mount* fat_mnt;
extern struct mount* myfs_mnt;

// Find the SD card and its partitions, mount the file systems on them, and
// call path_init(). Call once at boot, after kalloc() works (mmu_init()),
// and before the first process runs. Without an SD card, or without file
// systems on it, the kernel carries on without them.
void fs_init(void);

#endif  // _FS_FS_INIT_H
