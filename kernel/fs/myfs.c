#include "fs/myfs.h"

#include "debug.h"
#include "fs/blk.h"
#include "fs/fs_init.h"
#include "fs/vfs.h"
#include "kalloc.h"
#include "printf.h"
#include "utils.h"

struct myfs_mount volume = {
    .dev = nullptr, .sb = {0}, .lock = {.locked = false, .name = "myfs"}};

// Utility Functions

static uint64 ceil_div(uint64 a, uint64 b) {
    return (a + b - 1) / b;
}

// Layout (fs-design.md: Disk Layout).

static inline uint64 inode_bm_start(void) {
    return 1;
}

static inline uint64 block_bm_start(void) {
    return 1 + volume.sb.ninode_bm;
}

static inline uint64 inode_table_start(void) {
    return block_bm_start() + volume.sb.nblock_bm;
}

static inline uint64 data_start(void) {
    return inode_table_start() +
           ceil_div(volume.sb.ninodes, FS_INODES_PER_BLOCK);
}

static inline bool is_data_block(uint64 blkno) {
    return blkno >= data_start() &&
           blkno < data_start() + volume.sb.ndata_blocks;
}

// Finds where an inode lives in the inode table.
//
//   ino:     the inode number
//   blockno: set to the device block that holds it
//   idx:     set to its index within that block
static void inode_loc(uint64 ino, uint64* blockno, uint32* idx) {
    *blockno = inode_table_start() + ino / FS_INODES_PER_BLOCK;
    *idx = ino % FS_INODES_PER_BLOCK;
}

// Writes the in-memory superblock (volume.sb) to block 0.
//
//   returns: 0, or -EIO
static int write_sb(void) {
    struct buf* b = bread(volume.dev, 0);
    if (!b) return -EIO;
    memcpy(b->data, &volume.sb, sizeof(struct superblock));
    int err = bwrite(b);
    brelse(b);
    return err == 0 ? 0 : -EIO;
}

// Writes one inode to disk; on failure the cached block is restored.
//
//   ino:     the inode number
//   val:     the inode's new contents
//   returns: 0, or -EIO
static int write_inode(uint64 ino, const struct inode* val) {
    uint64 blockno;
    uint32 idx;
    inode_loc(ino, &blockno, &idx);
    struct buf* b = bread(volume.dev, blockno);
    if (!b) return -EIO;
    struct inode* slot = (struct inode*)b->data + idx;
    struct inode old = *slot;
    *slot = *val;
    int err = bwrite(b);
    if (err) *slot = old;
    brelse(b);
    return err == 0 ? 0 : -EIO;
}

// Bitmap helpers: each keeps a bit and its superblock free count in step.
// Neither checks ranges.

// Sets the first clear bit of a bitmap and decrements its free count.
//
//   start:   the bitmap's first device block
//   nblocks: the bitmap's length in blocks
//   nfree:   the superblock free count to decrement
//   out:     set to the index of the bit it set
//   returns: 0, -ENOSPC if no bit is clear, or -EIO
static int alloc_bm(uint64 start, uint32 nblocks, uint32* nfree, uint32* out) {
    if (*nfree == 0) return -ENOSPC;
    for (uint32 i = 0; i < nblocks; i++) {
        struct buf* b = bread(volume.dev, start + i);
        if (!b) return -EIO;
        for (uint32 bit = 0; bit < FS_BITS_PER_BLOCK; bit++) {
            uint8 mask = 1u << (bit % 8);
            if (b->data[bit / 8] & mask) continue;

            b->data[bit / 8] |= mask;
            if (bwrite(b) != 0) {
                b->data[bit / 8] &= ~mask;
                brelse(b);
                return -EIO;
            }
            (*nfree)--;
            if (write_sb() != 0) {
                b->data[bit / 8] &= ~mask;
                if (bwrite(b) == 0) {
                    (*nfree)++;
                    brelse(b);
                    return -EIO;
                }
                b->data[bit / 8] |= mask;
                DEBUG(
                    printf("[myfs] alloc_bm: superblock count is stale "
                           "until the next bitmap change\r\n"));
            }
            brelse(b);
            *out = i * FS_BITS_PER_BLOCK + bit;
            return 0;
        }
        brelse(b);
    }
    return -ENOSPC;
}

// Clears one bit of a bitmap and increments its free count.
//
//   start:   the bitmap's first device block
//   n:       the index of the bit to clear
//   nfree:   the superblock free count to increment
//   returns: 0, -EINVAL if the bit is already clear, or -EIO
static int free_bm(uint64 start, uint32 n, uint32* nfree) {
    struct buf* b = bread(volume.dev, start + n / FS_BITS_PER_BLOCK);
    if (!b) return -EIO;
    uint32 bit = n % FS_BITS_PER_BLOCK;
    uint8 mask = 1u << (bit % 8);
    if (!(b->data[bit / 8] & mask)) {
        brelse(b);
        return -EINVAL;
    }

    b->data[bit / 8] &= ~mask;
    if (bwrite(b) != 0) {
        b->data[bit / 8] |= mask;
        brelse(b);
        return -EIO;
    }
    (*nfree)++;
    if (write_sb() != 0) {
        b->data[bit / 8] |= mask;
        if (bwrite(b) == 0) {
            (*nfree)--;
            brelse(b);
            return -EIO;
        }
        b->data[bit / 8] &= ~mask;
        DEBUG(
            printf("[myfs] free_bm: superblock count is stale until the "
                   "next bitmap change\r\n"));
    }
    brelse(b);
    return 0;
}

// Allocation Functions

// Frees a data block.
//
//   blkno:   the device block number
//   returns: 0, -EINVAL if it is not a data block or is already free, or -EIO
int free_block(uint32 blkno) {
    if (!is_data_block(blkno)) return -EINVAL;
    return free_bm(block_bm_start(), blkno, &volume.sb.blocks_free);
}

// Frees an inode: marks it T_FREE on disk, then clears its bitmap bit.
//
//   ino:     the inode number (not 0 or the root)
//   returns: 0, -EINVAL if it can't be freed or is already free, or -EIO
int free_inode(uint32 ino) {
    if (ino == 0 || ino == FS_ROOT_INO || ino >= volume.sb.ninodes) {
        return -EINVAL;
    }
    const struct inode zero = {0};
    int err = write_inode(ino, &zero);
    if (err) return err;
    return free_bm(inode_bm_start(), ino, &volume.sb.inodes_free);
}

