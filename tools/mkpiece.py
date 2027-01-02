#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Pack code that the system reads from the resource store when it needs it (munix/piece.h).

The file: struct piece (magic, all its bytes, number of entries, where each entry begins) | code and constants. It has to run
wherever it is read to, so this refuses what ties code to one place or to the image: variables, addresses of functions or
constants kept in tables, and anything not inside it.

Usage: mkpiece.py PIECE.elf --entries a,b,c -o FILE.piece
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkmod  # noqa: E402  (the ELF reader)

MAGIC = 0x4345504D


class PieceError(Exception):
    pass


def build(blob: bytes, entries: list) -> bytes:
    secs, syms = mkmod.read_elf(blob)
    text = next((s for s in secs if s["name"] == ".text"), None)
    if not text or text["addr"] or not text["size"]:
        raise PieceError("no code at 0 (link it with tools/piece.ld)")
    for s in secs:
        if s["flags"] & mkmod.SHF_ALLOC and s["size"] and s is not text:
            raise PieceError(f"{s['size']} bytes in {s['name']}: a piece has no variables, and no tables of addresses")
    for rs in secs:
        if rs["type"] not in (mkmod.SHT_REL, mkmod.SHT_RELA) or secs[rs["info"]] is not text:
            continue
        for k in range(rs["size"] // rs["entsize"]):
            off, info = struct.unpack_from("<II", rs["data"], k * rs["entsize"])
            sym, typ = syms[info >> 8], info & 0xFF
            if typ in mkmod.R_IGNORE:
                continue
            what = f"at {off:#x}: {sym['name'] or 'a constant'}"
            if sym["shndx"] != text["index"]:
                raise PieceError(f"{what} isn't part of the piece")
            if typ not in mkmod.R_PCREL:
                raise PieceError(f"{what} is used by its address ({mkmod.R_ABS.get(typ, f'relocation type {typ}')}): "
                                 "that is only right in one place")
    head = (12 + 4 * len(entries) + 7) & ~7
    at = []
    for e in entries:
        s = [x for x in syms if x["name"] == e and x["shndx"] == text["index"]]
        if len(s) != 1 or not s[0]["value"] & 1:
            raise PieceError(f"no function {e}")
        at.append(head + s[0]["value"])
    code = text["data"]
    return struct.pack(f"<3I{len(at)}I", MAGIC, head + len(code), len(at), *at).ljust(head, b"\0") + code


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("elf")
    ap.add_argument("--entries", required=True)
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args(argv)
    try:
        with open(a.elf, "rb") as f:
            out = build(f.read(), a.entries.split(","))
    except (PieceError, mkmod.ModError) as e:
        print(f"mkpiece: {a.elf}: {e}", file=sys.stderr)
        return 1
    with open(a.out, "wb") as f:
        f.write(out)
    print(f"mkpiece: {a.out}: {len(out)} B, {len(a.entries.split(','))} entries")
    return 0


if __name__ == "__main__":
    sys.exit(main())
