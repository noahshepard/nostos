#!/usr/bin/env python3
"""Make a file system image, as described in docs/fs-design.md.

    tools/mkfs.py IMAGE --size BYTES --root DIR

Creates IMAGE, exactly BYTES long, formats it, and copies the directory tree
DIR into it. Symbolic links and other special files are skipped silently, as
is every name that starts with a dot. Hard links to the same file share one
inode. Exits with status 0 on success; otherwise prints a message to stderr,
removes IMAGE, and exits with a nonzero status.

Uses only the Python standard library.
"""

import argparse
import os
import stat
import struct
import sys

BLOCK_SIZE = 4096
NAME_SIZE = 250                 # bytes in dir_entry.name, nul included
NDIRECT = 11
FS_MAGIC = 0x5346524E

T_FREE = 0
T_FILE = 1
T_DIR = 2

ROOT_INO = 1

INODE_SIZE = 64
DIRENT_SIZE = 256
INODES_PER_BLOCK = BLOCK_SIZE // INODE_SIZE          # 64
DIRENTS_PER_BLOCK = BLOCK_SIZE // DIRENT_SIZE        # 16
PTRS_PER_BLOCK = BLOCK_SIZE // 4                     # 1024
BITS_PER_BLOCK = BLOCK_SIZE * 8                      # 32768
DATA_BLOCKS_PER_INODE = 4

MAX_FILE_BLOCKS = NDIRECT + PTRS_PER_BLOCK + PTRS_PER_BLOCK * PTRS_PER_BLOCK
MAX_DIR_ENTRIES = MAX_FILE_BLOCKS * DIRENTS_PER_BLOCK

# magic, ninodes, ndata_blocks, ninode_bm, nblock_bm, inodes_free, blocks_free
SUPERBLOCK_FMT = "<IIIIIII"
INODE_FMT = "<HH" + "I" * NDIRECT + "IIQ"
DIRENT_HDR_FMT = "<IBB"

assert struct.calcsize(SUPERBLOCK_FMT) == 28
assert struct.calcsize(INODE_FMT) == INODE_SIZE
assert struct.calcsize(DIRENT_HDR_FMT) + NAME_SIZE == DIRENT_SIZE


class MkfsError(Exception):
    pass


