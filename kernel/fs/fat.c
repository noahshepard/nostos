#include "fs/fat.h"

#include "fs/blk.h"
#include "printf.h"
#include "sleeplock.h"
#include "utils.h"

// ---------------------------------------------------------------------------
// The on-disk format
//
// A FAT32 volume is, in order:
//
//   reserved sectors   the boot sector (sector 0), with the BIOS Parameter
//                      Block (BPB) that describes the volume; the FSInfo
//                      sector; a backup of both.
//   FAT 1, FAT 2, ...  the File Allocation Table, in (usually) two copies:
//                      one 32-bit entry per cluster, holding the number of
//                      the next cluster in the same file, FAT_EOC at the end
//                      of a file, or 0 if the cluster is free.
//   data area          clusters 2, 3, 4, ...: the contents of every file
//                      and directory, including the root directory.
//
// A directory is a file of 32-byte entries (struct fat_dirent), each giving
// a name, attributes, the first cluster, and the size of one file or
// subdirectory. Long names are stored in extra entries just before it.
// ---------------------------------------------------------------------------

// Byte offsets of the BPB fields that we use, in sector 0.
#define BPB_BYTS_PER_SEC 11  // 16 bits
#define BPB_SEC_PER_CLUS 13  // 8 bits
#define BPB_RSVD_SEC_CNT 14  // 16 bits
#define BPB_NUM_FATS 16      // 8 bits
#define BPB_ROOT_ENT_CNT 17  // 16 bits; 0 on FAT32
#define BPB_TOT_SEC16 19     // 16 bits
#define BPB_FAT_SZ16 22      // 16 bits; 0 on FAT32
#define BPB_TOT_SEC32 32     // 32 bits
#define BPB_FAT_SZ32 36      // 32 bits
#define BPB_FS_VER 42        // 16 bits
#define BPB_ROOT_CLUS 44     // 32 bits
#define BPB_FS_INFO 48       // 16 bits
#define BS_VOL_LAB 71        // 11 bytes

// The FSInfo sector: how many clusters are free, and where to start
// looking for one. Only a hint (0xFFFFFFFF means "unknown"), but other
// systems' fsck complains if it is wrong, so we keep it right.
#define FSI_LEAD_SIG 0x41615252
#define FSI_STRUC_SIG 0x61417272
#define FSI_STRUC_SIG_OFFSET 484
#define FSI_FREE_COUNT 488
#define FSI_NXT_FREE 492

// FAT entries have 28 bits; the top 4 are reserved and must be kept.
#define FAT_MASK 0x0FFFFFFFu
#define FAT_FREE 0
#define FAT_EOC 0x0FFFFFF8u  // this or more: the end of a chain
#define FAT_EOC_MARK 0x0FFFFFFFu

struct fat_dirent {
    uint8 name[11];  // 8.3, upper case, padded with spaces: "README  TXT"
    uint8 attr;      // ATTR_*
    uint8 ntres;     // NT_LOWER_*: show the name in lower case
    uint8 crt_time_tenth;
    uint16 crt_time;
    uint16 crt_date;
    uint16 lst_acc_date;
    uint16 fst_clus_hi;  // first cluster, high 16 bits
    uint16 wrt_time;
    uint16 wrt_date;
    uint16 fst_clus_lo;  // first cluster, low 16 bits
    uint32 file_size;    // in bytes; 0 for a directory
};
_Static_assert(sizeof(struct fat_dirent) == 32, "a FAT entry is 32 bytes");

#define ATTR_VOLUME_ID 0x08
#define ATTR_DIRECTORY 0x10
#define ATTR_ARCHIVE 0x20
#define ATTR_LONG_NAME 0x0F  // all of read-only, hidden, system, volume
#define ATTR_LONG_NAME_MASK 0x3F

#define NAME_END 0x00       // name[0]: this entry and all after it are free
#define NAME_FREE 0xE5      // name[0]: this entry is free (deleted)
#define NAME_KANJI_E5 0x05  // name[0]: the name really starts with 0xE5

#define NT_LOWER_BASE 0x08
#define NT_LOWER_EXT 0x10

#define LFN_LAST 0x40  // in the first byte of the last long name entry
#define LFN_CHARS 13   // UCS-2 characters per long name entry
#define LFN_MAX_ENTRIES 20

#define ENTRIES_PER_SECTOR (BLK_SECTOR_SIZE / sizeof(struct fat_dirent))

// Every date we write: 2026-01-01 (year since 1980, month, day).
#define FAT_DATE ((2026 - 1980) << 9 | 1 << 5 | 1)

// ---------------------------------------------------------------------------
// In memory
// ---------------------------------------------------------------------------

