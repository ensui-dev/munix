#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Does an app container (.mapp) fit the arena a product reads it into? The same sum as services/apps' app_place_ex():
the header, code, data and bss (rounded up to 8), the start block, then the stack, within the arena rounded down to 8;
and the file itself, which is read whole into the arena first. Prints the need and the margin; exit 1 if it does not
fit, so the build fails instead of the boot ("UI APP REFUSED: TOO BIG").

    tools/appfit.py FILE.mapp ARENA_BYTES [--name NAME] [--pool KIB --guard BYTES]

ARENA_BYTES is what the product hands app_place_ex (its buffer less any guard bytes; [[resource]] arena_reserve).
--pool: the KiB that must be left behind the app for sys_mem_get() ([[resource]] arena_pool), so that an app that has
grown stops the build and doesn't quietly run without what it wanted the memory for. Counted for the arena address that
leaves least: the pool starts on a whole KiB, after the app's guard zone."""
import argparse
import struct
import sys

HDR = 160                    # sizeof(struct mapp_header), munix/mapp.h
APP_START = 36               # sizeof(struct app_start) on the target (munix/app.h; checked in services/apps)
MAPP_MAGIC = 0x5050414D
MAPP_TYPE_APP = 1
MAPP_TYPE_SERVICE = 3        # a service loaded on demand (services/svcmod): the same layout


def need(blob: bytes):
    """(bytes the placement needs, the file's length); ValueError for something that is not an app container"""
    if len(blob) < HDR:
        raise ValueError("shorter than its header")
    magic, _ver, typ = struct.unpack_from("<IHH", blob, 0)
    if magic != MAPP_MAGIC or typ not in (MAPP_TYPE_APP, MAPP_TYPE_SERVICE):
        raise ValueError("not a native app container")
    code, data, bss, stack = struct.unpack_from("<4I", blob, 24)
    start_at = (HDR + code + data + bss + 7) & ~7
    return start_at + APP_START + stack, len(blob)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Does an app container fit the arena it is placed in?")
    ap.add_argument("mapp")
    ap.add_argument("arena", type=lambda s: int(s, 0))
    ap.add_argument("--name", default=None, help="the resource's name, for the message")
    ap.add_argument("--pool", type=int, default=0, help="KiB that must be left for sys_mem_get()")
    ap.add_argument("--guard", type=int, default=0, help="bytes between the app and its pool, at most")
    a = ap.parse_args(argv)
    name = a.name or a.mapp
    with open(a.mapp, "rb") as f:
        blob = f.read()
    try:
        n, length = need(blob)
    except ValueError as e:
        print(f"appfit: {name}: {e}", file=sys.stderr)
        return 1
    top = a.arena & ~7
    if n > top or length > a.arena:
        print(f"appfit: {name} needs {max(n, length)} bytes, the arena has {top}: {max(n, length) - top} over",
              file=sys.stderr)
        return 1
    print(f"appfit: {name} needs {n} of {top} bytes in its arena, {top - n} left")
    if a.pool:
        kib = max(0, top - n - a.guard - 1023) // 1024
        if kib < a.pool:
            print(f"appfit: {name} leaves {kib} KiB for its pool, {a.pool} are wanted", file=sys.stderr)
            return 1
        print(f"appfit: {name}: {kib} KiB for its pool, {a.pool} wanted")
    return 0


if __name__ == "__main__":
    sys.exit(main())
