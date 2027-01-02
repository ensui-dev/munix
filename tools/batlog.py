#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Prints the battery logs that T51 saved on the internal flash (docs/t51.md).

  batlog.py DUMP               the newest run in a dump, as CSV (the dump may start anywhere)
  batlog.py DUMP --run N       that run
  batlog.py DUMP --summary     one line per run and part
"""
import argparse
import struct
import sys
import zlib

SECTOR, RECORDS = 512, 41
HEAD, REC = struct.Struct("<IHH4BI"), struct.Struct("<I3H2B")
KIND = ["base", "before", "early", "late", "channel", "event"]
LOAD = ["base", "screen", "core A", "core B", "all", "music"]
EVENT = ["", "start", "restart", "off: low", "off: floor", "off: time", "cable in", "cable out", "charger done", "end", "steps off"]


def sectors(data: bytes):
    """{run: [sector, ...]} in the order they were written"""
    runs = {}
    for at in range(0, len(data) - SECTOR + 1, SECTOR):
        s = data[at:at + SECTOR]
        if s[:4] != b"BLOG" or zlib.crc32(s[:-4]) != int.from_bytes(s[-4:], "little"):
            continue
        _, run, seq, part, count, version, speed, boot = HEAD.unpack_from(s)
        if version != 1 or count > RECORDS:
            continue
        recs = [REC.unpack_from(s, HEAD.size + i * REC.size) for i in range(count)]
        runs.setdefault(run, []).append({"seq": seq, "part": part, "speed": speed, "boot": boot, "recs": recs})
    for v in runs.values():
        v.sort(key=lambda x: x["seq"])
    return runs


def rows(run):
    """part, seconds, kind, what, raw mean, raw lowest, raw highest, mV, level, USB power, charging"""
    for s in run:
        for ds, total, lo, hi, what, level in s["recs"]:
            kind, step = what & 15, what >> 4
            name = (EVENT[step] if step < len(EVENT) else "?") if kind == 5 else str(step) if kind == 4 else LOAD[step] if step < len(LOAD) else "?"
            yield (s["part"], ds / 10, KIND[kind] if kind < len(KIND) else "?", name, total / 16, lo & 0x3FF, hi & 0x3FF,
                   round(total * 5000 / 16384), level, lo >> 15, hi >> 15)


def gaps(run):
    """sequence numbers that are missing: a sector that couldn't be written or read"""
    have = {s["seq"] for s in run}
    return [n for n in range(max(have) + 1) if n not in have]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dump")
    ap.add_argument("--run", type=int)
    ap.add_argument("--summary", action="store_true")
    a = ap.parse_args(argv)
    with open(a.dump, "rb") as f:
        runs = sectors(f.read())
    if not runs or (a.run is not None and a.run not in runs):
        print("no log found", file=sys.stderr)
        return 1
    bad = 0
    for n in sorted(runs) if a.summary else [a.run if a.run is not None else max(runs)]:
        miss = gaps(runs[n])
        bad |= bool(miss)
        if miss:
            print(f"run {n}: missing sectors {miss}", file=sys.stderr)
        if not a.summary:
            print("part,seconds,kind,what,raw,raw_low,raw_high,mv,level,usb,charging")
            for r in rows(runs[n]):
                print(",".join(str(x) for x in r))
            continue
        for p in sorted({s["part"] for s in runs[n]}):
            rr = [r for r in rows([s for s in runs[n] if s["part"] == p])]
            volts = [r[7] for r in rr if r[2] == "base"]
            print(f"run {n} part {p}: {len(rr)} records, {rr[-1][1] / 3600:.2f} h, {volts[0] if volts else '-'} to {volts[-1] if volts else '-'} mV, "
                  f"events: {', '.join(r[3] for r in rr if r[2] == 'event')}")
    return bad


if __name__ == "__main__":
    sys.exit(main())