// Allocates a data block and zeroes it on disk.
//
//   out:     set to the new block's device block number
//   returns: 0, -ENOSPC, or -EIO
int alloc_block(uint32* out) {
    uint32 blkno;
    int err = alloc_bm(block_bm_start(), volume.sb.nblock_bm,
                       &volume.sb.blocks_free, &blkno);
    if (err) return err;
    if (!is_data_block(blkno)) {
        // Bitmap had a non-data block clear; leave its bit set.
        DEBUG(printf("[myfs] alloc_block: block %u was free in the bitmap\r\n",
                     blkno));
        return -EIO;
    }

    struct buf* b = bclear(volume.dev, blkno);
    err = b ? bwrite(b) : -1;
    if (b) brelse(b);
    if (err) {
        if (free_block(blkno) != 0) {
            DEBUG(printf("[myfs] alloc_block: leaked block %u\r\n", blkno));
        }
        return -EIO;
    }
    *out = blkno;
    return 0;
}

// Allocates an inode, zeroed (T_FREE) on disk; the caller sets its type.
//
//   out:     set to the new inode number
//   returns: 0, -ENOSPC, or -EIO
int alloc_inode(uint32* out) {
    uint32 ino;
    int err = alloc_bm(inode_bm_start(), volume.sb.ninode_bm,
                       &volume.sb.inodes_free, &ino);
    if (err) return err;
    if (ino == FS_ROOT_INO || ino >= volume.sb.ninodes) {
        // Bitmap had an invalid inode clear; leave its bit set.
        DEBUG(printf("[myfs] alloc_inode: inode %u was free in the bitmap\r\n",
                     ino));
        return -EIO;
    }

    // The slot is still T_FREE on disk, so only the bit needs undoing.
    const struct inode zero = {0};
    if (write_inode(ino, &zero) != 0) {
        if (free_bm(inode_bm_start(), ino, &volume.sb.inodes_free) != 0) {
            DEBUG(printf("[myfs] alloc_inode: leaked inode %u\r\n", ino));
        }
        return -EIO;
    }
    *out = ino;
    return 0;
}

// Filesystem Operations

int myfs_mount(struct mount* mnt) {
    sleeplock_acquire(&volume.lock);
    int ret;
    struct myfs_mount* fs = &volume;
    if (fs->dev != nullptr) {
        ret = -EBUSY;
        goto out;
    }

    if (blk_set_block_size(mnt->dev, FS_BLOCK_SIZE) != 0) {
        ret = -EINVAL;
        goto out;
    }

    struct buf* b = bread(mnt->dev, 0);
    if (b == nullptr) {
        ret = -EIO;
        goto out;
    }

    struct superblock sb;
    memcpy(&sb, b->data, sizeof(struct superblock));
    brelse(b);

    if (sb.magic != FS_MAGIC) {
        ret = -EINVAL;
        goto out;
    }

    if (sb.inodes_free > sb.ninodes) {
        DEBUG(printf(
            "[myfs] mount failed: cannot be more free inodes than total\r\n"));
        ret = -EINVAL;
        goto out;
    }

    if (sb.blocks_free > sb.ndata_blocks) {
        DEBUG(
            printf("[myfs] mount failed: cannot be more free blocks than total "
                   "data blocks\r\n"));
        ret = -EINVAL;
        goto out;
    }

    // Bitmap sizes must match the design and the layout must fit the partition.
    uint64 nblocks = blk_nblocks(mnt->dev);
    if (sb.ninodes <= FS_ROOT_INO ||
        sb.ninode_bm != ceil_div(sb.ninodes, FS_BITS_PER_BLOCK) ||
        sb.nblock_bm != ceil_div(nblocks, FS_BITS_PER_BLOCK) ||
        1 + (uint64)sb.ninode_bm + sb.nblock_bm +
                ceil_div(sb.ninodes, FS_INODES_PER_BLOCK) + sb.ndata_blocks >
            nblocks) {
        DEBUG(
            printf("[myfs] mount failed: superblock layout does not match "
                   "a %u-block partition\r\n",
                   (uint32)nblocks));
        ret = -EINVAL;
        goto out;
    }

    fs->sb = sb;
    fs->dev = mnt->dev;
    mnt->fs = fs;
    mnt->root_ino = FS_ROOT_INO;

    ret = 0;
out:
    sleeplock_release(&volume.lock);
    return ret;
}

int myfs_read_vnode(struct vnode* v) {
    sleeplock_acquire(&volume.lock);
    int ret;
    // Inode 0 is the null entry; anything out of range is corruption.
    if (v->ino == 0 || v->ino >= volume.sb.ninodes) {
        DEBUG(printf("[myfs] read_vnode failed: bad inode number %u\r\n",
                     (uint32)v->ino));
        ret = -EIO;
        goto out;
    }

    uint64 blockno;
    uint32 idx;
    inode_loc(v->ino, &blockno, &idx);

    struct buf* in_buf = bread(volume.dev, blockno);
    if (in_buf == nullptr) {
        DEBUG(
            printf("[myfs] read_vnode failed: failed to get inode block %u\r\n",
                   (uint32)blockno));
        ret = -EIO;
        goto out;
    }

    struct inode* in = vnode_private(v, struct inode);
    memcpy(in, (struct inode*)in_buf->data + idx, sizeof(struct inode));
    brelse(in_buf);

    if (in->type != T_FILE && in->type != T_DIR) {
        DEBUG(printf("[myfs] read_vnode failed: inode %u has type %u\r\n",
                     (uint32)v->ino, in->type));
        ret = -EIO;
        goto out;
    }
    if (in->size > (uint64)FS_MAX_FILE_BLOCKS * FS_BLOCK_SIZE ||
        (in->type == T_DIR && in->size % sizeof(struct dir_entry) != 0)) {
        DEBUG(printf("[myfs] read_vnode failed: inode %u has a bad size\r\n",
                     (uint32)v->ino));
        ret = -EIO;
        goto out;
    }

    v->type = (enum vtype)in->type;  // same values: see myfs.h
    v->nlink = in->nlink;
    v->size = in->size;
    ret = 0;
out:
    sleeplock_release(&volume.lock);
    return ret;
}