def ceil_div(a, b):
    return -(-a // b)


class Layout:
    """Where everything goes in a file system of n blocks."""

    def __init__(self, n):
        self.n = n
        self.bbitmap_blocks = ceil_div(n, BITS_PER_BLOCK)
        # The design doc's estimate, then decrement until everything fits.
        d = ((n - 1) * 131072 - 4 * n) // 131589
        while d > 0 and self._total(d) > n:
            d -= 1
        if d < 1:
            raise MkfsError(f"{n} blocks is too small for a file system")
        self.ndata = d
        self.ninodes = ceil_div(d, DATA_BLOCKS_PER_INODE)
        self.ibitmap_start = 1
        self.ibitmap_blocks = ceil_div(self.ninodes, BITS_PER_BLOCK)
        self.bbitmap_start = self.ibitmap_start + self.ibitmap_blocks
        self.inode_start = self.bbitmap_start + self.bbitmap_blocks
        self.inode_blocks = ceil_div(self.ninodes, INODES_PER_BLOCK)
        self.data_start = self.inode_start + self.inode_blocks
        self.data_end = self.data_start + self.ndata
        assert self.data_end <= n

    def _total(self, d):
        ninodes = ceil_div(d, DATA_BLOCKS_PER_INODE)
        return (1 + ceil_div(ninodes, BITS_PER_BLOCK) + self.bbitmap_blocks
                + ceil_div(ninodes, INODES_PER_BLOCK) + d)


class Bitmap:
    """nbits real bits in nblocks blocks; bit i is bit i%8 of byte i/8
    (LSB first), 1 means in use. Bits past nbits are set."""

    def __init__(self, nbits, nblocks):
        self.bits = bytearray(nblocks * BLOCK_SIZE)
        for i in range(nbits, nblocks * BITS_PER_BLOCK):
            self.set(i)

    def set(self, i):
        self.bits[i >> 3] |= 1 << (i & 7)


class Inode:
    def __init__(self, itype):
        self.type = itype
        self.nlink = 0
        self.blocks = []        # data blocks, in file order
        self.indirect = 0
        self.dindirect = 0
        self.dind_ptrs = []     # indirect blocks under dindirect
        self.size = 0


class Image:
    def __init__(self, f, layout):
        self.f = f
        self.L = layout
        self.ibitmap = Bitmap(layout.ninodes, layout.ibitmap_blocks)
        self.bbitmap = Bitmap(layout.n, layout.bbitmap_blocks)
        # Metadata blocks, and any blocks left over after the data region,
        # are in use.
        for b in range(layout.data_start):
            self.bbitmap.set(b)
        for b in range(layout.data_end, layout.n):
            self.bbitmap.set(b)
        self.inodes = {}        # inode number -> Inode
        self.next_inode = 0
        self.next_block = layout.data_start
        self.hardlinks = {}     # (st_dev, st_ino) -> inode number
        self.alloc_inode(T_FREE)        # inode 0 is never used

    # -- allocation -----------------------------------------------------

    def alloc_inode(self, itype):
        if self.next_inode >= self.L.ninodes:
            raise MkfsError(f"out of inodes (the file system has "
                            f"{self.L.ninodes})")
        ino = self.next_inode
        self.next_inode += 1
        self.ibitmap.set(ino)
        self.inodes[ino] = Inode(itype)
        return ino

    def alloc_block(self):
        if self.next_block >= self.L.data_end:
            raise MkfsError(f"out of space (the file system has "
                            f"{self.L.ndata} data blocks)")
        b = self.next_block
        self.next_block += 1
        self.bbitmap.set(b)
        return b

    def append_block(self, ip, data, what):
        """Allocate the next data block of ip and write data to it.

        Pointer blocks are allocated just before the first data block they
        point to: direct blocks, the indirect block, its data blocks, the
        double-indirect block, then each indirect block followed by its
        data blocks.
        """
        k = len(ip.blocks)
        if k >= MAX_FILE_BLOCKS:
            raise MkfsError(f"{what}: too large (at most {MAX_FILE_BLOCKS} "
                            f"blocks)")
        if k == NDIRECT:
            ip.indirect = self.alloc_block()
        elif k >= NDIRECT + PTRS_PER_BLOCK:
            j = k - NDIRECT - PTRS_PER_BLOCK
            if j == 0:
                ip.dindirect = self.alloc_block()
            if j % PTRS_PER_BLOCK == 0:
                ip.dind_ptrs.append(self.alloc_block())
        b = self.alloc_block()
        self.write_block(b, data)
        ip.blocks.append(b)

    # -- writing --------------------------------------------------------

    def write_block(self, bno, data):
        assert len(data) <= BLOCK_SIZE
        self.f.seek(bno * BLOCK_SIZE)
        self.f.write(data)

    def write_ptrs(self, bno, ptrs):
        self.write_block(bno, struct.pack(f"<{len(ptrs)}I", *ptrs))

    def write_inode(self, ino, ip):
        bl = ip.blocks
        direct = bl[:NDIRECT] + [0] * max(0, NDIRECT - len(bl))
        if ip.indirect:
            self.write_ptrs(ip.indirect, bl[NDIRECT:NDIRECT + PTRS_PER_BLOCK])
        if ip.dindirect:
            self.write_ptrs(ip.dindirect, ip.dind_ptrs)
            rest = bl[NDIRECT + PTRS_PER_BLOCK:]
            for i, pb in enumerate(ip.dind_ptrs):
                self.write_ptrs(pb, rest[i * PTRS_PER_BLOCK:
                                         (i + 1) * PTRS_PER_BLOCK])
        raw = struct.pack(INODE_FMT, ip.type, ip.nlink, *direct,
                          ip.indirect, ip.dindirect, ip.size)
        self.f.seek(self.L.inode_start * BLOCK_SIZE + ino * INODE_SIZE)
        self.f.write(raw)

    # -- copying the tree -----------------------------------------------

    def add_file(self, path, st):
        key = (st.st_dev, st.st_ino)
        if st.st_nlink > 1 and key in self.hardlinks:
            return self.hardlinks[key]
        ino = self.alloc_inode(T_FILE)
        ip = self.inodes[ino]
        try:
            with open(path, "rb") as src:
                while True:
                    chunk = src.read(BLOCK_SIZE)
                    if not chunk:
                        break
                    self.append_block(ip, chunk, path)
                    ip.size += len(chunk)
        except OSError as e:
            raise MkfsError(f"{path}: {e.strerror}") from e
        if st.st_nlink > 1:
            self.hardlinks[key] = ino
        return ino

    def add_dir(self, path, ino, parent_ino):
        """Copy the directory at path into inode ino (already allocated)."""
        try:
            names = os.listdir(path)
        except OSError as e:
            raise MkfsError(f"{path}: {e.strerror}") from e

        entries = [(ino, T_DIR, b"."), (parent_ino, T_DIR, b"..")]
        for name in names:
            if name.startswith("."):
                continue
            child = os.path.join(path, name)
            try:
                st = os.lstat(child)
            except OSError as e:
                raise MkfsError(f"{child}: {e.strerror}") from e
            bname = os.fsencode(name)
            if stat.S_ISREG(st.st_mode):
                etype = T_FILE
            elif stat.S_ISDIR(st.st_mode):
                etype = T_DIR
            else:
                continue        # symbolic links, devices, ...: skip
            if len(bname) + 1 > NAME_SIZE:
                raise MkfsError(f"{child}: name longer than "
                                f"{NAME_SIZE - 1} bytes")
            if etype == T_FILE:
                cino = self.add_file(child, st)
            else:
                cino = self.alloc_inode(T_DIR)
                self.add_dir(child, cino, ino)
            entries.append((cino, etype, bname))

        if len(entries) > MAX_DIR_ENTRIES:
            raise MkfsError(f"{path}: too many entries")

        for eino, _, _ in entries:
            self.inodes[eino].nlink += 1

        ip = self.inodes[ino]
        for i in range(0, len(entries), DIRENTS_PER_BLOCK):
            data = bytearray()
            for eino, etype, ename in entries[i:i + DIRENTS_PER_BLOCK]:
                data += struct.pack(DIRENT_HDR_FMT, eino, etype,
                                    len(ename) + 1)
                data += ename.ljust(NAME_SIZE, b"\0")
            self.append_block(ip, bytes(data), path)
        ip.size = len(entries) * DIRENT_SIZE

    def finish(self):
        L = self.L
        for ino, ip in self.inodes.items():
            if ip.type != T_FREE:
                self.write_inode(ino, ip)
        inodes_free = L.ninodes - len(self.inodes)
        blocks_free = L.data_end - self.next_block
        sb = struct.pack(SUPERBLOCK_FMT, FS_MAGIC, L.ninodes, L.ndata,
                         L.ibitmap_blocks, L.bbitmap_blocks, inodes_free,
                         blocks_free)
        self.write_block(0, sb)
        self.f.seek(L.ibitmap_start * BLOCK_SIZE)
        self.f.write(self.ibitmap.bits)
        self.f.seek(L.bbitmap_start * BLOCK_SIZE)
        self.f.write(self.bbitmap.bits)


def mkfs(image, size, root):
    if size < 0:
        raise MkfsError(f"size must not be negative (got {size})")
    n = size // BLOCK_SIZE      # a partial block at the end is ignored
    if n >= 1 << 32:
        raise MkfsError(f"size {size} is too large (block numbers are "
                        f"32 bits)")
    try:
        st = os.stat(root)
    except OSError as e:
        raise MkfsError(f"{root}: {e.strerror}") from e
    if not stat.S_ISDIR(st.st_mode):
        raise MkfsError(f"{root}: not a directory")
    if n < 2:
        raise MkfsError(f"size {size} is too small for a file system")

    layout = Layout(n)
    with open(image, "wb") as f:
        f.truncate(size)
        img = Image(f, layout)
        root_ino = img.alloc_inode(T_DIR)
        assert root_ino == ROOT_INO
        img.add_dir(root, root_ino, root_ino)
        img.finish()
    if os.path.getsize(image) != size:
        raise MkfsError("internal error: the image has the wrong size")


def parse_size(text):
    try:
        return int(text, 0)
    except ValueError:
        raise argparse.ArgumentTypeError(f"invalid size: {text!r}")


class Parser(argparse.ArgumentParser):
    def error(self, message):
        self.print_usage(sys.stderr)
        print(f"mkfs: {message}", file=sys.stderr)
        sys.exit(2)


def main():
    p = Parser(description="Make a file system image (docs/fs-design.md).")
    p.add_argument("image")
    p.add_argument("--size", type=parse_size, required=True,
                   help="image size in bytes")
    p.add_argument("--root", required=True,
                   help="directory tree to copy into the file system")
    args = p.parse_args()

    try:
        mkfs(args.image, args.size, args.root)
    except (MkfsError, OSError) as e:
        if isinstance(e, OSError):
            msg = f"{e.filename or args.image}: {e.strerror}"
        else:
            msg = str(e)
        print(f"mkfs: {msg}", file=sys.stderr)
        try:
            os.remove(args.image)
        except OSError:
            pass
        sys.exit(1)


if __name__ == "__main__":
    main()
