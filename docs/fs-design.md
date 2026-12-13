# FS Design 

## Parameters and Limits 
- Blocks of 4096 bytes, which matches page size. 
- Maximum file size of 1,049,611 blocks or 0x10040B000 bytes (4GiB + 4MiB + 44KiB)
- Maximum file name size of 250 bytes (including nul terminator)
- Maximum number of directory entries 0x10040B0
- There will be 1 inode for every 4 data blocks (16KiB), which is the same value used by ext4. This rounds up.  

## Disk Layout 
- The superblock will sit at block 0. 
- The inode bitmap will sit at block 1 and there will be 1 block of the bitmap for every 32,768 Inodes.  
- The block free bitmap will sit after the end of the Inode bitmap. There will be one block of bitmap for every 32,768 total blocks. 
- The Inode blocks will start after the end of block bitmap
- Calculating the number of data blocks and then Inode/bitmap blocks is a little bit nuanced. The following equation develops an estimate, from which an exact amount can be determined.
$$D \approx \dfrac{N - 1 - \frac{N}{32768}}{1 + \frac{1}{256} + \frac{1}{131072}}$$
Which simplifies to the following for integers 
$$ D = \lfloor\dfrac{(N-1) \cdot 131072 - 4N}{131589}\rfloor$$
The numerator represents the total number of blocks (minus the superblock and the number of blocks devoted to the block bitmap). 
The denominator then represents the number of blocks required per data block. 
- $1$ represents the data block itself. 
- $1/256$ represents the number of Inode blocks needed. 
- $1/131072$ represents the number of Inode bitmap blocks needed. 
Since this uses fractional blocks needed, it may underaccount for the number of non-data blocks needed. Therefore, when formatting the disk, it will compute the total blocks needed by the chosen $D$. Then, it decrement $D$ and recalculate total blocks needed until it fits in $N$. 
For a filesystem with 16,128 blocks (63MiB), this would be the breakdown, 
- 1 Superblock (Block 0) 
- 1 Inode bitmap (Block 1)
- 1 Data bitmap (Block 2)
- 63 Inode blocks (4,032 slots, 4,016 Inodes used) (Blocks 3-65)
- 16,062 Data blocks (Blocks 66-16127)

## The Superblock 
The superblock will sit in block zero of the partition. 
```
struct superblock {
    u32 magic; // offset 0
    u32 ninodes; // offset 4 
    u32 ndata_blocks;  // offset 8 
    u32 ninode_bm;  // offset 12: blocks in the inode bitmap
    u32 nblock_bm;  // offset 16: blocks in the block bitmap
    u32 inodes_free; // offset 20
    u32 blocks_free;  // offset 24
}
```
The inode table therefore starts at block `1 + ninode_bm + nblock_bm`.

## INodes
Inodes will have to store information about a particular entry, and thus will have to include information about the its data. 
This will include, 
- Type (directory, file, null/free)
- Number of links (references in directories)
- IDs of the Inode's corresponding data blocks (direct, indirect, and double indirect)
- The inodes will therefore have a size of 64 bytes. 
```
struct inode {
    u16 type; // T_FREE = 0b00, T_FILE = 0b01, T_DIR = 0b10
    u16 nlink; // how many directory enteries refer to this Inode.
    u32 direct[11]; // 11 direct blocks
    u32 indirect; // block containing 1024 data blocks 
    u32 dindirect; // block containing 1024 indirect blocks, which each point to 1024 data blocks 
    u64 size; // file size in bytes (must be u64 to fit entire file size). For a directory this stores the total entry size in bytes. 
}; 
```
### Inode Details 
- All block pointers are absolute values, starting from the zero. A zero value in this context means unused.
- Inodes are stored on disk after the two bitmaps.
- Inode zero is never used (it is used by directories to represent a null entry). 
- Inode 1 is used for the root directory.
- Indirect and double indirect blocks only exist once needed, so they may be 0. 
- Inodes of files must not have holes in between valid data entries. This means that every pointer before the last valid data block pointer must be nonzero. 
- The data of the inodes is stored in blocks between the bitmaps and the data blocks. 
- Inodes on disk are the absolute truth, so if an update fails, but say a new block is allocated, this is invalid.  

## Free Space 
The availability of blocks (data and otherwise) and Inodes is tracked in two bitmaps, as described below. 
- Both bitmaps are zero indexed 
- The inode bitmap starts from the first inode in the inode blocks.
- The block bitmap starts from the superblock. 
- The nth bit in both bitmaps (least signifigant bit ordering) represents either the nth block or the nth inode from the start. 
- If that bit is set to zero, the block or inode is not in use, and may be allocated. 
- Upon initialization, all bits are set (to 1) for blocks and inodes which are physically not present or unusable or which are in use (counts metadata/superblock). 
- The bitmaps must always be able to represent every physical block/inode, but may have space more more than are present (due to rounding)

