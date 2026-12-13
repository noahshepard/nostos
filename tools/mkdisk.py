#!/usr/bin/env python3
"""Build the SD card image: an MBR partition table and two partitions.

    tools/mkdisk.py -o sd.img [--size 128M] [--fat-dir DIR]
                    [--fat-size 64M] [--fat-cluster 512] [--part2 IMAGE]
    tools/mkdisk.py --part2-size [--size 128M] [--fat-size 64M]
    tools/mkdisk.py --extract-part2 sd.img -o part2.img

Partition 1 (type 0x0C, "FAT32 LBA") is 64 MiB (--fat-size) and starts at
1 MiB. It holds a FAT32 file system, with --fat-cluster bytes per cluster,
and a copy of the directory tree DIR, if given. FAT32 wants at least 65525
clusters, so bigger clusters need a bigger partition.
Partition 2 (type 0x83, "Linux") takes the rest of the card. It holds a
copy of IMAGE, a partition image that your tools/mkfs.py made, which must
be exactly as large as the partition (--part2-size prints its size).
--extract-part2 copies partition 2 of an existing image (whatever the
kernel wrote to it since) into a partition image, for your fsck.py.

The image size must be a power of two, because QEMU only emulates SD
cards whose size is one. The file is sparse: it takes up little space on
disk until something is written to it.

This tool uses nothing but the Python standard library, so that it works
the same on macOS, Linux and Windows (and in the course container).
"""

import argparse
import os
import struct
import sys

SECTOR = 512
MIB = 1024 * 1024

PART1_START = MIB // SECTOR  # 1 MiB, the usual alignment
TYPE_FAT32_LBA = 0x0C
TYPE_LINUX = 0x83


def parse_size(text):
    units = {"K": 1024, "M": MIB, "G": 1024 * MIB}
    if text[-1].upper() in units:
        return int(text[:-1]) * units[text[-1].upper()]
    return int(text)


def mbr(partitions, disk_id=0x16701670):
    """Sector 0: boot code (none), disk ID, four partition entries, 0x55AA.

    Each partition is (type, first sector, number of sectors). We fill in
    the CHS fields with the "too big for CHS" values (0xFE, 0xFF, 0xFF),
    as every modern tool does: everything uses the LBA fields.
    """
    sector = bytearray(SECTOR)
    struct.pack_into("<I", sector, 440, disk_id)
    for i, (ptype, start, count) in enumerate(partitions):
        entry = struct.pack("<B3sB3sII", 0x00, b"\xfe\xff\xff", ptype,
                            b"\xfe\xff\xff", start, count)
        sector[446 + 16 * i:446 + 16 * (i + 1)] = entry
    sector[510:512] = b"\x55\xaa"
    return bytes(sector)


# ---------------------------------------------------------------------------
# FAT32 (Microsoft's "FAT: General Overview of On-Disk Format", 2000)
# ---------------------------------------------------------------------------

