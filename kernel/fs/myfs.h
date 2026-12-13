#ifndef __MY_FS_H
#define __MY_FS_H

#include "types.h"
#include "vfs.h"

// FS CONSTANTS
#define FS_BLOCK_SIZE 4096
#define FS_NAME_SIZE 250
#define FS_NDIRECT 11

#define FS_MAGIC 0x5346524E
#define FS_ROOT_INO 1
#define FS_BITS_PER_BLOCK (FS_BLOCK_SIZE * 8)
#define FS_PTRS_PER_BLOCK (FS_BLOCK_SIZE / sizeof(uint32))
#define FS_INODES_PER_BLOCK (FS_BLOCK_SIZE / sizeof(struct inode))
#define FS_DIRENTS_PER_BLOCK (FS_BLOCK_SIZE / sizeof(struct dir_entry))
// File block index where each level of the block tree starts.
#define FS_INDIRECT_START FS_NDIRECT
#define FS_DINDIRECT_START (FS_INDIRECT_START + FS_PTRS_PER_BLOCK)
#define FS_MAX_FILE_BLOCKS \
    (FS_DINDIRECT_START + FS_PTRS_PER_BLOCK * FS_PTRS_PER_BLOCK)

enum inode_type : uint8 {
    T_FREE = 0b00,
    T_FILE = 0b01,
    T_DIR = 0b10,
};

// FS STRUCTURES

struct superblock {
    uint32 magic;         // offset 0
    uint32 ninodes;       // offset 4
    uint32 ndata_blocks;  // offset 8
    uint32 ninode_bm;     // offset 12
    uint32 nblock_bm;     // offset 16
    uint32 inodes_free;   // offset 20
    uint32 blocks_free;   // offset 24
};

// what vnode-private stores
struct inode {
    uint16 type;                // T_FREE = 0b00, T_FILE = 0b01, T_DIR = 0b10
    uint16 nlink;               // how many directories refer to this Inode.
    uint32 direct[FS_NDIRECT];  // 11 direct blocks
    uint32 indirect;            // block containing 1024 data blocks
    uint32 dindirect;  // block containing 1024 indirect blocks, which each
                       // point to 1024 data blocks
    uint64 size;  // file size in bytes (must be uint64 to fit entire file size)
};

struct dir_entry {
    uint32 inode;
    uint8 type;
    uint8 name_size;
    uint8 name[FS_NAME_SIZE];
};

// what mount->fs stores;
struct myfs_mount {
    struct blkdev* dev;
    struct superblock sb;
    struct sleeplock lock;
};

_Static_assert(sizeof(struct dir_entry) == 256);
_Static_assert(sizeof(struct inode) == 64);
_Static_assert(sizeof(struct superblock) == 28);
_Static_assert(sizeof(struct inode) <= VNODE_PRIVATE_SIZE,
               "the inode copy must fit in a vnode");
// read_vnode copies the on-disk type straight into the vnode.
_Static_assert((int)T_FREE == (int)V_NONE && (int)T_FILE == (int)V_FILE &&
               (int)T_DIR == (int)V_DIR);

int myfs_mount(struct mount* mnt);
int myfs_read_vnode(struct vnode* v);
int myfs_write_vnode(struct vnode* v);
int myfs_lookup(struct vnode* dir, const char* name, uint64* ino);
int64 myfs_read(struct vnode* v, uint64 off, void* buf, uint64 n);
int64 myfs_write(struct vnode* v, uint64 off, const void* buf, uint64 n);
int myfs_truncate(struct vnode* v);
int myfs_readdir(struct vnode* dir, uint64* cookie, struct vfs_dirent* d);
int myfs_create(struct vnode* dir, const char* name, enum vtype type,
                uint64* ino);
int myfs_unlink(struct vnode* dir, const char* name, struct vnode* v);

#endif  // __MY_FS_H
