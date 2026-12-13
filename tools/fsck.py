#!/usr/bin/env python3
"""Check a file system image against docs/fs-design.md.

    tools/fsck.py IMAGE
    tools/fsck.py --dump IMAGE

Checks every rule in the design doc and prints one line per problem.
--dump first prints the superblock, every inode in use (with its blocks)
and the directory tree, reading as much of a damaged image as it can, then
runs the same checks.

Each problem is printed on its own line (control characters in names are
escaped), followed by a summary line.

Exit status: 0 if the image is clean, 1 if it has errors, 2 if IMAGE cannot
be read, the arguments are wrong, or fsck itself fails.

Uses only the Python standard library.
"""

import argparse
import mmap
import struct
import sys

BLOCK_SIZE = 4096
NAME_SIZE = 250
NDIRECT = 11
FS_MAGIC = 0x5346524E

T_FREE = 0
T_FILE = 1
T_DIR = 2
TYPE_NAMES = {T_FREE: "free", T_FILE: "file", T_DIR: "dir"}

ROOT_INO = 1

INODE_SIZE = 64
DIRENT_SIZE = 256
INODES_PER_BLOCK = BLOCK_SIZE // INODE_SIZE          # 64
DIRENTS_PER_BLOCK = BLOCK_SIZE // DIRENT_SIZE        # 16
PTRS_PER_BLOCK = BLOCK_SIZE // 4                     # 1024
BITS_PER_BLOCK = BLOCK_SIZE * 8                      # 32768
DATA_BLOCKS_PER_INODE = 4

MAX_FILE_BLOCKS = NDIRECT + PTRS_PER_BLOCK + PTRS_PER_BLOCK * PTRS_PER_BLOCK
MAX_FILE_SIZE = MAX_FILE_BLOCKS * BLOCK_SIZE
MAX_DIR_SIZE = MAX_FILE_BLOCKS * DIRENTS_PER_BLOCK * DIRENT_SIZE

# magic, ninodes, ndata_blocks, ninode_bm, nblock_bm, inodes_free, blocks_free
SUPERBLOCK_FMT = "<IIIIIII"
INODE_FMT = "<HH" + "I" * NDIRECT + "IIQ"
DIRENT_HDR_FMT = "<IBB"


