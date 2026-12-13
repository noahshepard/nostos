#include "fs/blk.h"

#include "drivers/sd.h"
#include "fs/vfs.h"  // error codes
#include "kalloc.h"
#include "printf.h"
#include "scheduling.h"
#include "utils.h"

#ifndef BLK_CACHE
#define BLK_CACHE 1  // the Makefile sets it: make BLK_CACHE=0
#endif

// The whole card, for reading the partition table, and its partitions.
static struct blkdev card = {.name = "sd0",
                             .first_sector = 0,
                             .nsectors = 0,  // set by blk_init()
                             .block_size = BLK_SECTOR_SIZE};
static struct blkdev partitions[4];
static bool present[4];

static struct buf bufs[NBUF];
static uint64 use_clock;  // counts calls to brelse(), for LRU

// ---------------------------------------------------------------------------
// The buffer cache
// ---------------------------------------------------------------------------

static uint32 sectors_per_block(struct blkdev* dev) {
  return dev->block_size / BLK_SECTOR_SIZE;
}

uint64 blk_nblocks(struct blkdev* dev) {
  return dev->nsectors / sectors_per_block(dev);
}

// Find `blockno` of `dev` in the cache, or a buffer to put it in: the
// least recently used one that nobody has pinned. Returns it pinned, with
// `valid` telling the caller whether it still has to fill it.
//
// If another process is reading the block into a buffer right now, wait
// for it: there must never be two buffers for one block, or two processes
// would change two different copies of it.
static struct buf* bget(struct blkdev* dev, uint64 blockno) {
  for (;;) {
    struct buf* victim = nullptr;
    struct buf* found = nullptr;
    for (int i = 0; i < NBUF; i++) {
      struct buf* b = &bufs[i];
      if (b->dev == dev && b->blockno == blockno && (b->valid || b->refs > 0)) {
        found = b;
        break;
      }
      if (b->refs == 0 && (victim == nullptr || !b->valid ||
                           (victim->valid && b->last_use < victim->last_use))) {
        victim = b;
      }
    }
    if (found != nullptr) {
      found->refs++;
      while (found->filling) {
        block(found);
      }
      if (found->dev == dev && found->blockno == blockno) {
        return found;
      }
      // Reading it failed, and the reader gave the buffer up. Try again.
      found->refs--;
      continue;
    }
    if (victim == nullptr) {
      // A file system holds on to a handful of blocks at most, so this is a
      // bug (a missing brelse()), not a shortage.
      panic("blk: every buffer is pinned");
    }
    victim->dev = dev;
    victim->blockno = blockno;
    victim->valid = false;
    victim->filling = false;
    victim->refs = 1;
    return victim;
  }
}

struct buf* bread(struct blkdev* dev, uint64 blockno) {
  if (blockno >= blk_nblocks(dev)) {
    return nullptr;
  }
  struct buf* b = bget(dev, blockno);
  if (!b->valid) {
    // While we wait for the card, others who want this block wait for us
    // (see bget()).
    b->filling = true;
    uint32 spb = sectors_per_block(dev);
    int err = sd_read(dev->first_sector + blockno * spb, spb, b->data);
    b->filling = false;
    if (err != 0) {
      b->dev = nullptr;
      b->refs--;
      wakeup(b);
      return nullptr;
    }
    b->valid = true;
    wakeup(b);
  }
  return b;
}

struct buf* bclear(struct blkdev* dev, uint64 blockno) {
  if (blockno >= blk_nblocks(dev)) {
    return nullptr;
  }
  struct buf* b = bget(dev, blockno);
  memset(b->data, 0, dev->block_size);
  b->valid = true;
  return b;
}

int bwrite(struct buf* b) {
  if (b->refs == 0 || !b->valid) {
    panic("bwrite: buffer not pinned");
  }
  uint32 spb = sectors_per_block(b->dev);
  return sd_write(b->dev->first_sector + b->blockno * spb, spb, b->data);
}

void brelse(struct buf* b) {
  if (b->refs == 0) {
    panic("brelse: buffer not pinned");
  }
  b->refs--;
  b->last_use = ++use_clock;
  if (!BLK_CACHE && b->refs == 0) {
    b->valid = false;  // built with BLK_CACHE=0: forget it at once
  }
}

// ---------------------------------------------------------------------------
// Reading and writing files, block by block
// ---------------------------------------------------------------------------

int64 blk_file_read(struct blkdev* dev, blk_map_fn map, void* ctx, uint64 off,
                    void* buf, uint64 n) {
  uint32 bs = dev->block_size;
  uint64 done = 0;
  while (done < n) {
    uint64 pos = off + done;
    uint32 within = (uint32)(pos % bs);
    uint64 chunk = bs - within < n - done ? bs - within : n - done;
    uint64 block;
    int err = map(ctx, pos / bs, false, &block);
    if (err != 0) {
      return done > 0 ? (int64)done : err;
    }
    if (block == 0) {
      memset((uint8*)buf + done, 0, chunk);  // a hole
    } else {
      struct buf* b = bread(dev, block);
      if (b == nullptr) {
        return done > 0 ? (int64)done : -EIO;
      }
      memcpy((uint8*)buf + done, b->data + within, chunk);
      brelse(b);
    }
    done += chunk;
  }
  return (int64)done;
}