FAT_EOC = 0x0FFFFFFF  # end of a cluster chain
ATTR_VOLUME_ID = 0x08
ATTR_DIRECTORY = 0x10
ATTR_ARCHIVE = 0x20
ATTR_LFN = 0x0F
NT_LOWER_BASE = 0x08  # display the base name in lower case
NT_LOWER_EXT = 0x10   # ... and the extension
FAT_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1  # 2026-01-01
FAT_TIME = 0
SFN_CHARS = set(b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")


def sfn_checksum(sfn):
    s = 0
    for b in sfn:
        s = ((((s & 1) << 7) | (s >> 1)) + b) & 0xFF
    return s


def plain_sfn(name):
    """(11-byte short name, NT case flags) if `name` fits 8.3 as is."""
    if name in (".", ".."):
        return None
    base, dot, ext = name.rpartition(".")
    if not dot:
        base, ext = name, ""
    if not 1 <= len(base) <= 8 or len(ext) > 3 or "." in base:
        return None
    flags = 0
    for part, flag in ((base, NT_LOWER_BASE), (ext, NT_LOWER_EXT)):
        if part.islower():
            flags |= flag
        elif not (part.isupper() or not any(c.isalpha() for c in part)):
            return None  # mixed case needs a long name
        if not set(part.upper().encode("ascii", "replace")) <= SFN_CHARS:
            return None
    sfn = base.upper().ljust(8).encode() + ext.upper().ljust(3).encode()
    return sfn, flags


def alias_sfn(name, taken):
    """A short alias for a long name: BASE~N.EXT, as Windows makes them."""
    base, dot, ext = name.rpartition(".")
    if not dot or not base:
        base, ext = name, ""

    def clean(s):
        return "".join(c for c in s.upper() if c.encode("ascii", "replace")[0]
                       in SFN_CHARS)

    base, ext = clean(base) or "FILE", clean(ext)[:3]
    for n in range(1, 1000000):
        tail = f"~{n}"
        sfn = (base[:8 - len(tail)] + tail).ljust(8).encode() + \
            ext.ljust(3).encode()
        if sfn not in taken:
            return sfn
    raise ValueError(f"no short name for {name}")


def lfn_entries(name, sfn):
    """The long name entries for `name`, in the order they go on disk."""
    chars = list(name.encode("utf-16-le"))
    units = [chars[i] | chars[i + 1] << 8 for i in range(0, len(chars), 2)]
    if len(units) % 13:
        units.append(0)
    while len(units) % 13:
        units.append(0xFFFF)
    count = len(units) // 13
    total = count
    entries = []
    for i in range(count):
        part = units[13 * i:13 * i + 13]
        e = bytearray(32)
        ordinal = i + 1
        if ordinal == total:
            ordinal |= 0x40
        e[0] = ordinal
        for j, off in enumerate((1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)):
            struct.pack_into("<H", e, off, part[j])
        e[11] = ATTR_LFN
        e[13] = sfn_checksum(sfn)
        entries.append(bytes(e))
    return list(reversed(entries))


def dirent(sfn, attr, cluster, size, flags=0):
    return struct.pack("<11sBBBHHHHHHHI", sfn, attr, flags, 0, FAT_TIME,
                       FAT_DATE, FAT_DATE, cluster >> 16, FAT_TIME, FAT_DATE,
                       cluster & 0xFFFF, size)


class Fat32:
    """A FAT32 file system, built in memory and then written out."""

    RESERVED = 32
    NFATS = 2

    def __init__(self, nsectors, hidden, cluster_size, label=b"CS1670"):
        self.nsectors = nsectors
        self.hidden = hidden
        self.label = label.ljust(11)
        self.spc = cluster_size // SECTOR  # sectors per cluster
        self.csize = self.spc * SECTOR
        # FAT size, by the formula in Microsoft's specification.
        t1 = nsectors - self.RESERVED
        t2 = (256 * self.spc + self.NFATS) // 2
        self.fatsz = (t1 + t2 - 1) // t2
        self.first_data = self.RESERVED + self.NFATS * self.fatsz
        self.nclusters = (nsectors - self.first_data) // self.spc
        if self.nclusters < 65525:
            sys.exit("mkdisk.py: FAT partition too small for FAT32")
        self.fat = [0] * (self.nclusters + 2)
        self.fat[0] = 0x0FFFFFF8
        self.fat[1] = FAT_EOC
        self.next = 2
        self.clusters = {}  # cluster number -> its contents
        self.root = self.alloc(1)

    def alloc(self, n):
        """A chain of n (>= 1) consecutive clusters."""
        first = self.next
        if first + n > self.nclusters + 2:
            sys.exit("mkdisk.py: the FAT partition is full")
        for c in range(first, first + n):
            self.fat[c] = c + 1
        self.fat[first + n - 1] = FAT_EOC
        self.next += n
        return first

    def store(self, first, data):
        for i in range(0, len(data), self.csize):
            self.clusters[first + i // self.csize] = data[i:i + self.csize]

    def add_dir(self, hostdir, cluster, parent, is_root):
        """Fill directory `cluster` with a copy of host directory hostdir."""
        entries = []
        if is_root:
            entries.append(dirent(self.label, ATTR_VOLUME_ID, 0, 0))
        else:
            entries.append(dirent(b".          ", ATTR_DIRECTORY, cluster, 0))
            entries.append(dirent(b"..         ", ATTR_DIRECTORY,
                                  0 if parent == self.root else parent, 0))
        taken = set()
        subdirs = []
        for name in sorted(os.listdir(hostdir)):
            if name.startswith("."):
                continue
            path = os.path.join(hostdir, name)
            short = plain_sfn(name)
            if short is not None and short[0] not in taken:
                sfn, flags = short
                lfn = []
            else:
                sfn, flags = alias_sfn(name, taken), 0
                lfn = lfn_entries(name, sfn)
            taken.add(sfn)
            if os.path.isdir(path):
                c = self.alloc(1)
                subdirs.append((path, c))
                entries += lfn + [dirent(sfn, ATTR_DIRECTORY, c, 0, flags)]
            else:
                with open(path, "rb") as f:
                    data = f.read()
                c = 0
                if data:
                    c = self.alloc((len(data) + self.csize - 1) // self.csize)
                    self.store(c, data)
                entries += lfn + [dirent(sfn, ATTR_ARCHIVE, c, len(data),
                                         flags)]
        # The directory needs as many clusters as its entries fill, plus
        # room for its end marker (an entry of zeros).
        data = b"".join(entries)
        chain = [cluster]
        need = len(data) // self.csize + 1
        if need > 1:
            extra = self.alloc(need - 1)
            self.fat[cluster] = extra
            chain += list(range(extra, extra + need - 1))
        for i, c in enumerate(chain):
            self.clusters[c] = data[i * self.csize:(i + 1) * self.csize]
        for path, c in subdirs:
            self.add_dir(path, c, cluster, False)

    def boot_sector(self):
        b = bytearray(SECTOR)
        b[0:3] = b"\xeb\x58\x90"
        struct.pack_into("<8sHBHBHHBHHHII", b, 3, b"MSWIN4.1", SECTOR,
                         self.spc, self.RESERVED, self.NFATS, 0, 0, 0xF8, 0,
                         63, 255, self.hidden, self.nsectors)
        struct.pack_into("<IHHIHH12sBBBI11s8s", b, 36, self.fatsz, 0, 0,
                         self.root, 1, 6, b"", 0x80, 0, 0x29, 0x16701670,
                         self.label, b"FAT32   ")
        b[510:512] = b"\x55\xaa"
        return bytes(b)

    def fsinfo(self):
        b = bytearray(SECTOR)
        free = sum(1 for c in range(2, self.nclusters + 2) if self.fat[c] == 0)
        struct.pack_into("<I", b, 0, 0x41615252)
        struct.pack_into("<III", b, 484, 0x61417272, free, self.next)
        struct.pack_into("<I", b, 508, 0xAA550000)
        return bytes(b)

    def write(self, f, offset):
        def put(sector, data):
            f.seek(offset + sector * SECTOR)
            f.write(data)

        third = bytearray(SECTOR)
        third[510:512] = b"\x55\xaa"
        for base in (0, 6):  # the boot sectors, and their backup
            put(base, self.boot_sector() + self.fsinfo() + bytes(third))
        fat = struct.pack(f"<{len(self.fat)}I", *self.fat)
        for i in range(self.NFATS):
            put(self.RESERVED + i * self.fatsz, fat)
        for c, data in self.clusters.items():
            put(self.first_data + (c - 2) * self.spc, data)


def extract_part2(image, output):
    """Copy partition 2 of `image`, as its MBR says, into `output`."""
    with open(image, "rb") as f:
        sector0 = f.read(SECTOR)
        if sector0[510:512] != b"\x55\xAA":
            sys.exit(f"mkdisk.py: {image} has no MBR")
        start, count = struct.unpack_from("<II", sector0, 446 + 16 + 8)
        if count == 0:
            sys.exit(f"mkdisk.py: {image} has no partition 2")
        f.seek(start * SECTOR)
        data = f.read(count * SECTOR)
    with open(output, "wb") as out:
        out.write(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("-o", "--output")
    ap.add_argument("--size", default="128M",
                    help="image size, a power of two (default 128M)")
    ap.add_argument("--fat-dir",
                    help="copy this directory into the FAT file system")
    ap.add_argument("--fat-size", default="64M",
                    help="size of the FAT partition (default 64M)")
    ap.add_argument("--fat-cluster", type=int, default=512,
                    help="FAT cluster size in bytes (default 512)")
    ap.add_argument("--part2",
                    help="a partition image (from mkfs.py) for partition 2")
    ap.add_argument("--part2-size", action="store_true",
                    help="just print the size of partition 2, in bytes")
    ap.add_argument("--extract-part2", metavar="IMAGE",
                    help="copy partition 2 of IMAGE into the -o file")
    args = ap.parse_args()

    if args.extract_part2:
        if not args.output:
            sys.exit("mkdisk.py: where to? (-o)")
        extract_part2(args.extract_part2, args.output)
        return

    size = parse_size(args.size)
    if size & (size - 1) or size < 128 * MIB:
        sys.exit("mkdisk.py: the size must be a power of two, at least 128M")
    if args.fat_cluster not in (512, 1024, 2048, 4096, 8192, 16384, 32768):
        sys.exit("mkdisk.py: the FAT cluster size must be 512 to 32768")
    total = size // SECTOR
    part1_size = parse_size(args.fat_size) // SECTOR
    part2_start = PART1_START + part1_size
    part2_size = total - part2_start
    if part2_size < 16 * MIB // SECTOR:
        sys.exit("mkdisk.py: no room left for the second partition")
    if args.part2_size:
        print(part2_size * SECTOR)
        return
    if not args.output:
        sys.exit("mkdisk.py: which image? (-o)")

    part2 = None
    if args.part2:
        with open(args.part2, "rb") as src:
            part2 = src.read()
        if len(part2) != part2_size * SECTOR:
            sys.exit(f"mkdisk.py: {args.part2} is {len(part2)} bytes, but "
                     f"partition 2 is {part2_size * SECTOR}")

    with open(args.output, "wb") as f:
        f.truncate(size)  # sparse: all zeros, no space used yet
        f.write(mbr([(TYPE_FAT32_LBA, PART1_START, part1_size),
                     (TYPE_LINUX, part2_start, part2_size)]))
        fat = Fat32(part1_size, PART1_START, args.fat_cluster)
        if args.fat_dir:
            fat.add_dir(args.fat_dir, fat.root, 0, True)
        else:
            fat.store(fat.root, dirent(fat.label, ATTR_VOLUME_ID, 0, 0))
        fat.write(f, PART1_START * SECTOR)
        if part2 is not None:
            # Only the blocks that are not all zeros, to keep the file sparse.
            block = 64 * 1024
            for off in range(0, len(part2), block):
                chunk = part2[off:off + block]
                if chunk.count(0) != len(chunk):
                    f.seek(part2_start * SECTOR + off)
                    f.write(chunk)


if __name__ == "__main__":
    main()
