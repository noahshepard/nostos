#ifndef _FS_BLK_H
#define _FS_BLK_H

#include "types.h"

// Block devices and the buffer cache.
//
// A *block device* here is a partition of the SD card: a range of its
// sectors, which a file system sees as an array of blocks numbered from 0.
// The file system chooses the block size (a multiple of the 512-byte
// sector, up to BLK_MAX_BLOCK_SIZE): FAT uses 512-byte blocks; yours,
// whatever your design says.
//
// The *buffer cache* keeps copies of recently used blocks in memory, so
// that a file system can look at the same block (a block of the FAT, an inode
// table block, a directory block) over and over without going to the card
// each time. It is write-through: bwrite() writes the block to the card at
// once, so the card is always up to date, and pulling the card (or the
// power) never loses a write that has returned.
//
// The usual pattern:
//
//   struct buf* b = bread(dev, blockno);   // get the block, pinned
//   if (b == nullptr) { ... I/O error ... }
//   ... read or change b->data ...
//   bwrite(b);                              // only if you changed it
//   brelse(b);                              // unpin it
//
// Several processes may use the cache at once. If two of them bread() the
// same block, they get the same buffer (even while the first one is still
// waiting for the card to read it), and see each other's changes to
// b->data at once. Keeping those changes consistent is up to the file
// system: the cache only promises one buffer per block.
//
// Built with BLK_CACHE=0, the cache forgets every block as soon as nobody
// has it pinned, so that every bread() reads the card. (It still keeps one
// buffer per pinned block.) Good for measuring what the cache saves.

#define BLK_SECTOR_SIZE 512
#define BLK_MAX_BLOCK_SIZE 4096
#define NBUF 32  // blocks in the cache

struct blkdev {
    char name[8];         // e.g. "sd0p2" for the second partition
    uint8 type;           // its partition type in the MBR (0x0C, 0x83, ...)
    uint64 first_sector;  // where it starts on the card
    uint64 nsectors;      // how many sectors it has
    uint32 block_size;    // bytes per block; 512 until blk_set_block_size()
};

struct buf {
    struct blkdev* dev;
    uint64 blockno;
    uint8* data;  // dev->block_size bytes

    // Private to blk.c.
    uint32 refs;      // pinned while > 0: in use, never reused
    bool valid;       // data holds the block's contents
    bool filling;     // bread() is reading the block into data right now
    uint64 last_use;  // for least-recently-used replacement
};

// MBR partition types that we care about.
#define PART_TYPE_FAT32_CHS 0x0B
#define PART_TYPE_FAT32_LBA 0x0C
#define PART_TYPE_LINUX 0x83

// Initialize the SD card, the buffer cache, and the partitions in the
// card's MBR partition table. Returns the number of partitions found, or -1
// if there is no usable card.
int blk_init(void);

// Partition `n` (1 to 4) of the SD card, or nullptr if there is none.
struct blkdev* blk_partition(int n);

// The first partition of type `type`, or nullptr if there is none.
struct blkdev* blk_find_partition(uint8 type);

// Set the block size of `dev` to `size` bytes (a multiple of 512, at most
// BLK_MAX_BLOCK_SIZE). Forgets every cached block of `dev`, none of which
// may be pinned. Returns 0, or -1 if the size is no good.
int blk_set_block_size(struct blkdev* dev, uint32 size);

// The number of blocks on `dev`.
uint64 blk_nblocks(struct blkdev* dev);

// The block `blockno` of `dev`, read from the card if it is not cached,
// and pinned. Returns nullptr if the block is past the end of the device,
// or reading it fails.
struct buf* bread(struct blkdev* dev, uint64 blockno);

// Like bread(), but for a block whose old contents you do not care about,
// because you are about to overwrite all of it (say, one you have just
// allocated): returns it filled with zeros, without reading the card.
struct buf* bclear(struct blkdev* dev, uint64 blockno);

// Write a pinned block to the card. Returns 0, or -1 if that fails.
int bwrite(struct buf* b);

// Unpin a block that bread() or bclear() returned. Do not use b after this.
void brelse(struct buf* b);

// ---------------------------------------------------------------------------
// Reading and writing files, block by block
//
// Reading or writing bytes [off, off + n) of a file always goes the same
// way: for each block of the file that the range touches, find the disk
// block that holds it, and copy the part of it that is in the range. Only
// "which disk block holds block n of this file?" depends on the file
// system, so the file system supplies that as a function, and these do the
// rest.
// ---------------------------------------------------------------------------

// Store in *block the block of the device that holds block n of the file
// (blocks of the device's block size, counted from the start of the file).
// When reading (alloc false), *block may be 0: a hole, which reads as
// zeros. When writing (alloc true), allocate the block if there is none.
// `ctx` is whatever the caller passed to blk_file_read() or
// blk_file_write(), typically the file's vnode. Returns 0, or a negative
// error code.
typedef int (*blk_map_fn)(void* ctx, uint64 n, bool alloc, uint64* block);

// Read n bytes, from byte `off` of a file whose blocks `map` finds, into
// the kernel buffer `buf`. Returns how many bytes it read (n, unless there
// was an error), or a negative error code if it read none.
int64 blk_file_read(struct blkdev* dev, blk_map_fn map, void* ctx, uint64 off,
                    void* buf, uint64 n);

// Write n bytes from the kernel buffer `buf` to a file, from byte `off`.
// Whole blocks are not read first. Returns how many bytes it wrote (fewer
// than n if `map` or the SD card failed part of the way, say because the
// disk filled up), or a negative error code if it wrote none.
int64 blk_file_write(struct blkdev* dev, blk_map_fn map, void* ctx, uint64 off,
                     const void* buf, uint64 n);

#endif  // _FS_BLK_H
