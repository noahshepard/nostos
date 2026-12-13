#ifndef _FS_FAT_H
#define _FS_FAT_H

#include "fs/vfs.h"

// A FAT32 file system, as simple as we could make it while staying
// readable and writable by macOS, Linux and Windows.
//
// What it does: reads and writes files, creates and removes files and
// directories, and reads long file names (VFAT), so that files that your
// laptop puts on the card show up under their real names.
//
// What it leaves out:
//  - FAT12 and FAT16 (small or old volumes), and sectors that are not 512
//    bytes long.
//  - Creating long names: it creates 8.3 names only, all lower case or all
//    upper case (notes.txt or NOTES.TXT, not Notes.txt or notes.html).
//  - Timestamps: everything it creates or changes is dated 2026-01-01,
//    since the Pi has no clock that knows the date.
//
// The on-disk format is described in Microsoft's "FAT: General Overview of
// On-Disk Format" (2000), which is short and readable.
extern const struct fs_ops fat_ops;

#endif  // _FS_FAT_H