// Writes v's cached inode to disk, taking its size and nlink from v.
//
//   v:       the vnode whose inode to write
//   returns: 0, or -EIO (the cached inode is then unchanged)
int myfs_write_vnode(struct vnode* v) {
    struct inode* in = vnode_private(v, struct inode);
    struct inode val = *in;
    val.size = v->size;
    val.nlink = v->nlink;
    if (write_inode(v->ino, &val) != 0) {
        DEBUG(printf("[myfs] write_vnode: could not write inode %u\r\n",
                     (uint32)v->ino));
        return -EIO;
    }
    *in = val;
    return 0;
}

// Reads one entry of a pointer block, for reads (a zero entry is a hole).
//
//   blockno: the pointer block (0 is a hole)
//   idx:     the entry's index
//   out:     set to the entry
//   returns: 0, or -EIO for a hole or a failed read
static int read_ptr(uint32 blockno, uint64 idx, uint32* out) {
    if (blockno == 0) return -EIO;
    struct buf* b = bread(volume.dev, blockno);
    if (b == nullptr) return -EIO;
    *out = ((uint32*)b->data)[idx];
    brelse(b);
    return *out == 0 ? -EIO : 0;
}

// Allocates a block for one of v's inode pointers, if it has none yet.
//
//   v:       the vnode whose inode holds the pointer
//   slot:    the pointer (in->direct[i], in->indirect or in->dindirect)
//   fresh:   set to whether it allocated a block
//   returns: 0, or an error from alloc_block() / myfs_write_vnode()
static int inode_ptr_alloc(struct vnode* v, uint32* slot, bool* fresh) {
    *fresh = false;
    if (*slot != 0) return 0;
    uint32 nb;
    int err = alloc_block(&nb);
    if (err) return err;
    *slot = nb;
    err = myfs_write_vnode(v);
    if (err) {
        *slot = 0;
        if (free_block(nb) != 0) {
            DEBUG(printf("[myfs] inode %u: leaked block %u\r\n", (uint32)v->ino,
                         nb));
        }
        return err;
    }
    *fresh = true;
    return 0;
}

// Undoes inode_ptr_alloc(): clears the pointer and frees its block.
//
//   v:       the vnode whose inode holds the pointer
//   slot:    the pointer to clear; left set if the inode can't be written
static void inode_ptr_undo(struct vnode* v, uint32* slot) {
    uint32 nb = *slot;
    *slot = 0;
    if (myfs_write_vnode(v) != 0) {
        *slot = nb;
        DEBUG(printf("[myfs] inode %u keeps unused block %u\r\n",
                     (uint32)v->ino, nb));
        return;
    }
    if (free_block(nb) != 0) {
        DEBUG(
            printf("[myfs] inode %u: leaked block %u\r\n", (uint32)v->ino, nb));
    }
}

// Reads one entry of a pointer block, allocating a block for it if it's 0.
//
//   blockno: the pointer block
//   idx:     the entry's index
//   out:     set to the entry (the block it points to)
//   fresh:   set to whether it allocated a block
//   returns: 0, -ENOSPC, or -EIO
static int ptr_alloc(uint32 blockno, uint64 idx, uint32* out, bool* fresh) {
    *fresh = false;
    struct buf* b = bread(volume.dev, blockno);
    if (b == nullptr) return -EIO;
    uint32* p = (uint32*)b->data + idx;
    if (*p == 0) {
        uint32 nb;
        int err = alloc_block(&nb);
        if (err) {
            brelse(b);
            return err;
        }
        *p = nb;
        if (bwrite(b) != 0) {
            *p = 0;
            brelse(b);
            if (free_block(nb) != 0) {
                DEBUG(printf("[myfs] ptr_alloc: leaked block %u\r\n", nb));
            }
            return -EIO;
        }
        *fresh = true;
    }
    *out = *p;
    brelse(b);
    return 0;
}

// Undoes ptr_alloc(): clears the entry and frees the block it named.
//
//   blockno: the pointer block
//   idx:     the entry's index
//   nb:      the block ptr_alloc() allocated
//   returns: 0, or -EIO if the entry can't be cleared (nb stays listed)
static int ptr_undo(uint32 blockno, uint64 idx, uint32 nb) {
    struct buf* b = bread(volume.dev, blockno);
    if (b == nullptr) {
        DEBUG(printf("[myfs] block %u keeps unused block %u\r\n", blockno, nb));
        return -EIO;
    }
    uint32* p = (uint32*)b->data + idx;
    *p = 0;
    if (bwrite(b) != 0) {
        *p = nb;
        brelse(b);
        DEBUG(printf("[myfs] block %u keeps unused block %u\r\n", blockno, nb));
        return -EIO;
    }
    brelse(b);
    if (free_block(nb) != 0) {
        DEBUG(printf("[myfs] ptr_undo: leaked block %u\r\n", nb));
    }
    return 0;
}

// Maps file block n for a write, allocating any blocks it's missing.
//
//   v:       the file
//   in:      v's cached inode
//   n:       the file block index
//   block:   set to the device block
//   returns: 0, -EFBIG if n is past the largest file, -ENOSPC, or -EIO
//            (pointer blocks it allocated are freed again on failure)
static int map_alloc(struct vnode* v, struct inode* in, uint64 n,
                     uint64* block) {
    if (n >= FS_MAX_FILE_BLOCKS) return -EFBIG;

    bool fresh;
    uint32 ptr;
    int err;

    if (n < FS_INDIRECT_START) {
        err = inode_ptr_alloc(v, &in->direct[n], &fresh);
        if (err) return err;
        *block = in->direct[n];
        return 0;
    }

    if (n < FS_DINDIRECT_START) {
        bool fresh_ind;
        err = inode_ptr_alloc(v, &in->indirect, &fresh_ind);
        if (err) return err;
        err = ptr_alloc(in->indirect, n - FS_INDIRECT_START, &ptr, &fresh);
        if (err) {
            if (fresh_ind) inode_ptr_undo(v, &in->indirect);
            return err;
        }
        *block = ptr;
        return 0;
    }

    uint64 i = n - FS_DINDIRECT_START;
    uint64 outer = i / FS_PTRS_PER_BLOCK;
    bool fresh_dind, fresh_ind;
    uint32 indirect;
    err = inode_ptr_alloc(v, &in->dindirect, &fresh_dind);
    if (err) return err;
    err = ptr_alloc(in->dindirect, outer, &indirect, &fresh_ind);
    if (err == 0) {
        err = ptr_alloc(indirect, i % FS_PTRS_PER_BLOCK, &ptr, &fresh);
        if (err == 0) {
            *block = ptr;
            return 0;
        }
        // The dindirect must stay while the indirect block is listed.
        if (fresh_ind && ptr_undo(in->dindirect, outer, indirect) != 0) {
            return err;
        }
    }
    if (fresh_dind) inode_ptr_undo(v, &in->dindirect);
    return err;
}

