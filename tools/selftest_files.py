#!/usr/bin/env python3
"""Make the files that the self-tests for Quests 3 to 5 read.

    tools/selftest_files.py DIR

The build runs this on the staging directory's selftest/ (obj/root/selftest),
next to the files from disk/root/selftest/, before your mkfs.py copies the
staging directory onto your file system. kernel/fs/fs_selftest.c expects
exactly these files, with exactly this contents.
"""

import os
import sys


def pattern(n, seed):
    """The bytes that fs_selftest.c's pattern() expects."""
    return bytes((i * 31 + i // 251 + seed) & 0xFF for i in range(n))


def put(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    d = sys.argv[1]
    put(os.path.join(d, "big.bin"), pattern(1024 * 1024 + 1000, 7))
    put(os.path.join(d, "empty"), b"")
    for i in range(250):
        name = f"f{i:03d}"
        put(os.path.join(d, "many", name), (name + "\n").encode())
    put(os.path.join(d, "this-name-is-28-bytes-long.t"), b"28\n")
    put(os.path.join(d, "deep", "a", "b", "c", "leaf.txt"), b"leaf\n")


if __name__ == "__main__":
    main()
