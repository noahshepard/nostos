#ifndef _FS_FS_SELFTEST_H
#define _FS_FS_SELFTEST_H

// Self-tests for the storage stack. Build with FS_SELFTEST=n (e.g., `make
// qemu FS_SELFTEST=3`), and call fs_selftest() from kernel_main(), right
// after fs_init(), inside `#if FS_SELFTEST`. It runs the tests for every
// quest up to n:
//
//   1  the SD card driver, the buffer cache, and FAT (through fat_mnt)
//   3  reading your file system: the files in disk/root/selftest/ (and the
//      ones that tools/selftest_files.py adds), through myfs_mnt
//   4  writing your file system: files and directories, large ones, and a
//      full disk, through myfs_mnt
//   5  paths and mount points, through path_lookup() and path_parent()
//
// The tests run at boot, before the first process, so every SD card
// transfer polls. They print one line for each check that fails, then a
// summary: how many checks failed, and how many sectors the SD card driver
// read and wrote. Returns the number of failures.
//
// The driver tests write to a few sectors in the gap between the partition
// table and the first partition, and put back what was there. The writing
// tests leave your file system as they found it -- if it works.
int fs_selftest(void);

// A read to follow with GDB (Quest 1): reads 100 bytes at offset 600 of
// readme.txt in the root directory of FAT, prints them, and prints what
// the SD card did for the read. Your kernel calls it from the system call
// fs_trace (number 90), which the program `fstrace` makes, so that the
// read happens in a process, and the SD card driver blocks it (unlike at
// boot, when there is no process to block). Returns 0, or a negative
// error code.
int fs_trace(void);

#endif  // _FS_FS_SELFTEST_H