// Maps a file block to a device block (blk_file_read/write's callback).
//
//   ctx:     the file's vnode
//   n:       the file block index
//   alloc:   whether to allocate the block (and pointer blocks) if missing
//   block:   set to the device block
//   returns: 0, -EINVAL if n is past the end of the file, or -EIO for a hole
//            (with alloc, see map_alloc())
static int myfs_map(void* ctx, uint64 n, bool alloc, uint64* block) {
    struct vnode* v = (struct vnode*)ctx;
    struct inode* in = vnode_private(v, struct inode);

    if (alloc) return map_alloc(v, in, n, block);

    if (n >= ceil_div(in->size, FS_BLOCK_SIZE)) {
        return -EINVAL;
    }

    uint32 ptr;
    if (n < FS_INDIRECT_START) {
        ptr = in->direct[n];
        if (ptr == 0) return -EIO;
    } else if (n < FS_DINDIRECT_START) {
        int err = read_ptr(in->indirect, n - FS_INDIRECT_START, &ptr);
        if (err) return err;
    } else {
        uint64 i = n - FS_DINDIRECT_START;
        uint32 indirect;
        int err = read_ptr(in->dindirect, i / FS_PTRS_PER_BLOCK, &indirect);
        if (err) return err;
        err = read_ptr(indirect, i % FS_PTRS_PER_BLOCK, &ptr);
        if (err) return err;
    }

    *block = ptr;
    return 0;
}

int64 myfs_read(struct vnode* v, uint64 off, void* buf, uint64 n) {
    sleeplock_acquire(&volume.lock);
    int64 ret = blk_file_read(volume.dev, myfs_map, (void*)v, off, buf, n);
    sleeplock_release(&volume.lock);
    return ret;
}

// Record e in *err unless an error is already there.
static void keep_err(int* err, int e) {
    if (*err == 0) *err = e;
}

// Freeing order and failure rules: fs-design.md, Freeing.

// Frees blocks from the top down; on an I/O error, relists the rest.
//
//   p:       the live pointer array; the failed block and all below it are
//            put back here
//   old:     the blocks to free, by index (0 = none)
//   lo, hi:  the index range [lo, hi) to free
//   err:     the first error is recorded here
//   returns: true if any blocks were put back into p
static bool free_top_down(uint32* p, const uint32* old, uint64 lo, uint64 hi,
                          int* err) {
    bool kept = false;
    for (uint64 i = hi; i-- > lo;) {
        if (old[i] == 0) continue;
        if (kept) {
            p[i] = old[i];
            continue;
        }
        int e = free_block(old[i]);
        keep_err(err, e);
        // -EINVAL: not ours, so don't keep it.
        if (e == -EIO) {
            p[i] = old[i];
            kept = true;
        }
    }
    return kept;
}

// Drops the blocks free_top_down() relisted, when writing them back failed.
//
//   p:       the live pointer array; relisted entries are cleared, as on disk
//            (the topmost, whose free failed, is leaked; the rest are freed)
//   old:     the blocks free_top_down() was freeing
//   lo, hi:  the index range [lo, hi)
static void unlist(uint32* p, const uint32* old, uint64 lo, uint64 hi) {
    bool first = true;
    for (uint64 i = hi; i-- > lo;) {
        if (old[i] == 0 || p[i] != old[i]) continue;
        p[i] = 0;  // as on disk
        if (first || free_block(old[i]) != 0) {
            DEBUG(printf("[myfs] leaked block %u\r\n", old[i]));
        }
        first = false;
    }
}

// Frees a pointer block's entries from `start` on, top down.
//
//   blockno: the pointer block
//   start:   the first entry to free
//   depth:   0 if its entries are data blocks, 1 if they are indirect blocks
//   sub:     with depth 1, the first entry to free inside entry `start`
//            (that indirect block itself is kept unless sub is 0)
//   done:    set to whether everything from `start` on was freed
//   returns: 0, or the first error (-EIO, -ENOMEM, ...)
static int release_ptrs(uint32 blockno, uint64 start, int depth, uint64 sub,
                        bool* done) {
    *done = true;
    if (start >= FS_PTRS_PER_BLOCK) return 0;
    *done = false;
    struct buf* b = bread(volume.dev, blockno);
    if (b == nullptr) return -EIO;
    uint32* old = kalloc();  // the entries cleared here, to free
    if (old == nullptr) {
        brelse(b);
        return -ENOMEM;
    }
    uint32* p = (uint32*)b->data;
    int err = 0;
    bool stopped = false, changed = false, kept = false;

    for (uint64 i = start; i < FS_PTRS_PER_BLOCK; i++) old[i] = 0;
    for (uint64 i = FS_PTRS_PER_BLOCK; i-- > start;) {
        if (p[i] == 0) continue;
        if (depth == 1) {
            uint64 from = i == start ? sub : 0;
            bool inner_done;
            keep_err(&err, release_ptrs(p[i], from, 0, 0, &inner_done));
            if (!inner_done) {
                stopped = true;  // it and everything below it stay
                break;
            }
            if (from != 0) continue;  // still holds valid blocks
        }
        old[i] = p[i];
        p[i] = 0;
        changed = true;
    }

    if (changed && bwrite(b) != 0) {
        // Still listed on disk: put them back, and free none.
        for (uint64 i = start; i < FS_PTRS_PER_BLOCK; i++) {
            if (old[i] != 0) p[i] = old[i];
        }
        keep_err(&err, -EIO);
        kept = true;
    } else if (changed &&
               free_top_down(p, old, start, FS_PTRS_PER_BLOCK, &err)) {
        if (bwrite(b) == 0) {
            kept = true;
        } else {
            unlist(p, old, start, FS_PTRS_PER_BLOCK);
        }
    }

    *done = !stopped && !kept;
    kfree(old);
    brelse(b);
    return err;
}

