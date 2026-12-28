#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Compare two copies of the internal storage (T30): which sectors differ, and are they all inside the user's volume?

  flashcmp.py BEFORE AFTER [--volume OUT]

The copies start at the same sector and have the same length (what a loader-mode backup writes). The FAT32 volume is found
in BEFORE; --volume writes AFTER's volume to a file of its own, for `fsck.fat -n OUT`. Exit status: 0 only the volume
changed (or nothing), 1 something else did too, 2 the copies can't be compared."""
import argparse
import struct
import sys

SECT = 512
CHUNK = 4096                                     # sectors


def volume(f, sectors):
    """(first sector, sectors) of the largest FAT32 volume whose boot sector fits, or None"""
    best = None
    f.seek(0)
    for at in range(0, sectors, CHUNK):
        b = f.read(CHUNK * SECT)
        i = b.find(b"FAT32   ")
        while i >= 0:
            s = i - 82
            if s >= 0 and s % SECT == 0 and b[s + 510:s + 512] == b"\x55\xaa" and b[s + 11:s + 13] == b"\x00\x02":
                n = struct.unpack_from("<I", b, s + 32)[0]
                if n and at + s // SECT + n <= sectors and (best is None or n > best[1]):
                    best = (at + s // SECT, n)
            i = b.find(b"FAT32   ", i + 1)
    return best


def differing(a, b):
    """runs (first, last) of sectors that differ"""
    runs, at = [], 0
    a.seek(0)
    b.seek(0)
    while True:
        x, y = a.read(CHUNK * SECT), b.read(CHUNK * SECT)
        if not x:
            return runs
        if x != y:
            for k in range(0, len(x), SECT):
                if x[k:k + SECT] != y[k:k + SECT]:
                    s = at + k // SECT
                    if runs and runs[-1][1] == s - 1:
                        runs[-1][1] = s
                    else:
                        runs.append([s, s])
        at += CHUNK


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("before")
    p.add_argument("after")
    p.add_argument("--volume", metavar="OUT")
    o = p.parse_args(argv)
    with open(o.before, "rb") as a, open(o.after, "rb") as b:
        size = a.seek(0, 2)
        if size != b.seek(0, 2) or size % SECT:
            print("the copies differ in length, or are not whole sectors")
            return 2
        v = volume(a, size // SECT)
        if not v:
            print("no FAT32 volume in the first copy")
            return 2
        inside = outside = 0
        for first, last in differing(a, b):
            within = v[0] < first and last < v[0] + v[1]      # (the boot sector counts as outside: nothing may change it)
            n = last - first + 1
            inside, outside = inside + n * within, outside + n * (not within)
            print(f"  {'volume +' + str(first - v[0]) if within else 'OUTSIDE ' + str(first)}: {n} sectors")
        print(f"volume at {v[0]}, {v[1]} sectors. Changed in it: {inside}, elsewhere: {outside}")
        if o.volume:
            with open(o.volume, "wb") as w:
                b.seek(v[0] * SECT)
                left = v[1] * SECT
                while left:
                    d = b.read(min(left, CHUNK * SECT))
                    w.write(d)
                    left -= len(d)
    return 1 if outside else 0


if __name__ == "__main__":
    sys.exit(main())