### Corruption/Leak Protection 
All operations which interact with writing to the disk pose the potential for leaks. This is how the filesystem addresses them. 
- Each operation has a point of visibility, where the new/removed item is visibile/no longer visibile. 
- If an operation fails before the point of visibility, its work is undone safely. 
- If this undo fails, blocks or inodes may leak, but there is no corruption. 
- After that point the operation reports success. If cleanup after this point fails, nothing must be corrupted. 
- That also raises the potential of leaks, this is how I addressed them. 

| Operation | Visiblility Point | Work after visibility |
| :---: | :---: | :---: |
| create | writing entry | nothing |
| write | writing new size | attempted cleanup; failure keeps invalid enteries past size (no leak). If re-listing fails, potential for leak (logged) |
| truncate | writing size 0 | freeing, puts back after failure (no leak). If this fails potential for leak (logged) |
| unlink | removing the entry | freeing the blocks/inode of the entry with leak potential (logged) | 

### Freeing 
- A block is freed only after after every pointer to it is changed to nul. 
- If an any block being freed is within the size of the inode, the size is changed first to prevent holes. 
- Blocks are freed from the end of a file downwards. Freeing stops at the first block where this fails. 
- A block leaks only if freeing it, then re-listing fails. 

## Directories 
A directory block consists of 16 enteries which contain, 
- The Inode ID of the entry 
- The type of the Inode (Free/File/Directory)
- The name of the entry + the size of the name
This will be formatted as, 
```
struct dir_entry {
    u32 inode;
    u8 type; // T_FREE = 0b00, T_FILE = 0b01, T_DIR = 0b10 
    u8 name_size; // counts null  
    u8 name[250]; 
}
```
### Directory Rules
- Link count is a 16-bit field, so directories are roughly limited to $2^16 - 1 - 2$ subdirectories.
- Since INodes have a maximum of 1,049,611 data blocks, directories have a maximum 16,793,776 (0x10040B0) entries. 
- Two enteries reserved for `.` and `..` which refer to itself and its parent. They are in entries 0 and 1 respectively. 
- Root's `..` points to itself. 
- An entry with inode 0 is interpreted as null, and thus not an entry. 
- Size in a directory Inode is the number of bytes of enteries the directory has.
- If an entry is removed, size is not decremented, as there may be bytes used after it.  
- The OS or other FS operator may at discression shift or compact enteries to remove holes created this way. 

## Link Counts 
Links count the number of directories that contain a reference to this Inode. This has a different effective meaning depending on the type of file. 
- For a file, it generally refers to how many directories contain this file. 
- For a directory, it generally refers to $2 + n$, where $n$ is the number of subdirectories the node has. (The other 2 beings its parent and itself via `.`)

## Invariants 
- The free counts in the superblock always match the number of free blocks in the bitmap (other than double during double failure)
- There are always enough enteries in both bitmaps to support the number of Inodes and data blocks defined in the filesystem 
- If a partition is not divisible by the block size, the filesystem will round down the number of available blocks. 
- All values are recorded little-endian
- A `dir_entry` should only have inode of 0 iff its type is 0b00.
- An inode with type `T_FREE` may have any other enteries, but they are meaningless.
- On initial allocation of a file, all direct data blocks are contiguous, followed by the indirect block, then all of the blocks the indirect block points to. After this will sit the double-indirect block. Then the original system repeats, with one indirect block followed by the data blocks it points to. (Once created, the filesystem makes no gaurantees about this ordering, and it can be edited by the OS to reduce fragmentation.)
- Two Inodes can never point to the same data block. 
- Two directory enteries can never have the same name.
- Nlink in an Inode must refer directly to how many directories have links to that Inode. 
- If an Inode and its corresponding blocks are marked in use by the bitmaps, they must be reachable from root. 
- An Inode has at least $n := \lceil size/4096\rceil$ data blocks, however only the first $n$ contain valid data. 
- Every block ptr position below an Inode's last valid data ptr must be nonzero. 
- Every directory has a `..` and `.` entries.
- An Inode marked `T_FREE` must be free in the bitmap and vice versa.
- Writes that fail part of the way through, should complete as much as they can then report partial success.
- Reads should not change the state of data on disk.
- Compound operations, such as creating a new file and adding it as a directory entry should only complete if both parts succeed. 