// Frees v's blocks from file block k on, after writing v->size to disk.
//
//   v:       the file; v->size is already its new size
//   k:       the first file block to free
//   returns: 0, or the first error (blocks past the size may stay listed)
static int free_from(struct vnode* v, uint64 k) {
    enum { IND = FS_NDIRECT, DIND = FS_NDIRECT + 1, NSLOT = FS_NDIRECT + 2 };
    struct inode* in = vnode_private(v, struct inode);
    int err = 0;

    // Shrink the on-disk size first so freeing never makes holes.
    if (k < ceil_div(in->size, FS_BLOCK_SIZE) && myfs_write_vnode(v) != 0) {
        return -EIO;
    }

    // The inode's pointers in file order; old[] holds those to free.
    uint32 cur[NSLOT], old[NSLOT] = {0};
    memcpy(cur, in->direct, sizeof(in->direct));
    cur[IND] = in->indirect;
    cur[DIND] = in->dindirect;

    // Top down; stop at the first thing that stays.
    bool done = true;
    if (cur[DIND] != 0) {
        uint64 s = k > FS_DINDIRECT_START ? k - FS_DINDIRECT_START : 0;
        keep_err(&err, release_ptrs(cur[DIND], s / FS_PTRS_PER_BLOCK, 1,
                                    s % FS_PTRS_PER_BLOCK, &done));
        if (done && s == 0) old[DIND] = cur[DIND];
    }
    if (done && cur[IND] != 0) {
        uint64 start = k > FS_INDIRECT_START ? k - FS_INDIRECT_START : 0;
        keep_err(&err, release_ptrs(cur[IND], start, 0, 0, &done));
        if (done && start == 0) old[IND] = cur[IND];
    }
    if (done) {
        for (uint64 i = k; i < FS_NDIRECT; i++) old[i] = cur[i];
    }

    for (int i = 0; i < NSLOT; i++) {
        if (old[i] != 0) cur[i] = 0;
    }
    memcpy(in->direct, cur, sizeof(in->direct));
    in->indirect = cur[IND];
    in->dindirect = cur[DIND];

    if (myfs_write_vnode(v) != 0) {
        // Still listed in the inode on disk: put them back, free none.
        for (int i = 0; i < NSLOT; i++) {
            if (old[i] != 0) cur[i] = old[i];
        }
        keep_err(&err, -EIO);
    } else if (free_top_down(cur, old, 0, NSLOT, &err)) {
        memcpy(in->direct, cur, sizeof(in->direct));
        in->indirect = cur[IND];
        in->dindirect = cur[DIND];
        if (myfs_write_vnode(v) != 0) unlist(cur, old, 0, NSLOT);
    }
    memcpy(in->direct, cur, sizeof(in->direct));
    in->indirect = cur[IND];
    in->dindirect = cur[DIND];
    return err;
}

// Write to v (off <= v->size); partial-write rules in fs-design.md.
int64 myfs_write(struct vnode* v, uint64 off, const void* buf, uint64 n) {
    sleeplock_acquire(&volume.lock);
    int64 ret;
    const uint64 max = (uint64)FS_MAX_FILE_BLOCKS * FS_BLOCK_SIZE;
    if (off >= max) {
        ret = -EFBIG;
        goto out;
    }
    if (n > max - off) n = max - off;

    const uint64 old_size = v->size;
    int64 r = blk_file_write(volume.dev, myfs_map, (void*)v, off, buf, n);

    if (r > 0 && off + (uint64)r > old_size) {
        v->size = off + (uint64)r;
        if (myfs_write_vnode(v) != 0) {
            v->size = old_size;
            int err = free_from(v, ceil_div(old_size, FS_BLOCK_SIZE));
            if (err) {
                DEBUG(
                    printf("[myfs] write: could not free the blocks past "
                           "the end of inode %u: %d\r\n",
                           (uint32)v->ino, err));
            }
            ret = off < old_size ? (int64)(old_size - off) : -EIO;
            goto out;
        }
    }

    // Only a short write can leave blocks past the size.
    if (r < (int64)n) {
        int err = free_from(v, ceil_div(v->size, FS_BLOCK_SIZE));
        if (err) {
            DEBUG(
                printf("[myfs] write: cleanup after a short write of inode "
                       "%u failed: %d\r\n",
                       (uint32)v->ino, err));
        }
    }
    ret = r;
out:
    sleeplock_release(&volume.lock);
    return ret;
}

// Truncate v to 0; size 0 on disk is the commit point (fs-design.md).
int myfs_truncate(struct vnode* v) {
    sleeplock_acquire(&volume.lock);
    int ret;
    struct inode* in = vnode_private(v, struct inode);
    uint64 old_size = v->size;
    v->size = 0;
    int err = free_from(v, 0);
    if (err == 0) {
        ret = 0;
        goto out;
    }
    if (in->size != 0) {  // 0 never reached disk
        v->size = old_size;
        ret = err;
        goto out;
    }
    DEBUG(
        printf("[myfs] truncate: inode %u keeps blocks past its size: "
               "%d\r\n",
               (uint32)v->ino, err));
    ret = 0;
out:
    sleeplock_release(&volume.lock);
    return ret;
}

// Lookup helpers

// Searches one directory block for `name`.
//
//   blockno: the directory block (0 is a hole)
//   name:    the name to find
//   ino:     set to its inode number, if found
//   sz_left: bytes of the directory left to scan; decremented per entry
//   returns: 0 if found, -ENOENT if not in this block, or -EIO
static int myfs_lookup_block(uint32 blockno, const char* name, uint64* ino,
                             uint64* sz_left) {
    if (blockno == 0) return -EIO;
    struct buf* b = bread(volume.dev, blockno);
    if (!b) return -EIO;
    int ret = -ENOENT;
    for (size_t j = 0;
         j < FS_DIRENTS_PER_BLOCK && *sz_left >= sizeof(struct dir_entry);
         j++) {
        struct dir_entry* dent = (struct dir_entry*)b->data + j;
        *sz_left -= sizeof(struct dir_entry);
        if (dent->inode == 0) continue;  // null entry
        // name_size counts the NUL; check it before strcmp.
        if (dent->name_size == 0 || dent->name_size > FS_NAME_SIZE ||
            dent->name[dent->name_size - 1] != '\0') {
            ret = -EIO;
            break;
        }
        if (strcmp(name, (char*)dent->name) == 0) {
            *ino = dent->inode;
            ret = 0;
            break;
        }
    }
    brelse(b);
    return ret;
}

