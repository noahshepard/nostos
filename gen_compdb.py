#!/usr/bin/env python3
"""Generate compile_commands.json for clangd from `make -nB` (dry run).

Usage (from project root):  python3 gen_compdb.py
Re-run after adding new source files.
"""
import json
import os
import shlex
import subprocess

root = os.path.dirname(os.path.abspath(__file__))
dry = subprocess.run(["make", "-nB"], cwd=root, capture_output=True, text=True).stdout

entries, seen = [], set()
for line in dry.splitlines():
    line = line.strip()
    if not line or not line.split(" ")[0].endswith("gcc"):
        continue
    args = shlex.split(line)

    # Drop -o <out> and every input file; each source gets its own entry.
    base, skip = [], False
    for a in args:
        if skip:
            skip = False
            continue
        if a == "-o":
            skip = True
            continue
        if a.endswith((".c", ".S", ".o", ".h", ".ld")):
            continue
        base.append(a)

    for src in (a for a in args if a.endswith((".c", ".S"))):
        if src in seen:
            continue
        seen.add(src)
        entries.append({
            "directory": root,
            "arguments": base + [src],
            "file": os.path.join(root, src),
        })

with open(os.path.join(root, "compile_commands.json"), "w") as f:
    json.dump(entries, f, indent=1)
print(f"wrote {len(entries)} entries to compile_commands.json")
