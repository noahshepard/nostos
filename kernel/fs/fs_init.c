#include "fs/fs_init.h"

#include "fs/blk.h"
#include "fs/fat.h"
#include "fs/path.h"
#include "fs/vfs.h"
#include "printf.h"

struct mount* fat_mnt;
struct mount* myfs_mnt;

void fs_init(void) {
  if (blk_init() < 0) {
    printf("fs: no usable SD card: no file systems\r\n");
    return;
  }

  // Partition 1: FAT, which your laptop can read and write, too.
  struct blkdev* p1 = blk_partition(1);
  if (p1 == nullptr) {
    printf("fs: the SD card has no partition 1 (for FAT)\r\n");
  } else {
    int err = vfs_mount_fs(&fat_ops, p1, &fat_mnt);
    if (err != 0) {
      printf("fs: cannot mount FAT on %s (error %d)\r\n", p1->name, err);
      fat_mnt = nullptr;
    }
  }

  // Partition 2: your file system, once it can mount.
  struct blkdev* p2 = blk_partition(2);
  if (myfs_ops.mount == nullptr) {
    printf("fs: myfs_ops.mount is not set yet: not mounting partition 2\r\n");
  } else if (p2 == nullptr) {
    printf("fs: the SD card has no partition 2 (for your file system)\r\n");
  } else {
    int err = vfs_mount_fs(&myfs_ops, p2, &myfs_mnt);
    if (err != 0) {
      printf("fs: cannot mount %s on %s (error %d)\r\n", myfs_ops.name,
             p2->name, err);
      myfs_mnt = nullptr;
    }
  }

  // One tree out of the two (Quest 5).
  path_init();
}