// Searches the directory blocks an indirect block lists for `name`.
//
//   blockno: the indirect block (0 is a hole)
//   name:    the name to find
//   ino:     set to its inode number, if found
//   sz_left: bytes of the directory left to scan; decremented per entry
//   returns: 0 if found, -ENOENT if not in these blocks, or -EIO
static int myfs_lookup_indir(uint32 blockno, const char* name, uint64* ino,
                             uint64* sz_left) {
    if (blockno == 0) return -EIO;
    struct buf* b = bread(volume.dev, blockno);
    if (!b) return -EIO;
    uint32* ents = (uint32*)b->data;
    int ret = -ENOENT;
    for (size_t i = 0; i < FS_PTRS_PER_BLOCK && *sz_left; i++) {
        ret = myfs_lookup_block(ents[i], name, ino, sz_left);
        if (ret != -ENOENT) break;
    }
    brelse(b);
    return ret;
}

int myfs_lookup(struct vnode* v, const char* name, uint64* ino) {
    sleeplock_acquire(&volume.lock);
    struct inode* in = vnode_private(v, struct inode);
    uint64 sz_left = in->size;
    int ret = -ENOENT;

    // Direct
    for (size_t i = 0; i < FS_NDIRECT && sz_left; i++) {
        ret = myfs_lookup_block(in->direct[i], name, ino, &sz_left);
        if (ret != -ENOENT) goto out;
    }

    // Indirect
    if (!sz_left) goto out;
    ret = myfs_lookup_indir(in->indirect, name, ino, &sz_left);
    if (ret != -ENOENT) goto out;

    // Double Indirect
    if (!sz_left) goto out;
    if (in->dindirect == 0) {
        ret = -EIO;
        goto out;
    }
    struct buf* b = bread(volume.dev, in->dindirect);
    if (!b) {
        ret = -EIO;
        goto out;
    }
    uint32* ents = (uint32*)b->data;
    for (size_t i = 0; i < FS_PTRS_PER_BLOCK && sz_left; i++) {
        ret = myfs_lookup_indir(ents[i], name, ino, &sz_left);
        if (ret != -ENOENT) break;
    }
    brelse(b);
out:
    sleeplock_release(&volume.lock);
    return ret;
}

// *cookie is a byte offset into dir; null entries are skipped.
int myfs_readdir(struct vnode* dir, uint64* cookie, struct vfs_dirent* d) {
    sleeplock_acquire(&volume.lock);
    int ret;
    struct inode* in = vnode_private(dir, struct inode);

    while (*cookie < in->size) {
        uint64 entno = *cookie / sizeof(struct dir_entry);
        uint64 blockno;
        int err = myfs_map(dir, entno / FS_DIRENTS_PER_BLOCK, false, &blockno);
        if (err) {
            ret = err;
            goto out;
        }
        struct buf* b = bread(volume.dev, blockno);
        if (!b) {
            ret = -EIO;
            goto out;
        }

        for (uint64 j = entno % FS_DIRENTS_PER_BLOCK;
             j < FS_DIRENTS_PER_BLOCK && *cookie < in->size; j++) {
            struct dir_entry* dent = (struct dir_entry*)b->data + j;
            *cookie += sizeof(struct dir_entry);
            if (dent->inode == 0) continue;  // null entry

            // name_size counts the NUL; check it is there.
            if (dent->name_size == 0 || dent->name_size > FS_NAME_SIZE ||
                dent->name[dent->name_size - 1] != '\0' ||
                (dent->type != T_FILE && dent->type != T_DIR)) {
                brelse(b);
                ret = -EIO;
                goto out;
            }
            d->ino = dent->inode;
            d->type = dent->type;              // same values as enum vtype
            d->namelen = dent->name_size - 1;  // vfs_dirent excludes the NUL
            memcpy(d->name, dent->name, dent->name_size);
            brelse(b);
            ret = 1;
            goto out;
        }
        brelse(b);
    }
    ret = 0;
out:
    sleeplock_release(&volume.lock);
    return ret;
}

// Finds a null entry in dir, or appends one.
//
//   dir:     the directory
//   blockno: set to the device block holding the entry
//   idx:     set to the entry's index within that block
//   grew:    set to whether dir grew (undo with undo_dir_grow())
//   returns: 0, -EFBIG if dir is as big as it can get, -ENOSPC, or -EIO
int myfs_alloc_dir_entry(struct vnode* dir, uint32* blockno, uint32* idx,
                         bool* grew) {
    struct inode* in = vnode_private(dir, struct inode);
    uint64 nents = dir->size / sizeof(struct dir_entry);
    *grew = false;

    // Reuse a null entry if there is one.
    for (uint64 e = 0; e < nents;) {
        uint64 blk;
        int err = myfs_map(dir, e / FS_DIRENTS_PER_BLOCK, false, &blk);
        if (err) return err;
        struct buf* b = bread(volume.dev, blk);
        if (b == nullptr) return -EIO;
        struct dir_entry* ents = (struct dir_entry*)b->data;
        for (uint64 j = e % FS_DIRENTS_PER_BLOCK;
             j < FS_DIRENTS_PER_BLOCK && e < nents; j++, e++) {
            if (ents[j].inode == 0) {
                *blockno = (uint32)blk;
                *idx = (uint32)j;
                brelse(b);
                return 0;
            }
        }
        brelse(b);
    }

    // None free: append one (map_alloc zeroes any new block).
    if (nents >= (uint64)FS_MAX_FILE_BLOCKS * FS_DIRENTS_PER_BLOCK) {
        return -EFBIG;
    }
    uint64 blk;
    int err = map_alloc(dir, in, nents / FS_DIRENTS_PER_BLOCK, &blk);
    if (err) return err;

    dir->size += sizeof(struct dir_entry);
    err = myfs_write_vnode(dir);
    if (err) {
        dir->size -= sizeof(struct dir_entry);
        if (nents % FS_DIRENTS_PER_BLOCK == 0) {
            // The block is new and now past the size: free it.
            int e = free_from(dir, ceil_div(dir->size, FS_BLOCK_SIZE));
            if (e) {
                DEBUG(
                    printf("[myfs] could not free the new block of dir "
                           "%u: %d\r\n",
                           (uint32)dir->ino, e));
            }
        }
        return err;
    }
    *blockno = (uint32)blk;
    *idx = (uint32)(nents % FS_DIRENTS_PER_BLOCK);
    *grew = true;
    return 0;
}

