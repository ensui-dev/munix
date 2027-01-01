#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Prints the logs that test images saved on the internal flash (docs/testlog.md).

  testlog.py DUMP              all logs in a dump, oldest first (the dump may start anywhere: the logs are looked for)
  testlog.py DUMP --last       the newest one only
  testlog.py DUMP --run N      that run only
"""
import argparse
import struct
import sys
import zlib

SECTOR, SLOT = 512, 32
HEAD = struct.Struct("<2I12s9I")


def logs(data: bytes):
    """every whole log in a dump, as dictionaries"""
    found = []
    for at in range(0, len(data) - SECTOR + 1, SECTOR):
        if data[at:at + 4] != b"TLOG":
            continue
        raw = data[at:at + HEAD.size]
        _, version, image, code, run, size, text_crc, finished, ok, starts, cut, head_crc = HEAD.unpack(raw)
        if zlib.crc32(raw[:-4]) != head_crc or version != 1 or size > (SLOT - 1) * SECTOR:
            continue
        text = data[at + SECTOR:at + SECTOR + size]
        found.append({"image": image.split(b"\0")[0].decode("ascii", "replace"), "code": code, "run": run, "finished": bool(finished),
                      "ok": bool(ok), "starts": starts, "cut": cut, "whole": len(text) == size and zlib.crc32(text) == text_crc,
                      "text": text.decode("ascii", "replace")})
    return sorted(found, key=lambda x: x["run"])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dump")
    ap.add_argument("--last", action="store_true")
    ap.add_argument("--run", type=int)
    a = ap.parse_args(argv)
    with open(a.dump, "rb") as f:
        found = logs(f.read())
    if a.run is not None:
        found = [x for x in found if x["run"] == a.run]
    if a.last:
        found = found[-1:]
    for x in found:
        print(f"== run {x['run']}: {x['image']}, code {x['code']:08X}, {'finished' if x['finished'] else 'NOT finished'}"
              f"{'' if x['whole'] else ', TEXT DAMAGED'}{', %d lines left out' % x['cut'] if x['cut'] else ''}")
        print(x["text"])
    if not found:
        print("no log found", file=sys.stderr)
    return 0 if found and all(x["whole"] for x in found) else 1


if __name__ == "__main__":
    sys.exit(main())