// The mounted volume. One at a time is all we need.
struct fat_fs {
    struct blkdev* dev;
    uint32 sec_per_clus;
    uint32 cluster_size;  // in bytes
    uint32 rsvd;          // sectors before the first FAT
    uint32 nfats;
    uint32 fat_sz;      // sectors per FAT
    uint32 data_start;  // the first sector of cluster 2
    uint32 nclusters;   // clusters 2 to nclusters + 1 exist
    uint32 root_cluster;
    uint32 fsinfo;      // sector of the FSInfo sector
    uint32 next_free;   // where to start looking for a free cluster
    bool free_known;    // FSInfo had a free count, which we keep up to date:
    uint32 free;        //   this one
    bool fsinfo_dirty;  // free or next_free changed since we wrote FSInfo
    // Held for the whole of every operation, so that only one process at a
    // time changes the FAT, FSInfo, or a directory.
    struct sleeplock lock;
};
static struct fat_fs volume;

// Our part of each vnode.
//
// A FAT file has no inode: everything about it is in its directory entry.
// So a file's ino is where that entry is, sector * 16 + slot, which stays
// the same for as long as the file exists. A directory's ino is its first
// cluster, tagged with DIR_INO_TAG: every directory has a first cluster
// (it holds "." and ".."), which never changes, and the ".." entry in each
// directory records exactly that for its parent -- so we can turn ".." into
// an ino. The root directory, which has no entry at all, is no exception.
struct fat_vnode {
    uint32 first_cluster;  // 0 for an empty file
    uint32 dirent_sector;  // where its directory entry is
    uint32 dirent_slot;
    // The last cluster we looked up, so that reading or writing a file from
    // start to end does not follow the chain from its start every time.
    uint32 hint_index;    // the hint_index-th cluster of the file ...
    uint32 hint_cluster;  // ... is this one (0: no hint)
};
_Static_assert(sizeof(struct fat_vnode) <= VNODE_PRIVATE_SIZE,
               "struct fat_vnode must fit in a vnode");

#define DIR_INO_TAG (1ULL << 62)

static uint64 dir_ino(uint32 cluster) {
    return DIR_INO_TAG | cluster;
}

static bool is_dir_ino(uint64 ino) {
    return (ino & DIR_INO_TAG) != 0;
}

static struct fat_vnode* fv(struct vnode* v) {
    return vnode_private(v, struct fat_vnode);
}