// Undoes myfs_alloc_dir_entry()'s growth; one attempt, leftovers allowed.
//
//   dir:     the directory that grew by one entry
static void undo_dir_grow(struct vnode* dir) {
    dir->size -= sizeof(struct dir_entry);
    if (myfs_write_vnode(dir) != 0) {
        dir->size += sizeof(struct dir_entry);
        DEBUG(printf("[myfs] dir %u keeps a null entry it grew\r\n",
                     (uint32)dir->ino));
        return;
    }
    if (dir->size % FS_BLOCK_SIZE == 0) {  // the entry started a new block
        int err = free_from(dir, dir->size / FS_BLOCK_SIZE);
        if (err) {
            DEBUG(printf("[myfs] dir %u keeps blocks past its size: %d\r\n",
                         (uint32)dir->ino, err));
        }
    }
}

// Fills in a directory entry.
//
//   d:       the entry
//   ino:     the inode it names
//   type:    that inode's type (T_FILE or T_DIR)
//   name:    its name; strlen(name) + 1 must fit in FS_NAME_SIZE
static void set_dir_entry(struct dir_entry* d, uint32 ino, uint8 type,
                          const char* name) {
    size_t n = strlen(name) + 1;  // name_size counts the NUL
    memset(d, 0, sizeof(*d));
    d->inode = ino;
    d->type = type;
    d->name_size = (uint8)n;
    memcpy(d->name, name, n);
}

// Create `name` in dir, all or nothing (fs-design.md).
int myfs_create(struct vnode* dir, const char* name, enum vtype type,
                uint64* ino) {
    sleeplock_acquire(&volume.lock);
    int err;
    if (strlen(name) + 1 > FS_NAME_SIZE) {
        err = -ENAMETOOLONG;
        goto out;
    }
    uint8 itype = (type == V_DIR) ? T_DIR : T_FILE;
    // The new dir's ".." would overflow dir's 16-bit nlink.
    if (itype == T_DIR && dir->nlink >= 0xFFFF) {
        err = -EFBIG;
        goto out;
    }

    // Reserve a slot in dir (may grow it).
    uint32 den_blk, den_idx;
    bool grew;
    err = myfs_alloc_dir_entry(dir, &den_blk, &den_idx, &grew);
    if (err) goto out;

    uint32 new_ino;
    err = alloc_inode(&new_ino);  // zeroed on disk
    if (err) goto fail_slot;

    // A new directory gets a block holding "." and "..".
    uint32 data_blk = 0;
    if (itype == T_DIR) {
        err = alloc_block(&data_blk);
        if (err) goto fail_inode_bit;
        struct buf* b = bclear(volume.dev, data_blk);
        if (!b) {
            err = -EIO;
            goto fail_block;
        }
        struct dir_entry* ents = (struct dir_entry*)b->data;
        set_dir_entry(&ents[0], new_ino, T_DIR, ".");
        set_dir_entry(&ents[1], (uint32)dir->ino, T_DIR, "..");
        err = bwrite(b);
        brelse(b);
        if (err) {
            err = -EIO;
            goto fail_block;
        }
    }

    // The inode itself.
    {
        struct inode in = {0};
        in.type = itype;
        if (itype == T_DIR) {
            in.nlink = 2;  // its entry in dir, and its own "."
            in.direct[0] = data_blk;
            in.size = 2 * sizeof(struct dir_entry);
        } else {
            in.nlink = 1;  // its entry in dir
        }
        // On failure the slot is still T_FREE, so only the bit needs clearing.
        err = write_inode(new_ino, &in);
        if (err) goto fail_block;
    }

    // The new directory's ".." links to dir.
    if (itype == T_DIR) {
        dir->nlink++;
        err = myfs_write_vnode(dir);
        if (err) {
            dir->nlink--;
            goto fail_inode_written;
        }
    }

    // Last, the entry in dir that makes it reachable.
    {
        struct buf* b = bread(volume.dev, den_blk);
        if (!b) {
            err = -EIO;
            goto fail_link;
        }
        set_dir_entry((struct dir_entry*)b->data + den_idx, new_ino, itype,
                      name);
        err = bwrite(b);
        if (err) {
            // Leave the slot null rather than half-written in the cache.
            ((struct dir_entry*)b->data + den_idx)->inode = 0;
            ((struct dir_entry*)b->data + den_idx)->type = T_FREE;
            brelse(b);
            err = -EIO;
            goto fail_link;
        }
        brelse(b);
    }

    *ino = new_ino;
    err = 0;
    goto out;

    // Rollback; failed undo steps leak and are logged.
fail_link:
    if (itype == T_DIR) {
        dir->nlink--;
        if (myfs_write_vnode(dir) != 0) {
            DEBUG(printf("[myfs] create: could not restore nlink of dir %u\r\n",
                         (uint32)dir->ino));
        }
    }
fail_inode_written:
    // Mark the inode T_FREE before freeing its block; if that fails both leak.
    {
        const struct inode zero = {0};
        if (write_inode(new_ino, &zero) != 0) {
            DEBUG(
                printf("[myfs] create: leaked inode %u (and its block "
                       "%u)\r\n",
                       new_ino, data_blk));
            goto fail_slot;
        }
    }
fail_block:
    if (data_blk != 0 && free_block(data_blk) != 0) {
        DEBUG(printf("[myfs] create: leaked block %u\r\n", data_blk));
    }
fail_inode_bit:
    // The slot is T_FREE on disk by now: clear its bit.
    if (free_bm(inode_bm_start(), new_ino, &volume.sb.inodes_free) != 0) {
        DEBUG(printf("[myfs] create: leaked inode %u\r\n", new_ino));
    }
fail_slot:
    if (grew) undo_dir_grow(dir);
out:
    sleeplock_release(&volume.lock);
    return err;
}

// Whether d's name is sound: name_size counts the NUL, and the NUL is there.
static bool dirent_name_ok(const struct dir_entry* d) {
    return d->name_size != 0 && d->name_size <= FS_NAME_SIZE &&
           d->name[d->name_size - 1] == '\0';
}

// A walk_dir() callback, called on each live entry.
//
//   ctx:     the context walk_dir() was given
//   d:       the entry
//   blockno: the device block holding it
//   idx:     its index within that block
//   returns: 0 to keep going, or nonzero to stop (walk_dir() returns it)
typedef int (*dirent_fn)(void* ctx, const struct dir_entry* d, uint32 blockno,
                         uint32 idx);

