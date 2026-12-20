#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Prepare the M10b / M11a card folder: DEST/APPS/ with the built apps and three files the launcher must refuse.

    tools/m10b_card.py DEST [--apps build/m10b/apps]        (M11a: --apps build/m11a/apps)

DEST is the card's root (or a folder copied to it). Written: every .mapp in the apps folder (as built);
short.mapp (hello cut short by 40 bytes: refused at load, the sizes disagree with the file), junk.mapp (3000
pseudo-random bytes: "NOT AN APP" in the list), newabi.mapp (hello marked as built for app ABI 1.9: "WRONG ABI" in
the list). Run `make PRODUCT=tests/images/m10b/image.toml` first.
"""
import argparse
import os
import random
import shutil
import struct
import sys


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("dest")
    ap.add_argument("--apps", default="build/m10b/apps")
    a = ap.parse_args(argv)
    out = os.path.join(a.dest, "APPS")
    os.makedirs(out, exist_ok=True)
    built = sorted(f for f in os.listdir(a.apps) if f.endswith(".mapp")) if os.path.isdir(a.apps) else []
    if "hello.mapp" not in built:
        print(f"m10b_card: no hello.mapp in {a.apps}: build the image first", file=sys.stderr)
        return 1
    for f in built:
        shutil.copyfile(os.path.join(a.apps, f), os.path.join(out, f))
    with open(os.path.join(a.apps, "hello.mapp"), "rb") as f:
        hello = f.read()
    with open(os.path.join(out, "short.mapp"), "wb") as f:
        f.write(hello[:-40])
    with open(os.path.join(out, "junk.mapp"), "wb") as f:
        f.write(bytes(random.Random(1).randrange(256) for _ in range(3000)))
    b = bytearray(hello)
    struct.pack_into("<I", b, 8, 0x00010009)                 # header abi: 1.9
    with open(os.path.join(out, "newabi.mapp"), "wb") as f:
        f.write(bytes(b))
    print(f"m10b_card: {out}: {len(built) + 3} files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