static struct fat_fs* fs_of(struct vnode* v) {
    return (struct fat_fs*)v->mnt->fs;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static uint16 le16(const uint8* p) {
    return (uint16)(p[0] | p[1] << 8);
}

static uint32 le32(const uint8* p) {
    return (uint32)p[0] | (uint32)p[1] << 8 | (uint32)p[2] << 16 |
           (uint32)p[3] << 24;
}

static void put_le32(uint8* p, uint32 v) {
    p[0] = (uint8)v;
    p[1] = (uint8)(v >> 8);
    p[2] = (uint8)(v >> 16);
    p[3] = (uint8)(v >> 24);
}

static char to_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static char to_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

// FAT names are case-insensitive.
static bool name_eq(const char* a, const char* b) {
    while (*a != '\0' && to_upper(*a) == to_upper(*b)) {
        a++;
        b++;
    }
    return to_upper(*a) == to_upper(*b);
}

static bool valid_cluster(struct fat_fs* fs, uint32 c) {
    return c >= 2 && c < fs->nclusters + 2;
}

static uint32 cluster_sector(struct fat_fs* fs, uint32 c) {
    return fs->data_start + (c - 2) * fs->sec_per_clus;
}

// ---------------------------------------------------------------------------
// The FAT: clusters and chains
// ---------------------------------------------------------------------------

static int fat_get(struct fat_fs* fs, uint32 c, uint32* next) {
    uint32 off = c * 4;
    struct buf* b = bread(fs->dev, fs->rsvd + off / BLK_SECTOR_SIZE);
    if (b == nullptr) {
        return -EIO;
    }
    *next = le32(b->data + off % BLK_SECTOR_SIZE) & FAT_MASK;
    brelse(b);
    return 0;
}

// Set the entry for cluster c, in every copy of the FAT.
static int fat_set(struct fat_fs* fs, uint32 c, uint32 value) {
    uint32 off = c * 4;
    for (uint32 i = 0; i < fs->nfats; i++) {
        struct buf* b =
            bread(fs->dev, fs->rsvd + i * fs->fat_sz + off / BLK_SECTOR_SIZE);
        if (b == nullptr) {
            return -EIO;
        }
        uint8* p = b->data + off % BLK_SECTOR_SIZE;
        put_le32(p, (le32(p) & ~FAT_MASK) | (value & FAT_MASK));
        int err = bwrite(b);
        brelse(b);
        if (err != 0) {
            return -EIO;
        }
    }
    return 0;
}

// Write the free cluster count and the next free cluster to FSInfo, if
// they changed. Every operation that allocates or frees clusters calls this
// at its end.
static int fsinfo_sync(struct fat_fs* fs) {
    if (!fs->fsinfo_dirty) {
        return 0;
    }
    fs->fsinfo_dirty = false;
    struct buf* b = bread(fs->dev, fs->fsinfo);
    if (b == nullptr) {
        return -EIO;
    }
    put_le32(b->data + FSI_FREE_COUNT, fs->free);
    put_le32(b->data + FSI_NXT_FREE, fs->next_free);
    int err = bwrite(b);
    brelse(b);
    return err != 0 ? -EIO : 0;
}

// Fill cluster c with zeros.
static int zero_cluster(struct fat_fs* fs, uint32 c) {
    for (uint32 i = 0; i < fs->sec_per_clus; i++) {
        struct buf* b = bclear(fs->dev, cluster_sector(fs, c) + i);
        if (b == nullptr) {
            return -EIO;
        }
        int err = bwrite(b);
        brelse(b);
        if (err != 0) {
            return -EIO;
        }
    }
    return 0;
}

// Allocate a free cluster, filled with zeros if `zero`, and append it to
// the chain that ends in cluster `prev` (or start a new chain, if prev is
// 0). Returns it in *out.
static int alloc_cluster(struct fat_fs* fs, uint32 prev, bool zero,
                         uint32* out) {
    int err;
    for (uint32 i = 0; i < fs->nclusters; i++) {
        uint32 c = 2 + (fs->next_free - 2 + i) % fs->nclusters;
        uint32 entry;
        if ((err = fat_get(fs, c, &entry)) != 0) {
            return err;
        }
        if (entry != FAT_FREE) {
            continue;
        }
        // Mark it as the end of a chain before linking it in: if we crash in
        // between, we lose a cluster, rather than having a chain that leads
        // into a cluster that is free.
        if ((zero && (err = zero_cluster(fs, c)) != 0) ||
            (err = fat_set(fs, c, FAT_EOC_MARK)) != 0 ||
            (prev != 0 && (err = fat_set(fs, prev, c)) != 0)) {
            return err;
        }
        fs->next_free = c + 1 < fs->nclusters + 2 ? c + 1 : 2;
        fs->free--;
        fs->fsinfo_dirty = fs->free_known;
        *out = c;
        return 0;
    }
    return -ENOSPC;
}

// Free the chain of clusters that starts at c.
static int free_chain(struct fat_fs* fs, uint32 c) {
    int err = 0;
    while (err == 0 && valid_cluster(fs, c)) {
        uint32 next;
        if ((err = fat_get(fs, c, &next)) == 0 &&
            (err = fat_set(fs, c, FAT_FREE)) == 0) {
            fs->free++;
            fs->fsinfo_dirty = fs->free_known;
        }
        c = next;
    }
    return err;
}

// The index-th cluster of file (or directory) v, in *out, or 0 if v has
// fewer clusters -- unless `extend`, in which case we allocate clusters to
// make it long enough (zeroed ones, for a directory). Changes
// fv(v)->first_cluster if v had none; the caller must then update v's
// directory entry.
static int cluster_at(struct vnode* v, uint32 index, bool extend, uint32* out) {
    struct fat_fs* fs = fs_of(v);
    struct fat_vnode* f = fv(v);
    bool zero = v->type == V_DIR;
    int err;
    if (f->first_cluster == 0) {
        if (!extend) {
            *out = 0;
            return 0;
        }
        if ((err = alloc_cluster(fs, 0, zero, &f->first_cluster)) != 0) {
            return err;
        }
    }
    uint32 c = f->first_cluster;
    uint32 i = 0;
    if (f->hint_cluster != 0 && f->hint_index <= index) {
        c = f->hint_cluster;
        i = f->hint_index;
    }
    while (i < index) {
        uint32 next;
        if ((err = fat_get(fs, c, &next)) != 0) {
            return err;
        }
        if (next >= FAT_EOC) {
            if (!extend) {
                *out = 0;
                return 0;
            }
            if ((err = alloc_cluster(fs, c, zero, &next)) != 0) {
                return err;
            }
        } else if (!valid_cluster(fs, next)) {
            return -EIO;  // a broken chain
        }
        c = next;
        i++;
    }
    f->hint_index = index;
    f->hint_cluster = c;
    *out = c;
    return 0;
}

// ---------------------------------------------------------------------------
// Directory entries
// ---------------------------------------------------------------------------

// The sector that holds entry number `index` of directory `dir`, growing
// the directory by a cluster if `extend`. -ENOENT if the directory ends
// before that entry.
static int entry_sector(struct vnode* dir, uint32 index, bool extend,
                        uint32* sector) {
    struct fat_fs* fs = fs_of(dir);
    uint32 per_cluster = fs->cluster_size / sizeof(struct fat_dirent);
    uint32 c;
    int err = cluster_at(dir, index / per_cluster, extend, &c);
    if (err != 0) {
        return err;
    }
    if (c == 0) {
        return -ENOENT;
    }
    *sector =
        cluster_sector(fs, c) + (index % per_cluster) / ENTRIES_PER_SECTOR;
    return 0;
}

static int read_entry(struct vnode* dir, uint32 index, uint8 raw[32],
                      uint32* sector) {
    int err = entry_sector(dir, index, false, sector);
    if (err != 0) {
        return err;
    }
    struct buf* b = bread(fs_of(dir)->dev, *sector);
    if (b == nullptr) {
        return -EIO;
    }
    memcpy(raw, b->data + (index % ENTRIES_PER_SECTOR) * 32, 32);
    brelse(b);
    return 0;
}

// Set the first byte of the name in entry `index` of `dir` (to NAME_FREE).
static int mark_entry(struct vnode* dir, uint32 index, uint8 first) {
    uint32 sector;
    int err = entry_sector(dir, index, false, &sector);
    if (err != 0) {
        return err;
    }
    struct buf* b = bread(fs_of(dir)->dev, sector);
    if (b == nullptr) {
        return -EIO;
    }
    b->data[(index % ENTRIES_PER_SECTOR) * 32] = first;
    err = bwrite(b);
    brelse(b);
    return err != 0 ? -EIO : 0;
}

// "README  TXT" -> "README.TXT", or "readme.txt" if the entry says so.
static void short_name(const uint8 raw[32], char* out) {
    uint8 ntres = raw[12];
    int n = 0;
    for (int i = 0; i < 11; i++) {
        if (i == 8 && raw[8] != ' ') {
            out[n++] = '.';
        }
        char c = (char)raw[i];
        if (c == ' ') {
            continue;
        }
        if (i == 0 && raw[0] == NAME_KANJI_E5) {
            c = (char)0xE5;
        }
        if ((uint8)c >= 0x80) {
            c = '?';  // we only do ASCII
        } else if ((i < 8 && (ntres & NT_LOWER_BASE)) ||
                   (i >= 8 && (ntres & NT_LOWER_EXT))) {
            c = to_lower(c);
        }
        out[n++] = c;
    }
    out[n] = '\0';
}

static uint8 sfn_checksum(const uint8 raw[11]) {
    uint8 sum = 0;
    for (int i = 0; i < 11; i++) {
        sum = (uint8)(((sum & 1) << 7) + (sum >> 1) + raw[i]);
    }
    return sum;
}

// A long name, as we collect it from the entries before a short entry.
// They come last part first: the entry with LFN_LAST holds characters
// 13 * (n - 1) to 13 * n - 1, the one after it the 13 before those, and so
// on, down to the entry with number 1, just before the short entry.
struct long_name {
    bool ok;       // the entries so far fit together
    uint8 sum;     // the checksum of the short name they belong to
    int next;      // the number we expect on the next entry
    uint32 first;  // the index of the first of them
    char name[LFN_MAX_ENTRIES * LFN_CHARS + 1];
};

static void add_long_entry(struct long_name* ln, const uint8 raw[32],
                           uint32 index) {
    static const uint8 offsets[LFN_CHARS] = {1,  3,  5,  7,  9,  14, 16,
                                             18, 20, 22, 24, 28, 30};
    int ord = raw[0] & 0x1F;
    if (raw[0] & LFN_LAST) {
        ln->ok = ord >= 1 && ord <= LFN_MAX_ENTRIES;
        ln->sum = raw[13];
        ln->next = ord;
        ln->first = index;
        if (ln->ok) {
            ln->name[ord * LFN_CHARS] = '\0';
        }
    } else if (!ln->ok || ord != ln->next || raw[13] != ln->sum) {
        ln->ok = false;
    }
    if (!ln->ok) {
        return;
    }
    for (int j = 0; j < LFN_CHARS; j++) {
        uint16 u = le16(raw + offsets[j]);
        char c = u == 0 || u == 0xFFFF ? '\0' : u < 0x80 ? (char)u : '?';
        ln->name[(ord - 1) * LFN_CHARS + j] = c;
    }
    ln->next = ord - 1;
}

// What scan() finds: one file or directory, and where its entries are.
struct found {
    char name[VFS_NAME_MAX + 1];  // its long name if it has one
    uint8 raw[32];                // its (short) entry
    uint32 index;                 // the short entry's index
    uint32 first;                 // the index of its first long name entry
    uint32 sector;                // where the short entry is
};

// The next file or directory in `dir` at or after entry *pos, skipping
// free entries and the volume label. Moves *pos past it. Returns 1 if it
// found one, 0 at the end of the directory.
static int scan(struct vnode* dir, uint32* pos, struct found* f) {
    struct long_name ln;
    ln.ok = false;
    for (;;) {
        uint8 raw[32];
        uint32 sector;
        int err = read_entry(dir, *pos, raw, &sector);
        if (err == -ENOENT) {
            return 0;  // the last cluster of the directory is full
        }
        if (err != 0) {
            return err;
        }
        uint32 index = (*pos)++;
        if (raw[0] == NAME_END) {
            (*pos)--;  // stay at the end
            return 0;
        }
        if (raw[0] == NAME_FREE) {
            ln.ok = false;
            continue;
        }
        if ((raw[11] & ATTR_LONG_NAME_MASK) == ATTR_LONG_NAME) {
            add_long_entry(&ln, raw, index);
            continue;
        }
        if (raw[11] & ATTR_VOLUME_ID) {
            ln.ok = false;
            continue;
        }
        // A short entry: a file or a directory.
        memcpy(f->raw, raw, 32);
        f->index = index;
        f->sector = sector;
        uint32 len = 0;
        if (ln.ok && ln.next == 0 && ln.sum == sfn_checksum(raw)) {
            while (ln.name[len] != '\0') {
                len++;
            }
        }
        if (len > 0 && len <= VFS_NAME_MAX) {
            memcpy(f->name, ln.name, len + 1);
            f->first = ln.first;
        } else {
            short_name(raw, f->name);
            f->first = index;
        }
        return 1;
    }
}

// Find `name` in `dir`, by its long or its short name.
static int find(struct vnode* dir, const char* name, struct found* f) {
    uint32 pos = 0;
    int r;
    while ((r = scan(dir, &pos, f)) == 1) {
        char sfn[13];
        short_name(f->raw, sfn);
        if (name_eq(name, f->name) || name_eq(name, sfn)) {
            return 0;
        }
    }
    return r < 0 ? r : -ENOENT;
}

static uint32 entry_cluster(const struct fat_dirent* e) {
    return (uint32)e->fst_clus_hi << 16 | e->fst_clus_lo;
}

// Write v's first cluster and size back to its directory entry.
static int update_entry(struct vnode* v) {
    if (is_dir_ino(v->ino)) {
        return 0;  // a directory's entry never changes (and the root has none)
    }
    struct fat_vnode* f = fv(v);
    struct buf* b = bread(fs_of(v)->dev, f->dirent_sector);
    if (b == nullptr) {
        return -EIO;
    }
    struct fat_dirent* e = (struct fat_dirent*)(b->data + f->dirent_slot * 32);
    e->fst_clus_hi = (uint16)(f->first_cluster >> 16);
    e->fst_clus_lo = (uint16)f->first_cluster;
    if (v->type == V_FILE) {
        e->file_size = (uint32)v->size;
        e->attr |= ATTR_ARCHIVE;  // "changed since the last backup"
    }
    e->wrt_date = FAT_DATE;
    e->wrt_time = 0;
    e->lst_acc_date = FAT_DATE;
    int err = bwrite(b);
    brelse(b);
    return err != 0 ? -EIO : 0;
}

// The 8.3 entry name for `name`, and the flags that make it display in
// lower case: "notes.txt" -> "NOTES   TXT" with both flags. Returns -EINVAL
// if `name` is not an 8.3 name, or mixes upper and lower case in one part.
static int make_short_name(const char* name, uint8 sfn[11], uint8* ntres) {
    static const char ok[] = "!#$%&'()-@^_`{}~";
    memset(sfn, ' ', 11);
    *ntres = 0;
    int dot = -1;
    int len = 0;
    for (; name[len] != '\0'; len++) {
        if (name[len] == '.') {
            if (dot >= 0) {
                return -EINVAL;  // two dots
            }
            dot = len;
        }
    }
    int base_len = dot < 0 ? len : dot;
    int ext_len = dot < 0 ? 0 : len - dot - 1;
    if (base_len < 1 || base_len > 8 || ext_len > 3 || (dot >= 0 && !ext_len)) {
        return -EINVAL;
    }
    for (int part = 0; part < 2; part++) {
        const char* s = part == 0 ? name : name + dot + 1;
        int n = part == 0 ? base_len : ext_len;
        bool upper = false, lower = false;
        for (int i = 0; i < n; i++) {
            char c = s[i];
            bool special = false;
            for (const char* k = ok; *k != '\0'; k++) {
                special |= c == *k;
            }
            if (c >= 'a' && c <= 'z') {
                lower = true;
            } else if (c >= 'A' && c <= 'Z') {
                upper = true;
            } else if (!(c >= '0' && c <= '9') && !special) {
                return -EINVAL;
            }
            sfn[(part == 0 ? 0 : 8) + i] = (uint8)to_upper(c);
        }
        if (upper && lower) {
            return -EINVAL;  // mixed case needs a long name, which we do not
                             // make
        }
        if (lower) {
            *ntres |= part == 0 ? NT_LOWER_BASE : NT_LOWER_EXT;
        }
    }
    return 0;
}

static void make_entry(struct fat_dirent* e, const uint8 sfn[11], uint8 attr,
                       uint8 ntres, uint32 cluster) {
    memset(e, 0, sizeof(*e));
    memcpy(e->name, sfn, 11);
    e->attr = attr;
    e->ntres = ntres;
    e->crt_date = FAT_DATE;
    e->lst_acc_date = FAT_DATE;
    e->wrt_date = FAT_DATE;
    e->fst_clus_hi = (uint16)(cluster >> 16);
    e->fst_clus_lo = (uint16)cluster;
}

// ---------------------------------------------------------------------------
// The operations
// ---------------------------------------------------------------------------

static int fat_mount(struct mount* m) {
    struct fat_fs* fs = &volume;
    if (fs->dev != nullptr) {
        return -EBUSY;  // one FAT volume at a time
    }
    if (blk_set_block_size(m->dev, BLK_SECTOR_SIZE) != 0) {
        return -EINVAL;
    }
    struct buf* b = bread(m->dev, 0);
    if (b == nullptr) {
        return -EIO;
    }
    const uint8* d = b->data;
    uint32 bytes_per_sec = le16(d + BPB_BYTS_PER_SEC);
    uint32 tot_sec = le16(d + BPB_TOT_SEC16);
    if (tot_sec == 0) {
        tot_sec = le32(d + BPB_TOT_SEC32);
    }
    memset(fs, 0, sizeof(*fs));
    fs->sec_per_clus = d[BPB_SEC_PER_CLUS];
    fs->rsvd = le16(d + BPB_RSVD_SEC_CNT);
    fs->nfats = d[BPB_NUM_FATS];
    fs->fat_sz = le32(d + BPB_FAT_SZ32);
    fs->root_cluster = le32(d + BPB_ROOT_CLUS);
    fs->fsinfo = le16(d + BPB_FS_INFO);
    char label[12];
    memcpy(label, d + BS_VOL_LAB, 11);
    label[11] = '\0';

    int err = 0;
    if (d[510] != 0x55 || d[511] != 0xAA || bytes_per_sec == 0) {
        err = -EINVAL;  // not a FAT file system at all
    } else if (le16(d + BPB_FAT_SZ16) != 0 || le16(d + BPB_ROOT_ENT_CNT) != 0 ||
               fs->fat_sz == 0) {
        printf("fat: %s is FAT12 or FAT16; we only do FAT32\r\n", m->dev->name);
        err = -EINVAL;
    } else if (bytes_per_sec != BLK_SECTOR_SIZE || fs->sec_per_clus == 0 ||
               (fs->sec_per_clus & (fs->sec_per_clus - 1)) != 0 ||
               fs->rsvd == 0 || fs->nfats == 0 || le16(d + BPB_FS_VER) != 0 ||
               tot_sec > m->dev->nsectors) {
        printf("fat: %s: unsupported or broken FAT32 boot sector\r\n",
               m->dev->name);
        err = -EINVAL;
    }
    brelse(b);
    if (err != 0) {
        return err;
    }

    fs->cluster_size = fs->sec_per_clus * BLK_SECTOR_SIZE;
    fs->data_start = fs->rsvd + fs->nfats * fs->fat_sz;
    fs->nclusters = (tot_sec - fs->data_start) / fs->sec_per_clus;
    fs->next_free = 2;
    if (!valid_cluster(fs, fs->root_cluster)) {
        printf("fat: %s: bad root directory cluster\r\n", m->dev->name);
        return -EINVAL;
    }

    // FSInfo's hints. If it has no free count, we leave it that way.
    if (fs->fsinfo > 0 && fs->fsinfo < fs->rsvd &&
        (b = bread(m->dev, fs->fsinfo)) != nullptr) {
        if (le32(b->data) == FSI_LEAD_SIG &&
            le32(b->data + FSI_STRUC_SIG_OFFSET) == FSI_STRUC_SIG) {
            fs->free = le32(b->data + FSI_FREE_COUNT);
            fs->free_known = fs->free <= fs->nclusters;
            uint32 next = le32(b->data + FSI_NXT_FREE);
            if (valid_cluster(fs, next)) {
                fs->next_free = next;
            }
        }
        brelse(b);
    }
    fs->dev = m->dev;
    sleeplock_init(&fs->lock, "fat");
    m->fs = fs;
    m->root_ino = dir_ino(fs->root_cluster);
    for (int i = 10; i >= 0 && label[i] == ' '; i--) {
        label[i] = '\0';
    }
    printf("fat: %s: FAT32, %d MiB, %d-byte clusters, label \"%s\"\r\n",
           m->dev->name, (int)(tot_sec / 2048), (int)fs->cluster_size, label);
    return 0;
}

static int do_read_vnode(struct vnode* v) {
    struct fat_fs* fs = fs_of(v);
    struct fat_vnode* f = fv(v);
    v->nlink = 1;
    if (is_dir_ino(v->ino)) {
        uint32 c = (uint32)(v->ino & ~DIR_INO_TAG);
        if (!valid_cluster(fs, c)) {
            return -EIO;
        }
        v->type = V_DIR;
        v->size = 0;
        f->first_cluster = c;
        return 0;
    }
    f->dirent_sector = (uint32)(v->ino / ENTRIES_PER_SECTOR);
    f->dirent_slot = (uint32)(v->ino % ENTRIES_PER_SECTOR);
    struct buf* b = bread(fs->dev, f->dirent_sector);
    if (b == nullptr) {
        return -EIO;
    }
    struct fat_dirent* e = (struct fat_dirent*)(b->data + f->dirent_slot * 32);
    int err = 0;
    if (e->name[0] == NAME_END || e->name[0] == NAME_FREE ||
        (e->attr & ATTR_LONG_NAME_MASK) == ATTR_LONG_NAME) {
        err = -ENOENT;
    } else {
        v->type = V_FILE;  // a directory's ino is its cluster, not its entry
        v->size = e->file_size;
        f->first_cluster = entry_cluster(e);
    }
    brelse(b);
    return err;
}

// The ino of the file or directory that a short entry, found at `sector`
// and `index`, names.
static int entry_ino(struct fat_fs* fs, const uint8 raw[32], uint32 sector,
                     uint32 index, uint64* ino) {
    if (!(raw[11] & ATTR_DIRECTORY)) {
        *ino = (uint64)sector * ENTRIES_PER_SECTOR + index % ENTRIES_PER_SECTOR;
        return 0;
    }
    // A directory. In ".." entries, cluster 0 means the root directory.
    uint32 c = entry_cluster((const struct fat_dirent*)raw);
    if (c == 0) {
        c = fs->root_cluster;
    }
    if (!valid_cluster(fs, c)) {
        return -EIO;
    }
    *ino = dir_ino(c);
    return 0;
}

static int do_lookup(struct vnode* dir, const char* name, uint64* ino) {
    struct fat_fs* fs = fs_of(dir);
    bool root = fv(dir)->first_cluster == fs->root_cluster;
    if (name[0] == '.' &&
        (name[1] == '\0' || (name[1] == '.' && name[2] == '\0' && root))) {
        *ino = dir->ino;  // "." and, in the root directory (which has neither
        return 0;         // entry), "..": the root's parent is itself
    }
    struct found f;
    int err = find(dir, name, &f);
    if (err == 0) {
        err = entry_ino(fs, f.raw, f.sector, f.index, ino);
    }
    return err;
}

// For blk_file_read() and blk_file_write(): the sector that holds sector n
// of file `ctx` (a vnode), allocating clusters if `alloc`.
static int fat_map(void* ctx, uint64 n, bool alloc, uint64* sector) {
    struct vnode* v = (struct vnode*)ctx;
    struct fat_fs* fs = fs_of(v);
    uint32 c;
    int err = cluster_at(v, (uint32)(n / fs->sec_per_clus), alloc, &c);
    if (err != 0) {
        return err;
    }
    if (c == 0) {
        return -EIO;  // the chain is shorter than the size says: FAT has no
                      // holes
    }
    *sector = cluster_sector(fs, c) + n % fs->sec_per_clus;
    return 0;
}

static int64 do_read(struct vnode* v, uint64 off, void* buf, uint64 n) {
    return blk_file_read(fs_of(v)->dev, fat_map, v, off, buf, n);
}

static int64 do_write(struct vnode* v, uint64 off, const void* buf, uint64 n) {
    struct fat_fs* fs = fs_of(v);
    if (off >= 0xFFFFFFFF) {
        return -EFBIG;  // FAT file sizes are 32 bits
    }
    if (n > 0xFFFFFFFF - off) {
        n = 0xFFFFFFFF - off;
    }
    uint32 first_before = fv(v)->first_cluster;
    int64 r = blk_file_write(fs->dev, fat_map, v, off, buf, n);
    if (r > 0 && off + (uint64)r > v->size) {
        v->size = off + (uint64)r;
    }
    int err = 0;
    if (r > 0 || fv(v)->first_cluster != first_before) {
        err = update_entry(v);
    }
    int serr = fsinfo_sync(fs);
    if (err == 0) {
        err = serr;
    }
    return r != 0 ? r : err;
}

static int do_truncate(struct vnode* v) {
    struct fat_vnode* f = fv(v);
    uint32 first = f->first_cluster;
    f->first_cluster = 0;
    f->hint_cluster = 0;
    v->size = 0;
    // The entry first, then the clusters: if we crash in between, we lose
    // the clusters, rather than leaving the file with clusters that are free.
    int err = update_entry(v);
    if (err == 0 && first != 0) {
        err = free_chain(fs_of(v), first);
    }
    int serr = fsinfo_sync(fs_of(v));
    return err != 0 ? err : serr;
}

static int do_readdir(struct vnode* dir, uint64* cookie, struct vfs_dirent* d) {
    uint32 pos = (uint32)*cookie;
    struct found f;
    int r = scan(dir, &pos, &f);
    *cookie = pos;
    if (r != 1) {
        return r;
    }
    d->type = (f.raw[11] & ATTR_DIRECTORY) ? V_DIR : V_FILE;
    int err = entry_ino(fs_of(dir), f.raw, f.sector, f.index, &d->ino);
    if (err != 0) {
        return err;
    }
    d->namelen = 0;
    while (f.name[d->namelen] != '\0') {
        d->name[d->namelen] = f.name[d->namelen];
        d->namelen++;
    }
    d->name[d->namelen] = '\0';
    return 1;
}

static int do_create(struct vnode* dir, const char* name, enum vtype type,
                     uint64* ino) {
    struct fat_fs* fs = fs_of(dir);
    uint8 sfn[11];
    uint8 ntres;
    if (make_short_name(name, sfn, &ntres) != 0) {
        return -EINVAL;
    }

    // A free entry: a deleted one, the end marker, or the first one of a new
    // cluster at the end of the directory.
    uint32 index = 0;
    uint32 sector;
    int err;
    for (;; index++) {
        uint8 raw[32];
        err = read_entry(dir, index, raw, &sector);
        if (err == -ENOENT) {
            err =
                entry_sector(dir, index, true, &sector);  // grow the directory
            break;
        }
        if (err != 0 || raw[0] == NAME_END || raw[0] == NAME_FREE) {
            break;
        }
    }
    if (err != 0) {
        fsinfo_sync(fs);
        return err;
    }

    // A directory starts with one cluster, holding "." (itself) and ".."
    // (its parent, which is cluster 0 if that is the root directory).
    uint32 cluster = 0;
    if (type == V_DIR) {
        if ((err = alloc_cluster(fs, 0, true, &cluster)) != 0) {
            return err;
        }
        struct buf* b = bread(fs->dev, cluster_sector(fs, cluster));
        if (b == nullptr) {
            return -EIO;
        }
        uint32 parent = fv(dir)->first_cluster == fs->root_cluster
                            ? 0
                            : fv(dir)->first_cluster;
        make_entry((struct fat_dirent*)b->data, (const uint8*)".          ",
                   ATTR_DIRECTORY, 0, cluster);
        make_entry((struct fat_dirent*)(b->data + 32),
                   (const uint8*)"..         ", ATTR_DIRECTORY, 0, parent);
        err = bwrite(b);
        brelse(b);
        if (err != 0) {
            return -EIO;
        }
    }

    struct buf* b = bread(fs->dev, sector);
    if (b == nullptr) {
        return -EIO;
    }
    uint32 slot = index % ENTRIES_PER_SECTOR;
    make_entry((struct fat_dirent*)(b->data + slot * 32), sfn,
               type == V_DIR ? ATTR_DIRECTORY : ATTR_ARCHIVE, ntres, cluster);
    err = bwrite(b);
    brelse(b);
    if (err != 0) {
        return -EIO;
    }
    *ino = type == V_DIR ? dir_ino(cluster)
                         : (uint64)sector * ENTRIES_PER_SECTOR + slot;
    return fsinfo_sync(fs);
}

static int do_unlink(struct vnode* dir, const char* name, struct vnode* v) {
    struct found f;
    int err = find(dir, name, &f);
    if (err != 0) {
        return err;
    }
    if (v->type == V_DIR) {
        struct found g;
        uint32 pos = 0;
        int r;
        while ((r = scan(v, &pos, &g)) == 1) {
            if (!(g.name[0] == '.' &&
                  (g.name[1] == '\0' ||
                   (g.name[1] == '.' && g.name[2] == '\0')))) {
                return -ENOTEMPTY;
            }
        }
        if (r < 0) {
            return r;
        }
    }
    // Delete its entries (the long name ones, too), then free its clusters.
    for (uint32 i = f.first; i <= f.index; i++) {
        if ((err = mark_entry(dir, i, NAME_FREE)) != 0) {
            return err;
        }
    }
    err = free_chain(fs_of(v), fv(v)->first_cluster);
    int serr = fsinfo_sync(fs_of(v));
    return err != 0 ? err : serr;
}

// ---------------------------------------------------------------------------
// The operations, each holding the file system's lock throughout
// ---------------------------------------------------------------------------

static int fat_read_vnode(struct vnode* v) {
    struct fat_fs* fs = fs_of(v);
    sleeplock_acquire(&fs->lock);
    int r = do_read_vnode(v);
    sleeplock_release(&fs->lock);
    return r;
}

static int fat_lookup(struct vnode* dir, const char* name, uint64* ino) {
    struct fat_fs* fs = fs_of(dir);
    sleeplock_acquire(&fs->lock);
    int r = do_lookup(dir, name, ino);
    sleeplock_release(&fs->lock);
    return r;
}

static int64 fat_read(struct vnode* v, uint64 off, void* buf, uint64 n) {
    struct fat_fs* fs = fs_of(v);
    sleeplock_acquire(&fs->lock);
    int64 r = do_read(v, off, buf, n);
    sleeplock_release(&fs->lock);
    return r;
}

static int64 fat_write(struct vnode* v, uint64 off, const void* buf, uint64 n) {
    struct fat_fs* fs = fs_of(v);
    sleeplock_acquire(&fs->lock);
    int64 r = do_write(v, off, buf, n);
    sleeplock_release(&fs->lock);
    return r;
}

static int fat_truncate(struct vnode* v) {
    struct fat_fs* fs = fs_of(v);
    sleeplock_acquire(&fs->lock);
    int r = do_truncate(v);
    sleeplock_release(&fs->lock);
    return r;
}

static int fat_readdir(struct vnode* dir, uint64* cookie,
                       struct vfs_dirent* d) {
    struct fat_fs* fs = fs_of(dir);
    sleeplock_acquire(&fs->lock);
    int r = do_readdir(dir, cookie, d);
    sleeplock_release(&fs->lock);
    return r;
}

static int fat_create(struct vnode* dir, const char* name, enum vtype type,
                      uint64* ino) {
    struct fat_fs* fs = fs_of(dir);
    sleeplock_acquire(&fs->lock);
    int r = do_create(dir, name, type, ino);
    sleeplock_release(&fs->lock);
    return r;
}

static int fat_unlink(struct vnode* dir, const char* name, struct vnode* v) {
    struct fat_fs* fs = fs_of(dir);
    sleeplock_acquire(&fs->lock);
    int r = do_unlink(dir, name, v);
    sleeplock_release(&fs->lock);
    return r;
}

const struct fs_ops fat_ops = {
    .name = "fat32",
    .mount = fat_mount,
    .read_vnode = fat_read_vnode,
    .lookup = fat_lookup,
    .read = fat_read,
    .write = fat_write,
    .truncate = fat_truncate,
    .readdir = fat_readdir,
    .create = fat_create,
    .unlink = fat_unlink,
};