// Calls fn on each live entry of dir until it returns nonzero.
//
//   dir:     the directory
//   fn:      the callback
//   ctx:     passed to fn
//   returns: fn's nonzero result, 0 if it never stopped, or a negative error
//            (-EIO for an entry with a bad name)
static int walk_dir(struct vnode* dir, dirent_fn fn, void* ctx) {
    uint64 nents = dir->size / sizeof(struct dir_entry);
    for (uint64 e = 0; e < nents;) {
        uint64 blk;
        int err = myfs_map(dir, e / FS_DIRENTS_PER_BLOCK, false, &blk);
        if (err) return err;
        struct buf* b = bread(volume.dev, blk);
        if (b == nullptr) return -EIO;
        const struct dir_entry* ents = (const struct dir_entry*)b->data;
        int r = 0;
        for (uint64 j = e % FS_DIRENTS_PER_BLOCK;
             j < FS_DIRENTS_PER_BLOCK && e < nents && r == 0; j++, e++) {
            if (ents[j].inode == 0) continue;
            r = dirent_name_ok(&ents[j])
                    ? fn(ctx, &ents[j], (uint32)blk, (uint32)j)
                    : -EIO;
        }
        brelse(b);
        if (r != 0) return r;
    }
    return 0;
}

// find_cb()'s context: the name to find, and where it was found.
struct find_ctx {
    const char* name;
    uint32 blockno, idx;
    uint32 ino;
};

// find_entry()'s walk_dir() callback: stops at the entry named ctx->name.
static int find_cb(void* ctx, const struct dir_entry* d, uint32 blockno,
                   uint32 idx) {
    struct find_ctx* f = ctx;
    if (strcmp(f->name, (const char*)d->name) != 0) return 0;
    f->blockno = blockno;
    f->idx = idx;
    f->ino = d->inode;
    return 1;
}

// Finds `name`'s entry in dir.
//
//   dir:     the directory
//   name:    the name to find
//   blockno: set to the device block holding its entry
//   idx:     set to the entry's index within that block
//   ino:     set to the inode it names
//   returns: 0, -ENOENT, or -EIO
static int find_entry(struct vnode* dir, const char* name, uint32* blockno,
                      uint32* idx, uint32* ino) {
    struct find_ctx f = {.name = name};
    int r = walk_dir(dir, find_cb, &f);
    if (r < 0) return r;
    if (r == 0) return -ENOENT;
    *blockno = f.blockno;
    *idx = f.idx;
    *ino = f.ino;
    return 0;
}

// dir_empty()'s walk_dir() callback: stops at any entry but "." and "..".
static int nonempty_cb(void* ctx, const struct dir_entry* d, uint32 blockno,
                       uint32 idx) {
    (void)ctx, (void)blockno, (void)idx;
    const char* n = (const char*)d->name;
    return strcmp(n, ".") != 0 && strcmp(n, "..") != 0;
}

// Checks whether a directory holds only "." and "..".
//
//   dir:     the directory
//   returns: 0 if it does, -ENOTEMPTY if not, or -EIO
static int dir_empty(struct vnode* dir) {
    int r = walk_dir(dir, nonempty_cb, nullptr);
    return r > 0 ? -ENOTEMPTY : r;
}

// Nulls one directory entry; on failure the cached block is restored.
//
//   blockno: the device block holding it
//   idx:     its index within that block
//   returns: 0, or -EIO
static int clear_dir_entry(uint32 blockno, uint32 idx) {
    struct buf* b = bread(volume.dev, blockno);
    if (b == nullptr) return -EIO;
    struct dir_entry* d = (struct dir_entry*)b->data + idx;
    struct dir_entry old = *d;
    d->inode = 0;
    d->type = T_FREE;
    int err = bwrite(b);
    if (err) *d = old;
    brelse(b);
    return err == 0 ? 0 : -EIO;
}

// Remove `name` from dir and free v if that was its last link (fs-design.md).
int myfs_unlink(struct vnode* dir, const char* name, struct vnode* v) {
    sleeplock_acquire(&volume.lock);
    int ret;
    uint32 blk, idx, ino;
    int err = find_entry(dir, name, &blk, &idx, &ino);
    if (err) {
        ret = err;
        goto out;
    }
    if (ino != v->ino) {  // the VFS looked it up under dir's lock
        ret = -EIO;
        goto out;
    }
    if (v->type == V_DIR) {
        err = dir_empty(v);
        if (err) {
            ret = err;
            goto out;
        }
    }

    // nlink, then the entry; both undoable until the entry is gone.
    // A file another entry still names only loses a link.
    bool last = v->type == V_DIR || v->nlink <= 1;
    struct vnode* counted = v->type == V_DIR ? dir : (last ? nullptr : v);
    if (counted != nullptr) {
        counted->nlink--;
        if (myfs_write_vnode(counted) != 0) {
            counted->nlink++;
            ret = -EIO;
            goto out;
        }
    }
    err = clear_dir_entry(blk, idx);
    if (err) {
        if (counted != nullptr) {
            counted->nlink++;
            if (myfs_write_vnode(counted) != 0) {
                DEBUG(
                    printf("[myfs] unlink: could not restore nlink of "
                           "inode %u\r\n",
                           (uint32)counted->ino));
            }
        }
        ret = err;
        goto out;
    }
    if (!last) {
        ret = 0;
        goto out;
    }

    // Unreachable, so free_from needn't write size 0 first.
    struct inode* in = vnode_private(v, struct inode);
    v->size = 0;
    in->size = 0;
    err = free_from(v, 0);
    if (err) {
        DEBUG(printf("[myfs] unlink: leaked blocks of inode %u: %d\r\n",
                     (uint32)v->ino, err));
    }
    // Free the inode either way: blocks it still lists are lost already.
    err = free_inode((uint32)v->ino);
    if (err) {
        DEBUG(printf("[myfs] unlink: leaked inode %u: %d\r\n", (uint32)v->ino,
                     err));
    }
    ret = 0;
out:
    sleeplock_release(&volume.lock);
    return ret;
}

// Your file system's operations (Quests 3, 4, and 7). fs_init() mounts your
// file system on partition 2 as soon as `.mount` is set.
const struct fs_ops myfs_ops = {
    .name = "myfs",
    .mount = myfs_mount,
    .read_vnode = myfs_read_vnode,
    .lookup = myfs_lookup,
    .read = myfs_read,
    .write = myfs_write,
    .truncate = myfs_truncate,
    .readdir = myfs_readdir,
    .create = myfs_create,
    .unlink = myfs_unlink,
};