def ceil_div(a, b):
    return -(-a // b)


def ranges(nums):
    """'3-7, 9, 12-13' for a sorted list of integers."""
    out = []
    start = prev = None
    for n in nums:
        if start is None:
            start = prev = n
        elif n == prev + 1:
            prev = n
        else:
            out.append(f"{start}" if start == prev else f"{start}-{prev}")
            start = prev = n
    if start is not None:
        out.append(f"{start}" if start == prev else f"{start}-{prev}")
    return ", ".join(out) if out else "none"


class Layout:
    """The layout the design doc gives a file system of n blocks."""

    def __init__(self, n):
        self.n = n
        self.bbitmap_blocks = ceil_div(n, BITS_PER_BLOCK)
        d = ((n - 1) * 131072 - 4 * n) // 131589
        while d > 0 and self._total(d) > n:
            d -= 1
        self.ndata = d
        self.ninodes = ceil_div(d, DATA_BLOCKS_PER_INODE)
        self.ibitmap_start = 1
        self.ibitmap_blocks = ceil_div(self.ninodes, BITS_PER_BLOCK)
        self.bbitmap_start = self.ibitmap_start + self.ibitmap_blocks
        self.inode_start = self.bbitmap_start + self.bbitmap_blocks
        self.inode_blocks = ceil_div(self.ninodes, INODES_PER_BLOCK)
        self.data_start = self.inode_start + self.inode_blocks
        self.data_end = self.data_start + self.ndata

    def _total(self, d):
        ninodes = ceil_div(d, DATA_BLOCKS_PER_INODE)
        return (1 + ceil_div(ninodes, BITS_PER_BLOCK) + self.bbitmap_blocks
                + ceil_div(ninodes, INODES_PER_BLOCK) + d)


class Inode:
    def __init__(self, ino, raw):
        v = struct.unpack(INODE_FMT, raw)
        self.ino = ino
        self.type = v[0]
        self.nlink = v[1]
        self.direct = list(v[2:2 + NDIRECT])
        self.indirect = v[2 + NDIRECT]
        self.dindirect = v[3 + NDIRECT]
        self.size = v[4 + NDIRECT]
        # Filled in by FS.map_blocks():
        self.data = []          # data blocks, in file order (0 = missing)
        self.meta = []          # indirect and double-indirect blocks
        self.extra = []         # blocks (data or pointer) past its size


class FS:
    def __init__(self, img):
        self.img = img
        self.errors = []
        self.n = len(img) // BLOCK_SIZE
        self.L = None
        self.inodes = {}
        self.tree = []          # (depth, name, ino, type) for --dump
        self.dirs = {}          # dir ino -> [(slot, ino, type, name)]

    def error(self, msg):
        # One problem, one line: a name in an image may hold a newline or
        # other control character, so escape them.
        self.errors.append("".join(
            c if c.isprintable() else repr(c)[1:-1] for c in msg))

    def block(self, b):
        return self.img[b * BLOCK_SIZE:(b + 1) * BLOCK_SIZE]

    def bit(self, bitmap, i):
        return (bitmap[i >> 3] >> (i & 7)) & 1

    # -- superblock and layout -------------------------------------------

    def read_superblock(self):
        """Returns False if the layout cannot be trusted enough to go on."""
        if self.n < 2:
            self.error(f"image is {len(self.img)} bytes: too small to hold "
                       f"a file system")
            return False
        (self.magic, self.sb_ninodes, self.sb_ndata, self.sb_ninode_bm,
         self.sb_nblock_bm, self.sb_inodes_free,
         self.sb_blocks_free) = struct.unpack_from(
            SUPERBLOCK_FMT, self.img, 0)
        L = self.L = Layout(self.n)
        # A wrong count is reported, but the rest is still checked against
        # the layout the image's size determines. A wrong magic number means
        # this is probably not our file system at all: stop there.
        for name, got, want in (("ninodes", self.sb_ninodes, L.ninodes),
                                ("n_datablocks", self.sb_ndata, L.ndata),
                                ("ninode_bm", self.sb_ninode_bm,
                                 L.ibitmap_blocks),
                                ("nblock_bm", self.sb_nblock_bm,
                                 L.bbitmap_blocks)):
            if got != want:
                self.error(f"superblock: {name} is {got}, but a file system "
                           f"of {self.n} blocks has {want}")
        if L.ndata < 1:
            self.error(f"{self.n} blocks is too small for a file system")
            return False
        if self.magic != FS_MAGIC:
            self.error(f"superblock: magic is {self.magic:#010x}, not "
                       f"{FS_MAGIC:#010x}: not this file system")
            return False
        return True

    # -- inodes and their blocks ------------------------------------------

    def read_inodes(self):
        L = self.L
        base = L.inode_start * BLOCK_SIZE
        for ino in range(L.ninodes):
            off = base + ino * INODE_SIZE
            self.inodes[ino] = Inode(ino, self.img[off:off + INODE_SIZE])

    def valid_block(self, b):
        return self.L.data_start <= b < self.L.data_end

    def ptrs(self, b):
        return list(struct.unpack_from(f"<{PTRS_PER_BLOCK}I", self.img,
                                       b * BLOCK_SIZE))

    def map_blocks(self, ip, what):
        """Find ip's data and pointer blocks, checking that it has at least
        ceil(size / 4096) data blocks and no holes.

        Blocks past the size are allowed (the design: an inode has at least
        that many blocks, and only the first ones hold valid data). The
        kernel keeps them when freeing fails. They must carry on from the
        valid blocks with no hole, and pointer blocks may be left over too,
        even empty ones. They are recorded in ip.extra, so that they count
        as the inode's own."""
        nblocks = ceil_div(ip.size, BLOCK_SIZE)
        if nblocks > MAX_FILE_BLOCKS:
            self.error(f"{what}: size {ip.size} is larger than the largest "
                       f"file ({MAX_FILE_SIZE} bytes)")
            nblocks = MAX_FILE_BLOCKS
        # The first file position past the size that has no block: a block
        # after it would be a hole.
        tail_end = [None]

        def take(pos, b, kind):
            """Data block number pos is b."""
            if pos < nblocks:
                if b == 0:
                    self.error(f"{what}: hole: block {pos} of {nblocks} is "
                               f"missing ({kind} is 0)")
                elif not self.valid_block(b):
                    self.error(f"{what}: block {pos} is {b}, outside the "
                               f"data blocks ({self.L.data_start}-"
                               f"{self.L.data_end - 1})")
                    b = 0
                ip.data.append(b)
            elif b == 0:
                if tail_end[0] is None:
                    tail_end[0] = pos
            elif tail_end[0] is not None:
                self.error(f"{what}: hole past its size: block {pos} is {b} "
                           f"({kind}), but block {tail_end[0]} is missing")
                if self.valid_block(b):
                    ip.extra.append(b)
            elif not self.valid_block(b):
                self.error(f"{what}: block {pos} (past its size) is {b}, "
                           f"outside the data blocks ({self.L.data_start}-"
                           f"{self.L.data_end - 1})")
            else:
                ip.extra.append(b)

        def absent(start, count):
            """Positions [start, start + count) have no pointer block."""
            if count <= 0:
                return
            ip.data.extend([0] * max(0, min(nblocks, start + count) - start))
            if start + count > nblocks and tail_end[0] is None:
                tail_end[0] = max(start, nblocks)

        def ptr_block(b, start, kind):
            """Check pointer block b, whose first data block is file block
            start; return its pointers or None."""
            needed = nblocks > start
            if b == 0:
                if needed:
                    self.error(f"{what}: {kind} block is 0, but size "
                               f"{ip.size} needs one")
                return None
            if not self.valid_block(b):
                self.error(f"{what}: {kind} block {b} is outside the data "
                           f"blocks" + ("" if needed else " (past its size)"))
                return None
            if needed:
                ip.meta.append(b)
            else:
                ip.extra.append(b)
            return self.ptrs(b)

        for i, b in enumerate(ip.direct):
            take(i, b, f"direct[{i}]")

        pos = NDIRECT
        p = ptr_block(ip.indirect, pos, "indirect")
        if p is not None:
            for i, b in enumerate(p):
                take(pos + i, b, f"indirect[{i}]")
        else:
            absent(pos, PTRS_PER_BLOCK)

        pos = NDIRECT + PTRS_PER_BLOCK
        dp = ptr_block(ip.dindirect, pos, "double-indirect")
        if dp is not None:
            for j, ib in enumerate(dp):
                start = pos + j * PTRS_PER_BLOCK
                p = ptr_block(ib, start, f"double-indirect[{j}] indirect")
                if p is not None:
                    for i, b in enumerate(p):
                        take(start + i, b, f"double-indirect[{j}][{i}]")
                else:
                    absent(start, PTRS_PER_BLOCK)
        else:
            absent(pos, MAX_FILE_BLOCKS - pos)

    # -- directory tree ---------------------------------------------------

    def read_dir(self, ip, path):
        """Return the directory's live entries as (slot, ino, type, name)."""
        if ip.size % DIRENT_SIZE:
            self.error(f"{path}: directory size {ip.size} is not a multiple "
                       f"of {DIRENT_SIZE}")
        if ip.size > MAX_DIR_SIZE:
            self.error(f"{path}: directory size {ip.size} is larger than "
                       f"the largest directory ({MAX_DIR_SIZE} bytes)")
        nslots = min(ip.size, MAX_DIR_SIZE) // DIRENT_SIZE
        entries = []
        for slot in range(nslots):
            b = ip.data[slot // DIRENTS_PER_BLOCK] \
                if slot // DIRENTS_PER_BLOCK < len(ip.data) else 0
            if b == 0:
                continue        # already reported as a missing block
            off = b * BLOCK_SIZE + (slot % DIRENTS_PER_BLOCK) * DIRENT_SIZE
            eino, etype, nsize = struct.unpack_from(DIRENT_HDR_FMT,
                                                    self.img, off)
            raw = self.img[off + 6:off + DIRENT_SIZE]
            where = f"{path}: entry {slot}"
            if (eino == 0) != (etype == T_FREE):
                self.error(f"{where}: inode {eino} with type {etype} (inode "
                           f"0 if and only if type 0)")
                continue
            if eino == 0:
                continue
            if etype not in (T_FILE, T_DIR):
                self.error(f"{where}: unknown type {etype}")
                continue
            if not 2 <= nsize <= NAME_SIZE:
                self.error(f"{where}: name_size {nsize} (must be 2-"
                           f"{NAME_SIZE}, counting the nul)")
                continue
            name = bytes(raw[:nsize - 1])
            if raw[nsize - 1] != 0:
                self.error(f"{where}: name is not nul-terminated at "
                           f"name_size {nsize}")
            if b"\0" in name:
                self.error(f"{where}: name has a nul before name_size")
            entries.append((slot, eino, etype, name))
        return entries

    def walk(self):
        """Walk the tree from the root. Returns the set of reachable inodes
        and the number of directory entries that refer to each inode."""
        L = self.L
        root = self.inodes[ROOT_INO]
        refs = {}
        parent_of = {ROOT_INO: ROOT_INO}
        subdirs = {}
        reachable = {ROOT_INO}
        if root.type != T_DIR:
            self.error(f"root inode {ROOT_INO} has type {root.type}, not a "
                       f"directory")
            return reachable, refs, subdirs
        self.map_blocks(root, "/")
        stack = [(ROOT_INO, "/", 0)]
        while stack:
            dino, path, depth = stack.pop()
            dip = self.inodes[dino]
            entries = self.read_dir(dip, path)
            self.dirs[dino] = entries
            nsub = 0
            names = {}
            # . and .. must be entries 0 and 1.
            by_slot = {e[0]: e for e in entries}
            for slot, want_name, want_ino, label in (
                    (0, b".", dino, "itself"),
                    (1, b"..", parent_of[dino], "its parent")):
                e = by_slot.get(slot)
                if e is None:
                    self.error(f"{path}: entry {slot} is not "
                               f"{want_name.decode()!r}")
                elif e[3] != want_name or e[1] != want_ino or e[2] != T_DIR:
                    self.error(f"{path}: entry {slot} is {e[3]!r} -> inode "
                               f"{e[1]} (type {e[2]}), not "
                               f"{want_name.decode()!r} -> inode {want_ino} "
                               f"({label})")
            for slot, eino, etype, name in entries:
                refs[eino] = refs.get(eino, 0) + 1
                if name in names:
                    self.error(f"{path}: name {name!r} appears twice "
                               f"(entries {names[name]} and {slot})")
                names[name] = slot
                if slot < 2:
                    continue
                cpath = path.rstrip("/") + "/" + name.decode(
                    errors="backslashreplace")
                if name in (b".", b".."):
                    self.error(f"{path}: entry {slot} is named {name!r}, "
                               f"which only entries 0 and 1 may be")
                    continue
                if eino >= L.ninodes:
                    self.error(f"{cpath}: inode {eino} is out of range "
                               f"(there are {L.ninodes})")
                    continue
                cip = self.inodes[eino]
                if cip.type != etype:
                    self.error(f"{cpath}: entry type {etype} does not match "
                               f"inode {eino}'s type {cip.type}")
                    continue
                self.tree.append((depth + 1, name, eino, etype))
                if etype == T_DIR:
                    nsub += 1
                    if eino in parent_of or eino == ROOT_INO:
                        self.error(f"{cpath}: directory inode {eino} is "
                                   f"already in the tree (directories have "
                                   f"exactly one parent)")
                        continue
                    parent_of[eino] = dino
                    reachable.add(eino)
                    self.map_blocks(cip, cpath)
                    stack.append((eino, cpath, depth + 1))
                elif eino not in reachable:
                    reachable.add(eino)
                    self.map_blocks(cip, cpath)
            subdirs[dino] = nsub
        return reachable, refs, subdirs

    # -- the checks --------------------------------------------------------

    def check(self):
        if not self.read_superblock():
            return
        L = self.L
        self.read_inodes()
        ibitmap = self.img[L.ibitmap_start * BLOCK_SIZE:
                           L.bbitmap_start * BLOCK_SIZE]
        bbitmap = self.img[L.bbitmap_start * BLOCK_SIZE:
                           L.inode_start * BLOCK_SIZE]

        for ino, ip in self.inodes.items():
            if ip.type not in TYPE_NAMES:
                self.error(f"inode {ino}: unknown type {ip.type}")

        reachable, refs, subdirs = self.walk()

        # Link counts: entries that refer to the inode; for a directory
        # that is also 2 + its number of subdirectories.
        for ino in sorted(reachable):
            ip = self.inodes[ino]
            want = refs.get(ino, 0)
            if ip.nlink != want:
                self.error(f"inode {ino}: nlink is {ip.nlink}, but {want} "
                           f"directory entries refer to it")
            if ip.type == T_DIR and ino in subdirs \
                    and ip.nlink != 2 + subdirs[ino]:
                self.error(f"inode {ino}: directory nlink is {ip.nlink}, "
                           f"not 2 + {subdirs[ino]} subdirectories")

        # The inode bitmap: inode 0 is in use, and so is exactly every
        # reachable inode; bits past the last inode are set.
        if not self.bit(ibitmap, 0):
            self.error("inode bitmap: inode 0 is marked free")
        # Inode 0 is the one exception to "a T_FREE inode is free in the
        # bitmap": the doc requires its bit to be set.
        free_but_used, used_not_reached, free_type_used = [], [], []
        for ino in range(1, L.ninodes):
            used = self.bit(ibitmap, ino)
            itype = self.inodes[ino].type
            if ino in reachable and not used:
                free_but_used.append(ino)
            elif used and itype == T_FREE:
                free_type_used.append(ino)
            elif used and ino not in reachable:
                used_not_reached.append(ino)
            elif not used and itype != T_FREE:
                self.error(f"inode {ino}: marked free but has type {itype}")
        if free_but_used:
            self.error(f"inode bitmap: reachable inodes marked free: "
                       f"{ranges(free_but_used)}")
        if free_type_used:
            self.error(f"inode bitmap: inodes of type free marked in use: "
                       f"{ranges(free_type_used)}")
        if used_not_reached:
            self.error(f"inode bitmap: inodes marked in use but not "
                       f"reachable from the root (leaked): "
                       f"{ranges(used_not_reached)}")
        tail = [i for i in range(L.ninodes, L.ibitmap_blocks * BITS_PER_BLOCK)
                if not self.bit(ibitmap, i)]
        if tail:
            self.error(f"inode bitmap: bits past the last inode are clear: "
                       f"{ranges(tail)}")

        # Blocks: no block belongs to two inodes (or twice to one). Blocks
        # an inode keeps past its size count as its own, so they are not
        # reported as leaked.
        owner = {}
        for ino in sorted(reachable):
            ip = self.inodes[ino]
            for b in ip.meta + [b for b in ip.data if b] + ip.extra:
                if b in owner:
                    other = owner[b]
                    self.error(f"block {b} is used by inode {other}"
                               + (" twice" if other == ino
                                  else f" and inode {ino}"))
                else:
                    owner[b] = ino

        # The block bitmap: metadata blocks, leftover blocks and bits past
        # the end are set; in the data region, exactly the blocks in use.
        meta_clear = [b for b in range(L.data_start)
                      if not self.bit(bbitmap, b)]
        if meta_clear:
            self.error(f"block bitmap: metadata blocks marked free: "
                       f"{ranges(meta_clear)}")
        left_clear = [b for b in range(L.data_end, L.n)
                      if not self.bit(bbitmap, b)]
        if left_clear:
            self.error(f"block bitmap: unusable blocks after the data "
                       f"blocks marked free: {ranges(left_clear)}")
        tail = [i for i in range(L.n, L.bbitmap_blocks * BITS_PER_BLOCK)
                if not self.bit(bbitmap, i)]
        if tail:
            self.error(f"block bitmap: bits past the last block are clear: "
                       f"{ranges(tail)}")
        free_but_used, leaked = [], []
        for b in range(L.data_start, L.data_end):
            used = self.bit(bbitmap, b)
            if b in owner and not used:
                free_but_used.append(b)
            elif used and b not in owner:
                leaked.append(b)
        if free_but_used:
            self.error(f"block bitmap: blocks in use marked free: "
                       f"{ranges(free_but_used)}")
        if leaked:
            self.error(f"block bitmap: blocks marked in use but not used by "
                       f"any reachable inode (leaked): {ranges(leaked)}")

        # The free counts match the bitmaps.
        ifree = sum(1 - self.bit(ibitmap, i) for i in range(L.ninodes))
        if self.sb_inodes_free != ifree:
            self.error(f"superblock: inodes_free is {self.sb_inodes_free}, "
                       f"but the inode bitmap has {ifree} free")
        bfree = sum(1 - self.bit(bbitmap, b) for b in range(L.n))
        if self.sb_blocks_free != bfree:
            self.error(f"superblock: blocks_free is {self.sb_blocks_free}, "
                       f"but the block bitmap has {bfree} free")

        self.reachable = reachable
        self.ibitmap = ibitmap

    # -- --dump -----------------------------------------------------------

    def dump(self, out):
        if self.L is None:
            print("(no superblock: the image is too small)", file=out)
            return
        L = self.L
        print("superblock", file=out)
        print(f"  magic         {self.magic:#010x}", file=out)
        print(f"  ninodes       {self.sb_ninodes}", file=out)
        print(f"  n_datablocks  {self.sb_ndata}", file=out)
        print(f"  ninode_bm     {self.sb_ninode_bm}", file=out)
        print(f"  nblock_bm     {self.sb_nblock_bm}", file=out)
        print(f"  inodes_free   {self.sb_inodes_free}", file=out)
        print(f"  blocks_free   {self.sb_blocks_free}", file=out)
        print(f"layout for {L.n} blocks ({L.n * BLOCK_SIZE} bytes)", file=out)
        print(f"  superblock    0", file=out)
        print(f"  inode bitmap  {L.ibitmap_start}-{L.bbitmap_start - 1}",
              file=out)
        print(f"  block bitmap  {L.bbitmap_start}-{L.inode_start - 1}",
              file=out)
        print(f"  inode table   {L.inode_start}-{L.data_start - 1} "
              f"({L.ninodes} inodes)", file=out)
        print(f"  data blocks   {L.data_start}-{L.data_end - 1} "
              f"({L.ndata} blocks)", file=out)
        if L.data_end < L.n:
            print(f"  unused        {L.data_end}-{L.n - 1}", file=out)
        if not self.inodes:
            return

        ibitmap = self.img[L.ibitmap_start * BLOCK_SIZE:
                           L.bbitmap_start * BLOCK_SIZE]
        print("\ninodes in use (marked in the bitmap, or not of type free)",
              file=out)
        for ino in range(1, L.ninodes):
            ip = self.inodes[ino]
            used = self.bit(ibitmap, ino)
            if not used and ip.type == T_FREE:
                continue
            tname = TYPE_NAMES.get(ip.type, f"type {ip.type}")
            flags = []
            if not used:
                flags.append("NOT IN BITMAP")
            if ino not in getattr(self, "reachable", ()):
                flags.append("unreachable")
            print(f"  inode {ino}: {tname}, nlink {ip.nlink}, size {ip.size}"
                  + (f"  [{', '.join(flags)}]" if flags else ""), file=out)
            if ip.data or ip.meta:
                data = [b for b in ip.data if b]
                print(f"    data blocks ({len(data)}): {ranges(data)}",
                      file=out)
                if ip.meta:
                    print(f"    pointer blocks: indirect {ip.indirect}, "
                          f"double-indirect {ip.dindirect}, all "
                          f"{ranges(sorted(ip.meta))}", file=out)
            else:
                print(f"    direct {[b for b in ip.direct if b] or 'none'}, "
                      f"indirect {ip.indirect}, double-indirect "
                      f"{ip.dindirect}", file=out)
            if ip.extra:
                print(f"    kept past its size ({len(ip.extra)}): "
                      f"{ranges(sorted(ip.extra))}", file=out)

        print("\ndirectory tree (inode, type, size, nlink)", file=out)
        root = self.inodes.get(ROOT_INO)
        if root is None or ROOT_INO not in self.dirs:
            print("  (the root is not a readable directory)", file=out)
            return
        self.dump_dir(ROOT_INO, "/", 0, out)

    def dump_dir(self, dino, name, depth, out, seen=None):
        seen = seen if seen is not None else set()
        seen.add(dino)
        ip = self.inodes[dino]
        nslots = ip.size // DIRENT_SIZE
        entries = self.dirs.get(dino, [])
        print(f"{'  ' * (depth + 1)}{name}  (inode {dino}, dir, "
              f"{len(entries)} entries in {nslots} slots, nlink {ip.nlink})",
              file=out)
        for slot, eino, etype, ename in entries:
            if slot < 2:
                continue
            text = ename.decode(errors="backslashreplace")
            cip = self.inodes.get(eino)
            if etype == T_DIR and eino in self.dirs and eino not in seen:
                self.dump_dir(eino, text + "/", depth + 1, out, seen)
            elif cip is not None:
                tname = TYPE_NAMES.get(cip.type, f"type {cip.type}")
                print(f"{'  ' * (depth + 2)}{text}  (inode {eino}, {tname}, "
                      f"{cip.size} bytes, nlink {cip.nlink})", file=out)
            else:
                print(f"{'  ' * (depth + 2)}{text}  (inode {eino}: out of "
                      f"range)", file=out)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        self.print_usage(sys.stderr)
        print(f"fsck: {message}", file=sys.stderr)
        sys.exit(2)


def main():
    p = Parser(description="Check a file system image (docs/fs-design.md).")
    p.add_argument("--dump", action="store_true",
                   help="print the superblock, inodes and directory tree")
    p.add_argument("image")
    args = p.parse_args()

    try:
        with open(args.image, "rb") as f:
            size = f.seek(0, 2)
            img = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) \
                if size else b""
    except OSError as e:
        print(f"fsck: {args.image}: {e.strerror}", file=sys.stderr)
        sys.exit(2)

    fs = FS(img)
    try:
        fs.check()
    except Exception:
        # A bug in fsck is not a problem in the image: exit 2, not 1.
        import traceback
        traceback.print_exc()
        print(f"fsck: {args.image}: internal error while checking",
              file=sys.stderr)
        sys.exit(2)
    if args.dump:
        fs.dump(sys.stdout)
        print(file=sys.stdout)

    for msg in fs.errors:
        print(f"fsck: {msg}")
    if fs.errors:
        print(f"fsck: {args.image}: {len(fs.errors)} error"
              f"{'s' if len(fs.errors) != 1 else ''}")
        sys.exit(1)
    print(f"fsck: {args.image}: clean")


if __name__ == "__main__":
    main()
