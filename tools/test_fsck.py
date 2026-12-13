#!/usr/bin/env python3
"""Check that tools/fsck.py catches damage to a file system image.

    tools/test_fsck.py [-v] [unittest options]

Builds an image with tools/mkfs.py, then, for each test, damages a copy of
it so that it breaks one invariant from docs/fs-design.md, keeping
everything else consistent. Each test checks that fsck exits with status 1,
reports the problem, and reports nothing unrelated. Two control tests check
that an undamaged image, and a correctly deleted file, come out clean.

Uses only the Python standard library.
"""

import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.dirname(os.path.abspath(__file__))
MKFS = os.path.join(TOOLS, "mkfs.py")
FSCK = os.path.join(TOOLS, "fsck.py")

BLOCK_SIZE = 4096
IMAGE_SIZE = 4096 * BLOCK_SIZE          # 16 MiB
INODE_SIZE = 64
DIRENT_SIZE = 256
NAME_SIZE = 250
NDIRECT = 11
PTRS_PER_BLOCK = 1024
BITS_PER_BLOCK = BLOCK_SIZE * 8
INODES_PER_BLOCK = BLOCK_SIZE // INODE_SIZE

T_FREE, T_FILE, T_DIR = 0, 1, 2
ROOT_INO = 1

INODE_FMT = "<HH" + "I" * NDIRECT + "IIQ"
DIRENT_HDR_FMT = "<IBB"

# The source tree. big.bin has 20 blocks: 11 direct, 9 through the indirect
# block.
TREE = {
    "a.txt": b"alpha\n",
    "b.txt": b"bravo\n",
    "big.bin": bytes(i & 0xFF for i in range(20 * BLOCK_SIZE)),
    "sub/c.txt": b"charlie\n",
    "sub/d.txt": b"delta\n",
}


