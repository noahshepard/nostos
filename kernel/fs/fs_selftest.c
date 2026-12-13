#include "fs/fs_selftest.h"

#include "drivers/sd.h"
#include "fs/blk.h"
#include "fs/fs_init.h"
#include "fs/path.h"
#include "fs/vfs.h"
#include "kalloc.h"
#include "printf.h"
#include "utils.h"
#include "vm/mmu_macros.h"

// Sectors 1024 to 1031: in the 1 MiB gap that tools/mkdisk.py (like most
// partitioning tools) leaves before the first partition.
#define SCRATCH_SECTOR 1024
#define SCRATCH_COUNT (PAGE_SIZE / SD_SECTOR_SIZE)

static int checks;
static int failures;

static void check(bool ok, const char* what) {
  checks++;
  if (!ok) {
    failures++;
    printf("fs_selftest: FAIL %s\r\n", what);
  }
}

static void section(const char* what) {
  printf("fs_selftest: --- %s ---\r\n", what);
}

static bool mem_eq(const void* a, const void* b, uint64 n) {
  for (uint64 i = 0; i < n; i++) {
    if (((const uint8*)a)[i] != ((const uint8*)b)[i]) {
      return false;
    }
  }
  return true;
}

static uint64 str_len(const char* s) {
  uint64 n = 0;
  while (s[n] != '\0') {
    n++;
  }
  return n;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// `name` in `dir`, or nullptr (if dir is nullptr, too).
static struct vnode* get(struct vnode* dir, const char* name) {
  struct vnode* v = nullptr;
  if (dir == nullptr || vfs_dirlookup(dir, name, &v) != 0) {
    return nullptr;
  }
  return v;
}

static void put(struct vnode* v) {
  if (v != nullptr) {
    vfs_put(v);
  }
}

// Does file v hold exactly the `n` bytes `want`?
static bool holds(struct vnode* v, const char* want, uint8* buf) {
  uint64 n = str_len(want);
  return v != nullptr && v->type == V_FILE && v->size == n &&
         vfs_read(v, 0, buf, n + 1) == (int64)n && mem_eq(buf, want, n);
}

// The bytes of our test patterns (see also tools/selftest_files.py).
static uint8 pattern(uint64 i, uint8 seed) {
  return (uint8)(i * 31 + i / 251 + seed);
}

// Write `len` bytes of pattern `seed` at `off`, `chunk` bytes at a time.
static bool write_pattern(struct vnode* v, uint64 off, uint64 len, uint8 seed,
                          uint8* buf, uint64 chunk) {
  for (uint64 done = 0; done < len; done += chunk) {
    uint64 n = len - done < chunk ? len - done : chunk;
    for (uint64 i = 0; i < n; i++) {
      buf[i] = pattern(off + done + i, seed);
    }
    if (vfs_write(v, off + done, buf, n) != (int64)n) {
      return false;
    }
  }
  return true;
}

static bool check_pattern(struct vnode* v, uint64 off, uint64 len, uint8 seed,
                          uint8* buf) {
  if (v == nullptr) {
    return false;
  }
  for (uint64 done = 0; done < len; done += PAGE_SIZE) {
    uint64 n = len - done < PAGE_SIZE ? len - done : PAGE_SIZE;
    if (vfs_read(v, off + done, buf, n) != (int64)n) {
      return false;
    }
    for (uint64 i = 0; i < n; i++) {
      if (buf[i] != pattern(off + done + i, seed)) {
        return false;
      }
    }
  }
  return true;
}

// How many entries `dir` has (or -1 if reading it fails). If `name` is
// not nullptr, also whether one of them is called `name`, and its ino.
static int count_entries(struct vnode* dir, const char* name, bool* found,
                         uint64* ino) {
  if (dir == nullptr) {
    return -1;
  }
  struct vfs_dirent d;
  uint64 cookie = 0;
  int n = 0;
  int r;
  if (found != nullptr) {
    *found = false;
  }
  while ((r = vfs_readdir(dir, &cookie, &d)) == 1) {
    n++;
    if (name != nullptr && strcmp(d.name, name) == 0) {
      *found = true;
      if (ino != nullptr) {
        *ino = d.ino;
      }
    }
  }
  return r < 0 ? -1 : n;
}

// Does `dir` have an entry `name` for vnode `v` (with v's ino)?
static bool has_entry(struct vnode* dir, const char* name, struct vnode* v) {
  bool found;
  uint64 ino = 0;
  return count_entries(dir, name, &found, &ino) >= 0 && found &&
         (v == nullptr || ino == v->ino);
}

// "f000" ... for entry i.
static void numbered(char* out, char prefix, int i) {
  out[0] = prefix;
  out[1] = (char)('0' + i / 100);
  out[2] = (char)('0' + i / 10 % 10);
  out[3] = (char)('0' + i % 10);
  out[4] = '\0';
}

// ---------------------------------------------------------------------------
// Quest 1: the driver, the cache, and FAT
// ---------------------------------------------------------------------------

static void test_driver(uint8* buf) {
  section("the SD card driver");
  uint8* saved = (uint8*)kalloc();
  if (saved == nullptr) {
    check(false, "kalloc a page");
    return;
  }
  check(sd_read(0, 1, buf) == 0 && buf[510] == 0x55 && buf[511] == 0xAA,
        "sd_read the MBR (sector 0)");

  // Several sectors in one call, each with a different pattern, so that a
  // sector that lands in the wrong place shows.
  bool ok = sd_read(SCRATCH_SECTOR, SCRATCH_COUNT, saved) == 0;
  check(ok, "sd_read 8 scratch sectors");
  if (ok) {
    for (uint32 i = 0; i < PAGE_SIZE; i++) {
      buf[i] = (uint8)(i * 7 + i / SD_SECTOR_SIZE);
    }
    check(sd_write(SCRATCH_SECTOR, SCRATCH_COUNT, buf) == 0,
          "sd_write 8 scratch sectors");
    memset(buf, 0, PAGE_SIZE);
    bool same = sd_read(SCRATCH_SECTOR, SCRATCH_COUNT, buf) == 0;
    for (uint32 i = 0; same && i < PAGE_SIZE; i++) {
      same = buf[i] == (uint8)(i * 7 + i / SD_SECTOR_SIZE);
    }
    check(same, "read back what we wrote");
    // An unaligned buffer: the driver moves bytes, not words. The second
    // scratch sector holds bytes 512 to 1023 of the pattern.
    same = sd_read(SCRATCH_SECTOR + 1, 1, buf + 1) == 0;
    for (uint32 i = 0; same && i < SD_SECTOR_SIZE; i++) {
      same = buf[1 + i] == (uint8)((512 + i) * 7 + 1);
    }
    check(same, "sd_read into an unaligned buffer");
    check(sd_write(SCRATCH_SECTOR, SCRATCH_COUNT, saved) == 0,
          "put the scratch sectors back");
  }
  check(sd_read(sd_num_sectors() - 1, 1, buf) == 0,
        "sd_read the last sector of the card");
  check(sd_read(sd_num_sectors() - 1, 2, buf) != 0,
        "sd_read past the end of the card fails");
  kfree(saved);
}

static void test_cache(void) {
  section("the buffer cache");
  for (int n = 1; n <= 2; n++) {
    struct blkdev* d = blk_partition(n);
    if (d == nullptr) {
      continue;
    }
    struct buf* a = bread(d, 0);
    struct buf* b = bread(d, 0);
    check(a != nullptr && a == b, "bread the same block twice: one buffer");
    if (a != nullptr) {
      brelse(a);
    }
    if (b != nullptr) {
      brelse(b);
    }
    check(bread(d, blk_nblocks(d)) == nullptr,
          "bread past the end of a partition fails");
  }
}

// Everything the VFS offers, in a scratch directory `fstest` in `root`,
// which we remove again. Names fit FAT's 8.3 rules.
static void test_generic(struct vnode* root, uint8* buf) {
  char name[8];
  struct vnode* v = get(root, "..");
  check(v == root, "the root's \"..\" is the root");
  put(v);

  // Left over from a test that crashed?
  struct vnode* d = get(root, "fstest");
  if (d != nullptr) {
    vfs_unlink(d, "file.txt");
    vfs_unlink(d, "sub");
    for (int i = 0; i < 40; i++) {
      numbered(name, 'f', i);
      vfs_unlink(d, name);
    }
    put(d);
    vfs_unlink(root, "fstest");
  }

  d = nullptr;
  check(vfs_create(root, "fstest", V_DIR, &d) == 0 && d != nullptr &&
            d->type == V_DIR,
        "mkdir fstest");
  if (d == nullptr) {
    return;
  }
  check(vfs_create(root, "fstest", V_DIR, nullptr) == -EEXIST,
        "mkdir it again: EEXIST");
  check(has_entry(root, "fstest", d), "readdir finds it, with its ino");
  v = get(d, ".");
  check(v == d, "\".\" is the directory itself");
  put(v);
  v = get(d, "..");
  check(v == root, "\"..\" is its parent");
  put(v);

  // A file: write, read, overwrite, write past the end, truncate.
  v = nullptr;
  check(vfs_create(d, "file.txt", V_FILE, &v) == 0 && v != nullptr &&
            v->size == 0 && v->nlink == 1,
        "create a file: empty, with one link");
  if (v == nullptr) {
    put(d);
    return;
  }
  check(write_pattern(v, 0, 3000, 1, buf, 3000) && v->size == 3000,
        "write 3000 bytes");
  check(check_pattern(v, 0, 3000, 1, buf), "read them back");
  check(write_pattern(v, 1000, 100, 2, buf, 100) &&
            check_pattern(v, 0, 1000, 1, buf) &&
            check_pattern(v, 1000, 100, 2, buf) &&
            check_pattern(v, 1100, 1900, 1, buf) && v->size == 3000,
        "overwrite 100 bytes in the middle");
  bool zeros = vfs_write(v, 5000, "end", 3) == 3 && v->size == 5003 &&
               vfs_read(v, 3000, buf, 2003) == 2003 && buf[2000] == 'e';
  for (int i = 0; zeros && i < 2000; i++) {
    zeros = buf[i] == 0;
  }
  check(zeros, "write past the end: the gap reads as zeros");
  check(vfs_read(v, 5003, buf, 10) == 0, "read at the end: 0 bytes");
  check(vfs_unlink(d, "file.txt") == -EBUSY, "remove an open file: EBUSY");
  check(vfs_truncate(v) == 0 && v->size == 0 && vfs_read(v, 0, buf, 10) == 0,
        "truncate");
  check(write_pattern(v, 0, 64 * 1024, 3, buf, PAGE_SIZE) &&
            v->size == 64 * 1024 && check_pattern(v, 0, 64 * 1024, 3, buf),
        "write and read 64 KiB");
  struct vnode* again = get(d, "file.txt");
  check(again == v, "look it up again: the same vnode");
  put(again);
  uint64 ino = v->ino;
  struct vnode* x = nullptr;
  check(vfs_dirlookup(v, "x", &x) == -ENOTDIR,
        "look up a name in a file: ENOTDIR");
  put(v);
  check(vfs_dirlookup(d, "nothing", &x) == -ENOENT, "look up nothing: ENOENT");
  bool found;
  uint64 dino = 0;
  check(
      count_entries(d, "file.txt", &found, &dino) == 1 && found && dino == ino,
      "readdir finds the file, with its ino");
  check(vfs_unlink(root, "fstest") == -EBUSY,
        "rmdir a directory that we hold: EBUSY");
  put(d);
  check(vfs_unlink(root, "fstest") == -ENOTEMPTY,
        "rmdir a directory that is not empty: ENOTEMPTY");
  d = get(root, "fstest");
  if (d == nullptr) {
    return;
  }
  check(vfs_unlink(d, "file.txt") == 0 &&
            vfs_dirlookup(d, "file.txt", &x) == -ENOENT,
        "remove the file");
  check(vfs_unlink(d, "file.txt") == -ENOENT, "remove it again: ENOENT");

  // Enough files that the directory grows past its first block (on FAT,
  // with 512-byte clusters).
  bool ok = true;
  for (int i = 0; i < 40 && ok; i++) {
    numbered(name, 'f', i);
    ok = vfs_create(d, name, V_FILE, nullptr) == 0;
  }
  check(ok && count_entries(d, nullptr, nullptr, nullptr) == 40,
        "create 40 files");
  for (int i = 0; i < 40 && ok; i++) {
    numbered(name, 'f', i);
    ok = vfs_unlink(d, name) == 0;
  }
  check(ok && count_entries(d, nullptr, nullptr, nullptr) == 0,
        "remove 40 files");

  struct vnode* sub = nullptr;
  check(vfs_create(d, "sub", V_DIR, &sub) == 0 && sub != nullptr,
        "mkdir a subdirectory");
  v = get(sub, "..");
  check(v == d, "its \"..\" is its parent");
  put(v);
  put(sub);
  check(vfs_unlink(d, "sub") == 0, "rmdir it");
  check(vfs_unlink(d, ".") == -EINVAL && vfs_unlink(d, "..") == -EINVAL,
        "remove \".\" or \"..\": EINVAL");

  char longname[VFS_NAME_MAX + 2];
  memset(longname, 'a', VFS_NAME_MAX + 1);
  longname[VFS_NAME_MAX + 1] = '\0';
  check(vfs_create(d, longname, V_FILE, nullptr) == -ENAMETOOLONG,
        "a name that is too long: ENAMETOOLONG");
  check(vfs_create(d, "a/b", V_FILE, nullptr) == -EINVAL,
        "a name with a '/': EINVAL");

  put(d);
  check(vfs_unlink(root, "fstest") == 0 &&
            vfs_dirlookup(root, "fstest", &x) == -ENOENT,
        "rmdir fstest");
}

static void test_fat(uint8* buf) {
  section("FAT");
  struct vnode* root = nullptr;
  check(fat_mnt != nullptr && vfs_root(fat_mnt, &root) == 0, "FAT is mounted");
  if (root == nullptr) {
    return;
  }
  test_generic(root, buf);

  struct vnode* v = get(root, "README.TXT");
  check(v != nullptr && v->size > 12 && vfs_read(v, 0, buf, 12) == 12 &&
            mem_eq(buf, "This is the ", 12),
        "read readme.txt, as README.TXT");
  put(v);
  v = get(root, "long-FILE-name-example.TXT");
  check(v != nullptr && v->size > 0, "look up a long name");
  put(v);
  check(has_entry(root, "Long-file-name-example.txt", nullptr),
        "readdir shows the long name");
  check(vfs_create(root, "MiXed.txt", V_FILE, nullptr) == -EINVAL &&
            vfs_create(root, "toolongname.txt", V_FILE, nullptr) == -EINVAL,
        "no names that need a long name entry");
  struct vnode* docs = get(root, "docs");
  v = get(docs, "..");
  check(docs != nullptr && v == root && has_entry(root, "docs", docs),
        "a directory that was there: its \"..\", and its ino in readdir");
  put(v);
  put(docs);
  put(root);
}

// ---------------------------------------------------------------------------
// Quest 3: reading your file system
// ---------------------------------------------------------------------------

static bool seen[250];

static void test_read(struct vnode* root, uint8* buf) {
  section("your file system: reading");
  struct vnode* sel = get(root, "selftest");
  check(sel != nullptr && sel->type == V_DIR,
        "find the directory selftest (from disk/root/)");
  if (sel == nullptr) {
    return;
  }
  check(has_entry(root, "selftest", sel), "readdir finds it, with its ino");

  struct vnode* v = get(sel, "hello.txt");
  check(holds(v, "Hello from disk/root/selftest!\n", buf), "read hello.txt");
  struct vnode* x = nullptr;
  check(v != nullptr && vfs_dirlookup(v, "x", &x) == -ENOTDIR,
        "look up a name in a file: ENOTDIR");
  put(v);
  check(vfs_dirlookup(sel, "nothing", &x) == -ENOENT,
        "look up nothing: ENOENT");

  v = get(sel, "empty");
  check(v != nullptr && v->size == 0 && vfs_read(v, 0, buf, 10) == 0,
        "read an empty file");
  put(v);

  const uint64 big = 1024 * 1024 + 1000;
  v = get(sel, "big.bin");
  check(v != nullptr && v->size == big && check_pattern(v, 0, big, 7, buf),
        "read a file of 1 MiB + 1000 bytes");
  check(check_pattern(v, 12345, 6789, 7, buf) &&
            check_pattern(v, big - 100, 100, 7, buf),
        "read parts of it, at odd offsets");
  check(v != nullptr && vfs_read(v, big - 10, buf, 100) == 10,
        "a read that runs past the end gets what is there");
  put(v);

  v = get(sel, "this-name-is-28-bytes-long.t");
  check(holds(v, "28\n", buf), "a 28-byte name");
  put(v);

  // A directory of 250 entries: more than one block's worth.
  struct vnode* many = get(sel, "many");
  memset(seen, 0, sizeof(seen));
  bool ok = many != nullptr;
  int n = 0;
  struct vfs_dirent d;
  uint64 cookie = 0;
  int r;
  while (ok && (r = vfs_readdir(many, &cookie, &d)) == 1) {
    int i =
        (d.name[1] - '0') * 100 + (d.name[2] - '0') * 10 + (d.name[3] - '0');
    ok = d.namelen == 4 && d.name[0] == 'f' && i >= 0 && i < 250 && !seen[i] &&
         d.type == V_FILE;
    if (ok) {
      seen[i] = true;
      n++;
    }
  }
  check(ok && n == 250, "readdir a directory with 250 entries, each once");
  v = get(many, "f123");
  check(holds(v, "f123\n", buf) && has_entry(many, "f123", v),
        "look up one of them, and read it");
  put(v);
  put(many);

  // A chain of directories, and their "." and "..".
  struct vnode* deep = get(sel, "deep");
  struct vnode* a = get(deep, "a");
  struct vnode* b = get(a, "b");
  struct vnode* c = get(b, "c");
  v = get(c, "leaf.txt");
  check(holds(v, "leaf\n", buf), "read deep/a/b/c/leaf.txt");
  put(v);
  v = get(c, "..");
  check(c != nullptr && v == b, "c's \"..\" is b");
  put(v);
  v = get(b, "..");
  check(b != nullptr && v == a, "b's \"..\" is a");
  put(v);
  v = get(c, ".");
  check(c != nullptr && v == c, "c's \".\" is c");
  put(v);
  v = get(root, "..");
  check(v == root, "the root's \"..\" is the root");
  put(v);
  put(c);
  put(b);
  put(a);
  put(deep);
  put(sel);
}

// ---------------------------------------------------------------------------
// Quest 4: writing your file system
// ---------------------------------------------------------------------------

// On a full disk: making a directory, and adding entries to a directory
// until it has to grow, must fail with -ENOSPC, and take back whatever
// they allocated before they found out. (Whether they did is, again, for
// your checker to say.)
static void test_full(struct vnode* root) {
  struct vnode* d = nullptr;
  int err = vfs_create(root, "fulldir", V_DIR, &d);
  if (err == 0) {
    // Possible if your empty directories need no block of their own.
    put(d);
    check(vfs_unlink(root, "fulldir") == 0,
          "mkdir on a full disk worked; remove the directory");
  } else {
    check(err == -ENOSPC && !has_entry(root, "fulldir", nullptr),
          "mkdir on a full disk fails with ENOSPC, and leaves no entry");
  }

  // Empty files need no data blocks, but sooner or later the directory
  // needs a new block for their entries, and there is none.
  char name[8];
  int made = 0;
  while (made < 1000) {
    numbered(name, 'z', made);  // "z000" ... "z999"
    err = vfs_create(root, name, V_FILE, nullptr);
    if (err != 0) {
      break;
    }
    made++;
  }
  check(made == 1000 || (err == -ENOSPC && !has_entry(root, name, nullptr)),
        "on a full disk, creating files until the directory must grow "
        "fails with ENOSPC, and leaves no entry");
  bool ok = true;
  for (int i = 0; i < made; i++) {
    numbered(name, 'z', i);
    ok &= vfs_unlink(root, name) == 0;
  }
  check(ok, "remove those files again");
}

// Fill the disk: write files ("fill000", ...) until there is no room left.
// Returns the number of bytes written (0 if anything went wrong), and
// removes the files again.
static uint64 fill(struct vnode* root, uint8* buf) {
  char name[8] = "fill";
  uint64 total = 0;
  int files = 0;
  bool full = false;
  bool ok = true;
  for (uint64 i = 0; i < PAGE_SIZE; i++) {
    buf[i] = pattern(i, 5);
  }
  while (ok && !full && files < 1000) {
    numbered(name + 3, 'l', files);  // "fill000"
    struct vnode* v = nullptr;
    int err = vfs_create(root, name, V_FILE, &v);
    if (err == -ENOSPC) {
      break;  // out of inodes (or room for the entry)
    }
    if (err != 0) {
      printf("DBG fill: create %s -> %d\r\n", name, err);
      ok = false;
      break;
    }
    files++;
    for (;;) {
      int64 r = vfs_write(v, v->size, buf, PAGE_SIZE);
      if (r > 0) {
        total += (uint64)r;
        continue;  // a short write: the next one says why
      }
      if (r == -ENOSPC) {
        full = true;
      } else if (r != -EFBIG) {
        printf("DBG fill: write %s size %d -> %d\r\n", name, (int)v->size, (int)r);
        ok = false;  // -EFBIG: this file is as large as it gets
      }
      break;
    }
    put(v);
  }
  if (ok && full) {
    test_full(root);
  }
  for (int i = 0; i < files; i++) {
    numbered(name + 3, 'l', i);
    int ue = vfs_unlink(root, name);
    if (ue) printf("DBG fill: unlink %s -> %d\r\n", name, ue);
    ok &= ue == 0;
  }
  printf("DBG fill: files %d total %d full %d\r\n", files, (int)total, full);
  return ok ? total : 0;
}

static void test_write(struct vnode* root, uint8* buf) {
  section("your file system: writing");
  check(!root->mnt->readonly, "it is not read-only");
  if (root->mnt->readonly) {
    return;
  }
  test_generic(root, buf);

  // More than 1 MiB.
  const uint64 big = 1024 * 1024 + 200 * 1024 + 7;
  struct vnode* v = nullptr;
  check(vfs_create(root, "bigfile", V_FILE, &v) == 0 &&
            write_pattern(v, 0, big, 9, buf, PAGE_SIZE) && v->size == big &&
            check_pattern(v, 0, big, 9, buf),
        "write and read 1.2 MiB");
  put(v);
  v = get(root, "bigfile");
  check(check_pattern(v, 0, big, 9, buf), "look it up again, and read it");
  put(v);
  check(vfs_unlink(root, "bigfile") == 0, "remove it");

  // A directory with more than 200 entries.
  struct vnode* d = nullptr;
  char name[8];
  bool ok = vfs_create(root, "wdir", V_DIR, &d) == 0;
  for (int i = 0; ok && i < 210; i++) {
    numbered(name, 'e', i);
    ok = vfs_create(d, name, V_FILE, nullptr) == 0;
  }
  check(ok && count_entries(d, "e209", &ok, nullptr) == 210 && ok,
        "create 210 files in a directory");
  for (int i = 0; ok && i < 210; i++) {
    numbered(name, 'e', i);
    ok = vfs_unlink(d, name) == 0;
  }
  check(ok && count_entries(d, nullptr, nullptr, nullptr) == 0,
        "remove them all");
  put(d);
  check(vfs_unlink(root, "wdir") == 0, "rmdir the directory");

  v = nullptr;
  check(vfs_create(root, "this-name-is-28-bytes-long.x", V_FILE, &v) == 0 &&
            has_entry(root, "this-name-is-28-bytes-long.x", v),
        "a 28-byte name");
  put(v);
  check(vfs_unlink(root, "this-name-is-28-bytes-long.x") == 0, "remove it");

  // A full disk. Whether removing the files freed everything that writing
  // them took is for your checker to say: run `make fsck` afterwards.
  uint64 total = fill(root, buf);
  check(total > 0, "fill the disk until ENOSPC, and empty it again");
  printf("fs_selftest: the disk took %d KiB of files\r\n", (int)(total / 1024));
}

// ---------------------------------------------------------------------------
// Quest 5: paths and mount points
// ---------------------------------------------------------------------------

static struct vnode* lookup(struct vnode* start, const char* path) {
  struct vnode* v = nullptr;
  if (path_lookup(start, path, &v) != 0) {
    return nullptr;
  }
  return v;
}

static void test_paths(uint8* buf) {
  section("paths and mount points");
  struct vnode* root = lookup(nullptr, "/");
  struct vnode* sel = lookup(nullptr, "/selftest");
  struct vnode* hello = lookup(nullptr, "/selftest/hello.txt");
  struct vnode* fat = lookup(nullptr, "/fat");
  check(root != nullptr && root->mnt == myfs_mnt &&
            root->ino == myfs_mnt->root_ino,
        "/ is the root of your file system");
  check(holds(hello, "Hello from disk/root/selftest!\n", buf),
        "/selftest/hello.txt");
  check(fat != nullptr && fat->mnt == fat_mnt && fat->ino == fat_mnt->root_ino,
        "/fat is the root of FAT");
  if (root == nullptr || sel == nullptr || hello == nullptr || fat == nullptr) {
    put(root);
    put(sel);
    put(hello);
    put(fat);
    return;
  }

  static const char* same_as_hello[] = {
      "//selftest///hello.txt",
      "/selftest/./hello.txt",
      "/selftest/../selftest/hello.txt",
      "/selftest/deep/a/b/c/../../../../hello.txt",
      "/../selftest/hello.txt",
      "/fat/../selftest/hello.txt",
      "/fat/docs/../../selftest/hello.txt",
  };
  for (uint64 i = 0; i < sizeof(same_as_hello) / sizeof(same_as_hello[0]);
       i++) {
    struct vnode* v = lookup(nullptr, same_as_hello[i]);
    check(v == hello, same_as_hello[i]);
    put(v);
  }

  struct vnode* v = lookup(nullptr, "/..");
  check(v == root, "/.. is /");
  put(v);
  v = lookup(nullptr, "/fat/..");
  check(v == root, "/fat/.. is /");
  put(v);
  v = lookup(nullptr, "/fat/docs/..");
  check(v == fat, "/fat/docs/.. is /fat");
  put(v);
  v = lookup(nullptr, "/fat/../fat/README.TXT");
  check(v != nullptr && v->size > 12 && vfs_read(v, 0, buf, 12) == 12 &&
            mem_eq(buf, "This is the ", 12),
        "/fat/../fat/README.TXT");
  put(v);
  v = lookup(nullptr, "/selftest/deep/");
  struct vnode* deep = get(sel, "deep");
  check(v != nullptr && v == deep, "a trailing slash: /selftest/deep/");
  put(v);
  put(deep);

  // Relative paths.
  v = lookup(sel, "deep/a/../a/b/c/leaf.txt");
  check(holds(v, "leaf\n", buf), "deep/a/../a/b/c/leaf.txt, from /selftest");
  put(v);
  v = lookup(sel, "../fat");
  check(v == fat, "../fat, from /selftest");
  put(v);
  v = lookup(sel, ".");
  check(v == sel, "., from /selftest");
  put(v);
  v = lookup(sel, "hello.txt");
  check(v == hello, "hello.txt, from /selftest");
  put(v);

  // Errors.
  struct vnode* x;
  check(path_lookup(nullptr, "/selftest/hello.txt/x", &x) == -ENOTDIR,
        "a file in the middle of a path: ENOTDIR");
  check(path_lookup(nullptr, "/nothing/x", &x) == -ENOENT,
        "a name that does not exist: ENOENT");
  check(path_lookup(sel, "", &x) == -ENOENT, "the empty path: ENOENT");
  char longname[VFS_NAME_MAX + 3];
  longname[0] = '/';
  memset(longname + 1, 'a', VFS_NAME_MAX + 1);
  longname[VFS_NAME_MAX + 2] = '\0';
  check(path_lookup(nullptr, longname, &x) == -ENAMETOOLONG,
        "a name that is too long: ENAMETOOLONG");
  char longpath[VFS_PATH_MAX + 2];
  for (int i = 0; i < VFS_PATH_MAX; i += 2) {
    longpath[i] = '/';
    longpath[i + 1] = '.';
  }
  longpath[VFS_PATH_MAX] = '\0';
  check(path_lookup(nullptr, longpath, &x) == -ENAMETOOLONG,
        "a path that is too long: ENAMETOOLONG");

  // path_parent().
  char name[VFS_NAME_MAX + 1];
  struct vnode* dir = nullptr;
  deep = get(sel, "deep");
  check(path_parent(nullptr, "/selftest/deep/a", &dir, name) == 0 &&
            dir == deep && strcmp(name, "a") == 0,
        "path_parent(\"/selftest/deep/a\")");
  put(dir);
  put(deep);
  dir = nullptr;
  check(path_parent(sel, "hello.txt", &dir, name) == 0 && dir == sel &&
            strcmp(name, "hello.txt") == 0,
        "path_parent(\"hello.txt\"), from /selftest");
  put(dir);
  dir = nullptr;
  check(path_parent(nullptr, "/fat/new.txt", &dir, name) == 0 && dir == fat &&
            strcmp(name, "new.txt") == 0,
        "path_parent(\"/fat/new.txt\")");
  put(dir);
  check(path_parent(nullptr, "/", &x, name) == -EINVAL &&
            path_parent(sel, "deep/..", &x, name) == -EINVAL,
        "path_parent() of \"/\" or \"deep/..\": EINVAL");

  // The mount point.
  bool found;
  check(count_entries(fat, "readme.txt", &found, nullptr) > 0 && found,
        "ls /fat shows FAT's files ...");
  check(count_entries(fat, "hidden.txt", &found, nullptr) >= 0 && !found,
        "... and not what /fat holds on your file system");
  check(vfs_unlink(root, "fat") == -EBUSY, "remove the mount point: EBUSY");

  put(root);
  put(sel);
  put(hello);
  put(fat);
}

// ---------------------------------------------------------------------------
// fs_trace(): a read to follow with GDB
// ---------------------------------------------------------------------------

#define TRACE_OFFSET 600  // in readme.txt's second 512-byte cluster
#define TRACE_BYTES 100

int fs_trace(void) {
  if (fat_mnt == nullptr) {
    printf("fs_trace: FAT is not mounted\r\n");
    return -ENOENT;
  }
  struct vnode* root;
  int err = vfs_root(fat_mnt, &root);
  if (err != 0) {
    return err;
  }
  struct vnode* v;
  err = vfs_dirlookup(root, "readme.txt", &v);
  vfs_put(root);
  if (err != 0) {
    printf("fs_trace: no readme.txt on FAT (error %d)\r\n", err);
    return err;
  }

  // The read. To follow it in GDB: `break vfs_read`, run `fstrace`, and
  // take it from there.
  char buf[TRACE_BYTES + 1];
  struct sd_stats before, after;
  sd_get_stats(&before);
  int64 n = vfs_read(v, TRACE_OFFSET, buf, TRACE_BYTES);
  sd_get_stats(&after);
  vfs_put(v);
  if (n < 0) {
    printf("fs_trace: vfs_read failed (error %d)\r\n", (int)n);
    return (int)n;
  }

  buf[n] = '\0';
  printf("fs_trace: %d bytes at offset %d of readme.txt:\r\n%s\r\n", (int)n,
         TRACE_OFFSET, buf);
  printf(
      "fs_trace: for this read, the SD card read %d sectors, in %d "
      "transfers (%d of which waited for an interrupt)\r\n",
      (int)(after.sectors_read - before.sectors_read),
      (int)(after.irq_transfers + after.polled_transfers -
            before.irq_transfers - before.polled_transfers),
      (int)(after.irq_transfers - before.irq_transfers));
  return 0;
}

// ---------------------------------------------------------------------------

int fs_selftest(void) {
  int level = FS_SELFTEST;
  checks = 0;
  failures = 0;
  struct sd_stats before;
  sd_get_stats(&before);

  uint8* buf = (uint8*)kalloc();
  if (buf == nullptr) {
    printf("fs_selftest: out of memory\r\n");
    return 1;
  }
  if (level >= 1) {
    test_driver(buf);
    test_cache();
    test_fat(buf);
  }
  if (level >= 3) {
    struct vnode* root = nullptr;
    check(myfs_mnt != nullptr && vfs_root(myfs_mnt, &root) == 0,
          "your file system is mounted");
    if (root != nullptr) {
      test_read(root, buf);
      if (level >= 4) {
        test_write(root, buf);
      }
      put(root);
    }
  }
  if (level >= 5) {
    test_paths(buf);
  }
  kfree(buf);

  struct sd_stats after;
  sd_get_stats(&after);
  printf(
      "fs_selftest: the SD card read %d sectors and wrote %d, in %d "
      "transfers\r\n",
      (int)(after.sectors_read - before.sectors_read),
      (int)(after.sectors_written - before.sectors_written),
      (int)(after.irq_transfers + after.polled_transfers -
            before.irq_transfers - before.polled_transfers));
  printf("fs_selftest: %s: %d of %d checks failed\r\n",
         failures ? "FAILED" : "passed", failures, checks);
  return failures;
}