int64 blk_file_write(struct blkdev* dev, blk_map_fn map, void* ctx, uint64 off,
                     const void* buf, uint64 n) {
  uint32 bs = dev->block_size;
  uint64 done = 0;
  int err = 0;
  while (done < n) {
    uint64 pos = off + done;
    uint32 within = (uint32)(pos % bs);
    uint64 chunk = bs - within < n - done ? bs - within : n - done;
    uint64 block;
    if ((err = map(ctx, pos / bs, true, &block)) != 0) {
      break;
    }
    // A whole block: no need to read what we are about to overwrite.
    struct buf* b = chunk == bs ? bclear(dev, block) : bread(dev, block);
    if (b == nullptr) {
      err = -EIO;
      break;
    }
    memcpy(b->data + within, (const uint8*)buf + done, chunk);
    err = bwrite(b) != 0 ? -EIO : 0;
    brelse(b);
    if (err != 0) {
      break;
    }
    done += chunk;
  }
  return done > 0 ? (int64)done : err;
}

int blk_set_block_size(struct blkdev* dev, uint32 size) {
  if (size < BLK_SECTOR_SIZE || size > BLK_MAX_BLOCK_SIZE ||
      size % BLK_SECTOR_SIZE != 0) {
    return -1;
  }
  for (int i = 0; i < NBUF; i++) {
    if (bufs[i].dev == dev) {
      if (bufs[i].refs != 0) {
        panic("blk_set_block_size: %s has pinned buffers", dev->name);
      }
      bufs[i].dev = nullptr;
      bufs[i].valid = false;
    }
  }
  dev->block_size = size;
  return 0;
}

// ---------------------------------------------------------------------------
// The partition table
// ---------------------------------------------------------------------------

// An MBR partition table entry (16 bytes, at offset 446 of sector 0).
// Unaligned fields, so we read them byte by byte.
#define MBR_TABLE_OFFSET 446
#define MBR_SIGNATURE_OFFSET 510

static uint32 le32(const uint8* p) {
  return (uint32)p[0] | (uint32)p[1] << 8 | (uint32)p[2] << 16 |
         (uint32)p[3] << 24;
}

struct blkdev* blk_partition(int n) {
  if (n < 1 || n > 4 || !present[n - 1]) {
    return nullptr;
  }
  return &partitions[n - 1];
}

struct blkdev* blk_find_partition(uint8 type) {
  for (int i = 0; i < 4; i++) {
    if (present[i] && partitions[i].type == type) {
      return &partitions[i];
    }
  }
  return nullptr;
}

int blk_init(void) {
  for (int i = 0; i < NBUF; i++) {
    bufs[i].data = (uint8*)kalloc();  // a page each: BLK_MAX_BLOCK_SIZE
    if (bufs[i].data == nullptr) {
      panic("blk_init: out of memory");
    }
  }

  if (sd_init() != 0) {
    return -1;
  }
  card.nsectors = sd_num_sectors();

  struct buf* b = bread(&card, 0);
  if (b == nullptr) {
    printf("blk: cannot read the partition table\r\n");
    return -1;
  }
  int found = 0;
  if (b->data[MBR_SIGNATURE_OFFSET] != 0x55 ||
      b->data[MBR_SIGNATURE_OFFSET + 1] != 0xAA) {
    printf("blk: no MBR partition table on the SD card\r\n");
  } else {
    for (int i = 0; i < 4; i++) {
      const uint8* e = b->data + MBR_TABLE_OFFSET + 16 * i;
      uint8 type = e[4];
      uint32 start = le32(e + 8);
      uint32 size = le32(e + 12);
      if (type == 0 || size == 0) {
        continue;
      }
      if (type == 0xEE) {
        printf(
            "blk: the SD card has a GPT partition table, which we do not "
            "support\r\n");
        break;
      }
      struct blkdev* d = &partitions[i];
      d->name[0] = 's';
      d->name[1] = 'd';
      d->name[2] = '0';
      d->name[3] = 'p';
      d->name[4] = (char)('1' + i);
      d->name[5] = '\0';
      d->type = type;
      d->first_sector = start;
      d->nsectors = size;
      d->block_size = BLK_SECTOR_SIZE;
      present[i] = true;
      found++;
      printf("blk: %s: type 0x%x, sectors %d to %d (%d MiB)\r\n", d->name,
             (int)type, (int)start, (int)(start + size - 1),
             (int)(size / 2048));
    }
  }
  brelse(b);
  return found;
}