def ceil_div(a, b):
    return -(-a // b)


class Image:
    """A file system image in memory, with helpers to edit it. The
    alloc/free helpers keep the bitmaps and free counts consistent."""

    def __init__(self, data):
        self.b = bytearray(data)
        (_, self.ninodes, self.ndata, ninode_bm, nblock_bm, _,
         _) = struct.unpack_from("<7I", self.b, 0)
        self.nblocks = len(self.b) // BLOCK_SIZE
        self.ibitmap = 1
        self.bbitmap = 1 + ninode_bm
        self.inode_start = self.bbitmap + nblock_bm
        self.data_start = self.inode_start + ceil_div(self.ninodes,
                                                      INODES_PER_BLOCK)

    # -- superblock ---------------------------------------------------------

    @property
    def blocks_free(self):
        return struct.unpack_from("<I", self.b, 24)[0]

    @blocks_free.setter
    def blocks_free(self, v):
        struct.pack_into("<I", self.b, 24, v)

    @property
    def inodes_free(self):
        return struct.unpack_from("<I", self.b, 20)[0]

    @inodes_free.setter
    def inodes_free(self, v):
        struct.pack_into("<I", self.b, 20, v)

    # -- bitmaps ------------------------------------------------------------

    def _bit(self, start, i):
        return (self.b[start * BLOCK_SIZE + (i >> 3)] >> (i & 7)) & 1

    def _set(self, start, i, v):
        o = start * BLOCK_SIZE + (i >> 3)
        if v:
            self.b[o] |= 1 << (i & 7)
        else:
            self.b[o] &= ~(1 << (i & 7)) & 0xFF

    def alloc_block(self, data=b""):
        for blk in range(self.data_start, self.data_start + self.ndata):
            if not self._bit(self.bbitmap, blk):
                self._set(self.bbitmap, blk, 1)
                self.blocks_free -= 1
                self.write_block(blk, data)
                return blk
        raise RuntimeError("image full")

    def free_block(self, blk):
        assert self._bit(self.bbitmap, blk)
        self._set(self.bbitmap, blk, 0)
        self.blocks_free += 1

    def alloc_inode(self):
        """Mark the next free inode in use; its contents are left alone."""
        for ino in range(1, self.ninodes):
            if not self._bit(self.ibitmap, ino):
                self._set(self.ibitmap, ino, 1)
                self.inodes_free -= 1
                return ino
        raise RuntimeError("out of inodes")

    def free_inode(self, ino):
        """Free inode ino and all its blocks, as a correct delete would."""
        ip = self.inode(ino)
        for blk in self.data_blocks(ino):
            self.free_block(blk)
        if ip["indirect"]:
            self.free_block(ip["indirect"])
        self.put_inode(ino, type=T_FREE, nlink=0, direct=[0] * NDIRECT,
                       indirect=0, dindirect=0, size=0)
        self._set(self.ibitmap, ino, 0)
        self.inodes_free += 1

    # -- blocks and inodes --------------------------------------------------

    def write_block(self, blk, data):
        o = blk * BLOCK_SIZE
        self.b[o:o + BLOCK_SIZE] = bytes(data).ljust(BLOCK_SIZE, b"\0")

    def ptrs(self, blk):
        return list(struct.unpack_from(f"<{PTRS_PER_BLOCK}I", self.b,
                                       blk * BLOCK_SIZE))

    def set_ptr(self, blk, i, v):
        struct.pack_into("<I", self.b, blk * BLOCK_SIZE + 4 * i, v)

    def inode(self, ino):
        v = struct.unpack_from(INODE_FMT, self.b,
                               self.inode_start * BLOCK_SIZE
                               + ino * INODE_SIZE)
        return {"type": v[0], "nlink": v[1], "direct": list(v[2:13]),
                "indirect": v[13], "dindirect": v[14], "size": v[15]}

    def put_inode(self, ino, **fields):
        ip = self.inode(ino)
        ip.update(fields)
        struct.pack_into(INODE_FMT, self.b,
                         self.inode_start * BLOCK_SIZE + ino * INODE_SIZE,
                         ip["type"], ip["nlink"], *ip["direct"],
                         ip["indirect"], ip["dindirect"], ip["size"])

    def data_blocks(self, ino):
        """The data blocks of a file or directory with no double-indirect
        block (all that these tests need)."""
        ip = self.inode(ino)
        n = ceil_div(ip["size"], BLOCK_SIZE)
        blocks = ip["direct"][:min(n, NDIRECT)]
        if n > NDIRECT:
            blocks += self.ptrs(ip["indirect"])[:n - NDIRECT]
        return blocks

    # -- directories --------------------------------------------------------

    def _slot_offset(self, dino, slot):
        blk = self.data_blocks(dino)[slot // (BLOCK_SIZE // DIRENT_SIZE)]
        return blk * BLOCK_SIZE + (slot % (BLOCK_SIZE // DIRENT_SIZE)) \
            * DIRENT_SIZE

    def entries(self, dino):
        """[(slot, ino, type, name)] of the live entries of dino."""
        out = []
        for slot in range(self.inode(dino)["size"] // DIRENT_SIZE):
            o = self._slot_offset(dino, slot)
            ino, etype, nsize = struct.unpack_from(DIRENT_HDR_FMT, self.b, o)
            if ino:
                out.append((slot, ino, etype,
                            bytes(self.b[o + 6:o + 6 + nsize - 1])))
        return out

    def set_entry(self, dino, slot, ino=None, etype=None, name=None):
        o = self._slot_offset(dino, slot)
        if ino is not None:
            struct.pack_into("<I", self.b, o, ino)
        if etype is not None:
            self.b[o + 4] = etype
        if name is not None:
            self.b[o + 5] = len(name) + 1
            self.b[o + 6:o + DIRENT_SIZE] = name.ljust(NAME_SIZE, b"\0")

    def clear_entry(self, dino, slot):
        o = self._slot_offset(dino, slot)
        self.b[o:o + DIRENT_SIZE] = bytes(DIRENT_SIZE)

    def lookup(self, path):
        """(directory inode, slot, inode) of path, e.g. "sub/c.txt"."""
        dino, slot, ino = ROOT_INO, None, ROOT_INO
        for part in path.encode().split(b"/"):
            dino = ino
            for s, i, _, name in self.entries(dino):
                if name == part:
                    slot, ino = s, i
                    break
            else:
                raise KeyError(path)
        return dino, slot, ino

    def ino(self, path):
        return self.lookup(path)[2]


def dirent(ino, etype, name):
    return (struct.pack(DIRENT_HDR_FMT, ino, etype, len(name) + 1)
            + name.ljust(NAME_SIZE, b"\0"))


class FsckTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        root = os.path.join(cls.tmp.name, "root")
        for path, data in TREE.items():
            full = os.path.join(root, path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, "wb") as f:
                f.write(data)
        cls.image_path = os.path.join(cls.tmp.name, "fs.img")
        r = subprocess.run([sys.executable, MKFS, cls.image_path, "--size",
                            str(IMAGE_SIZE), "--root", root],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f"mkfs.py failed: {r.stderr}")
        with open(cls.image_path, "rb") as f:
            cls.clean = f.read()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        self.img = Image(self.clean)

    def fsck(self):
        path = os.path.join(self.tmp.name, f"{self.id()}.img")
        with open(path, "wb") as f:
            f.write(self.img.b)
        r = subprocess.run([sys.executable, FSCK, path],
                           capture_output=True, text=True)
        os.remove(path)
        # The error lines, without the summary line.
        errors = [l for l in r.stdout.splitlines()
                  if l.startswith("fsck: ") and not l.startswith(
                      f"fsck: {path}:")]
        return r.returncode, errors, r.stdout + r.stderr

    def assertClean(self):
        code, errors, out = self.fsck()
        self.assertEqual(code, 0, f"fsck should find nothing:\n{out}")

    def assertDetects(self, *required, allowed=()):
        """fsck exits 1, every phrase in required appears in some error
        line, and every error line contains a required or allowed phrase."""
        code, errors, out = self.fsck()
        self.assertEqual(code, 1, f"fsck should exit 1:\n{out}")
        for phrase in required:
            self.assertTrue(any(phrase in e for e in errors),
                            f"no error mentions {phrase!r}:\n{out}")
        for e in errors:
            self.assertTrue(any(p in e for p in required + tuple(allowed)),
                            f"unexpected error {e!r}:\n{out}")

    # -- controls -------------------------------------------------------

    def test_control_clean_image(self):
        self.assertClean()

    def test_control_deleted_file_leaves_null_slot(self):
        # Delete a.txt correctly: its slot becomes null and the directory's
        # size stays the same. This is allowed.
        dino, slot, ino = self.img.lookup("a.txt")
        self.img.clear_entry(dino, slot)
        self.img.free_inode(ino)
        self.assertClean()

    def test_control_newline_in_name_stays_on_one_line(self):
        # A problem whose message includes a name with a newline in it is
        # still reported on one line.
        dino, slot, ino = self.img.lookup("a.txt")
        self.img.set_entry(dino, slot, etype=T_DIR,
                           name=b"evil\nfsck: fake problem")
        self.assertDetects("/evil\\nfsck: fake problem: entry type",
                           allowed=("leaked",))

    # -- 1: free counts match the bitmaps ---------------------------------

    def test_01_blocks_free_over_reported(self):
        self.img.blocks_free += 1
        self.assertDetects("blocks_free is")

    def test_01_blocks_free_under_reported(self):
        self.img.blocks_free -= 1
        self.assertDetects("blocks_free is")

    def test_01_inodes_free_over_reported(self):
        self.img.inodes_free += 1
        self.assertDetects("inodes_free is")

    def test_01_inodes_free_under_reported(self):
        self.img.inodes_free -= 1
        self.assertDetects("inodes_free is")

    # -- 5: a dir_entry has inode 0 if and only if its type is T_FREE -----

    def test_05_free_type_with_nonzero_inode(self):
        # b.txt's entry keeps its inode number but gets type T_FREE; the
        # inode itself is freed so nothing else is wrong.
        dino, slot, ino = self.img.lookup("b.txt")
        self.img.free_inode(ino)
        self.img.set_entry(dino, slot, etype=T_FREE)
        self.assertDetects("inode 0 if and only if type 0")

    def test_05_null_inode_with_file_type(self):
        dino, slot, ino = self.img.lookup("b.txt")
        self.img.free_inode(ino)
        self.img.set_entry(dino, slot, ino=0)
        self.assertDetects("inode 0 if and only if type 0")

    # -- 8: two inodes never point to the same data block -----------------

    def test_08_two_files_share_a_block(self):
        a = self.img.inode(self.img.ino("a.txt"))
        b_ino = self.img.ino("b.txt")
        b = self.img.inode(b_ino)
        self.img.free_block(b["direct"][0])
        self.img.put_inode(b_ino, direct=[a["direct"][0]] + b["direct"][1:])
        self.assertDetects("is used by inode")

    # -- 9: no two entries of a directory have the same name --------------

    def test_09_duplicate_names(self):
        dino, slot, _ = self.img.lookup("b.txt")
        self.img.set_entry(dino, slot, name=b"a.txt")
        self.assertDetects("appears twice")

    def test_09_duplicate_names_in_subdirectory(self):
        dino, slot, _ = self.img.lookup("sub/d.txt")
        self.img.set_entry(dino, slot, name=b"c.txt")
        self.assertDetects("appears twice")

    # -- 10: nlink is the number of entries that refer to the inode -------

    def test_10_file_nlink_over_reported(self):
        self.img.put_inode(self.img.ino("a.txt"), nlink=2)
        self.assertDetects("nlink is")

    def test_10_file_nlink_under_reported(self):
        self.img.put_inode(self.img.ino("a.txt"), nlink=0)
        self.assertDetects("nlink is")

    def test_10_directory_nlink_over_reported(self):
        self.img.put_inode(self.img.ino("sub"), nlink=3)
        self.assertDetects("nlink is")

    def test_10_directory_nlink_under_reported(self):
        self.img.put_inode(self.img.ino("sub"), nlink=1)
        self.assertDetects("nlink is")

    # -- 11: everything marked in use is reachable from the root ----------

    def test_11_leaked_directory_with_files(self):
        # A complete, correct directory with three files, allocated in both
        # bitmaps, that no directory refers to.
        img = self.img
        dino = img.alloc_inode()
        entries = [dirent(dino, T_DIR, b"."), dirent(ROOT_INO, T_DIR, b"..")]
        for i in range(3):
            fino = img.alloc_inode()
            data = f"leaked file {i}\n".encode()
            blk = img.alloc_block(data)
            img.put_inode(fino, type=T_FILE, nlink=1,
                          direct=[blk] + [0] * (NDIRECT - 1), indirect=0,
                          dindirect=0, size=len(data))
            entries.append(dirent(fino, T_FILE, f"f{i}".encode()))
        blk = img.alloc_block(b"".join(entries))
        img.put_inode(dino, type=T_DIR, nlink=2,
                      direct=[blk] + [0] * (NDIRECT - 1), indirect=0,
                      dindirect=0, size=len(entries) * DIRENT_SIZE)
        self.assertDetects("not reachable from the root (leaked)",
                           "not used by any reachable inode (leaked)")

    # -- 12: at least ceil(size / 4096) data blocks ------------------------
    # -- 13: no zero pointers below the last block ------------------------

    def test_12_13_hole_in_direct_blocks(self):
        ino = self.img.ino("big.bin")
        ip = self.img.inode(ino)
        self.img.free_block(ip["direct"][3])
        ip["direct"][3] = 0
        self.img.put_inode(ino, direct=ip["direct"])
        self.assertDetects("hole:")

    def test_12_13_hole_in_indirect_block(self):
        ino = self.img.ino("big.bin")
        ind = self.img.inode(ino)["indirect"]
        self.img.free_block(self.img.ptrs(ind)[2])
        self.img.set_ptr(ind, 2, 0)
        self.assertDetects("hole:")

    def test_12_13_size_larger_than_blocks(self):
        # a.txt claims 3 blocks but has 1: blocks 1 and 2 are holes.
        self.img.put_inode(self.img.ino("a.txt"), size=3 * BLOCK_SIZE)
        self.assertDetects("hole:")

    # Blocks past the size are allowed (the kernel keeps them when freeing
    # fails), as long as they carry on with no hole and are not shared.

    def test_12_13_direct_block_past_size_allowed(self):
        ino = self.img.ino("a.txt")
        ip = self.img.inode(ino)
        ip["direct"][1] = self.img.alloc_block()
        ip["direct"][2] = self.img.alloc_block()
        self.img.put_inode(ino, direct=ip["direct"])
        self.assertClean()

    def test_12_13_indirect_pointer_past_size_allowed(self):
        # big.bin uses 9 pointers of its indirect block; set a 10th.
        ind = self.img.inode(self.img.ino("big.bin"))["indirect"]
        self.img.set_ptr(ind, 9, self.img.alloc_block())
        self.assertClean()

    def test_12_13_whole_tail_past_size_allowed(self):
        # big.bin shrunk to 1 block, keeping all 20 and its indirect block.
        self.img.put_inode(self.img.ino("big.bin"), size=100)
        self.assertClean()

    def test_12_13_empty_pointer_blocks_past_size_allowed(self):
        # Left over when undoing an allocation fails: an empty indirect
        # block, and a double-indirect block listing empty indirect blocks.
        ino = self.img.ino("big.bin")
        dind = self.img.alloc_block()
        for j in range(3):
            self.img.set_ptr(dind, j, self.img.alloc_block())
        self.img.put_inode(ino, dindirect=dind)
        self.img.put_inode(self.img.ino("a.txt"),
                           indirect=self.img.alloc_block())
        self.assertClean()

    def test_12_13_directory_block_past_size_allowed(self):
        ino = self.img.ino("sub")
        ip = self.img.inode(ino)
        ip["direct"][1] = self.img.alloc_block()
        self.img.put_inode(ino, direct=ip["direct"])
        self.assertClean()

    def test_12_13_hole_past_size(self):
        ino = self.img.ino("a.txt")
        ip = self.img.inode(ino)
        ip["direct"][2] = self.img.alloc_block()
        self.img.put_inode(ino, direct=ip["direct"])
        self.assertDetects("hole past its size")

    def test_12_13_hole_past_size_in_indirect_block(self):
        # a.txt: direct[1-10] are 0, but its indirect block lists a block.
        ind = self.img.alloc_block()
        self.img.set_ptr(ind, 0, self.img.alloc_block())
        self.img.put_inode(self.img.ino("a.txt"), indirect=ind)
        self.assertDetects("hole past its size")

    def test_12_13_block_past_size_outside_data(self):
        ino = self.img.ino("a.txt")
        ip = self.img.inode(ino)
        ip["direct"][1] = 1  # the inode bitmap
        self.img.put_inode(ino, direct=ip["direct"])
        self.assertDetects("outside the data blocks")

    def test_12_13_block_past_size_shared(self):
        ino = self.img.ino("a.txt")
        ip = self.img.inode(ino)
        ip["direct"][1] = self.img.inode(self.img.ino("big.bin"))["direct"][0]
        self.img.put_inode(ino, direct=ip["direct"])
        self.assertDetects("is used by inode")

    # -- 14: every directory has . and .. --------------------------------
    # Dropping an entry also drops a reference, so nlink no longer matches;
    # that report is allowed too.

    def test_14_directory_without_dot(self):
        self.img.clear_entry(self.img.ino("sub"), 0)
        self.assertDetects("entry 0 is not '.'", allowed=("nlink is",))

    def test_14_directory_without_dotdot(self):
        self.img.clear_entry(self.img.ino("sub"), 1)
        self.assertDetects("entry 1 is not '..'", allowed=("nlink is",))

    def test_14_directory_without_dot_or_dotdot(self):
        sub = self.img.ino("sub")
        self.img.clear_entry(sub, 0)
        self.img.clear_entry(sub, 1)
        self.assertDetects("entry 0 is not '.'", "entry 1 is not '..'",
                           allowed=("nlink is",))

    def test_14_root_without_dot_or_dotdot(self):
        self.img.clear_entry(ROOT_INO, 0)
        self.img.clear_entry(ROOT_INO, 1)
        self.assertDetects("entry 0 is not '.'", "entry 1 is not '..'",
                           allowed=("nlink is",))

    # -- 15: a T_FREE inode is free in the bitmap ---------------------------

    def test_15_free_inodes_marked_in_use(self):
        # Several inodes stay T_FREE but are marked in use (with inodes_free
        # kept consistent), as if allocation forgot to set the type.
        for _ in range(5):
            self.img.alloc_inode()
        self.assertDetects("inodes of type free marked in use")


if __name__ == "__main__":
    unittest.main()
