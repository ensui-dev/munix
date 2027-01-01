#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Post-link provenance check of a GNU ld map file.

Every input the linker used must be one of the object files built from
declared component sources (passed on the command line, normally $(OBJS)).
Anything else fails the build: an archive member (libgcc, libc, libm, ...),
a startup file (crt0.o, crti.o, ...), or any object the build did not make
from a component. This catches implicit library pulls that -nostdlib alone
does not prevent (a stray -lgcc, a toolchain spec file, a linker script
INPUT/GROUP).

Inputs are read from the map's "Archive member included" section, its LOAD
lines and the input-section lines of the memory map. The pseudo-input
"linker stubs" (veneers made by ld itself) is allowed.

With --spare N the code must also leave N bytes of its memory (CODE) free.

Usage: linkcheck.py --map build/t0/t0.map [--spare N] OBJ...
Exit status 0 = clean, 1 = foreign input(s) found or too little room left, 2 = unreadable map.
"""
from __future__ import annotations

import argparse
import os
import re
import sys

PSEUDO_INPUTS = {"linker stubs"}
_SECTION_LINE = re.compile(r"^\s*(?:\S+\s+)?0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+(\S.*?)\s*$")
_ARCHIVE_MEMBER = re.compile(r"^(\S.*\.a)\((.+)\)$")


def map_inputs(text: str):
    """All input files named in a GNU ld map: a set of strings, archive
    members as 'lib.a(member.o)'."""
    found = set()
    lines = text.splitlines()
    i = 0
    if lines and lines[0].startswith("Archive member included"):
        i = 1
        while i < len(lines):
            ln = lines[i]
            if ln and not ln[0].isspace():
                if ln.startswith(("Merging program properties", "Merging object attributes",
                                  "Discarded input sections", "There are no discarded",
                                  "Memory Configuration", "Allocating common symbols")):
                    break
                found.add(ln.strip())
            i += 1
    in_map = False
    for ln in lines[i:]:
        if ln.startswith("Linker script and memory map"):
            in_map = True
            continue
        if not in_map:
            continue
        if ln.startswith("LOAD "):
            found.add(ln[5:].strip())
            continue
        if ln.startswith(("START GROUP", "END GROUP", "OUTPUT(")):
            continue
        m = _SECTION_LINE.match(ln)
        if m:
            path = m.group(1)
            if "=" in path or path.startswith(("load address", "PROVIDE", "ASSERT")):
                continue
            found.add(path)
    return found


def check(text: str, objects, root: str = ".", lto: str | None = None):
    """Return the inputs that are not among `objects` (normalised paths). lto: where gcc puts what it makes of them when
    they are optimised together (its -dumpdir): one file of code, and beside each object its debug information."""
    allowed = {os.path.normpath(os.path.join(root, o)) for o in objects}
    if lto is not None:
        allowed |= {o + ".debug.temp.o" for o in allowed} | {os.path.normpath(os.path.join(root, lto + "ltrans0.ltrans.o"))}
    bad = []
    for inp in sorted(map_inputs(text)):
        if inp in PSEUDO_INPUTS:
            continue
        m = _ARCHIVE_MEMBER.match(inp)
        if m:
            bad.append(f"archive member {inp} (no component provides archives)")
            continue
        if inp.endswith(".a"):
            bad.append(f"archive {inp} (no component provides archives)")
            continue
        if os.path.normpath(os.path.join(root, inp)) not in allowed:
            bad.append(f"input {inp} is not built from a declared component source")
    return bad


def code_room(text: str):
    """Bytes of the region CODE behind the end of the code, or None: the map names no such region or end."""
    region = re.search(r"^CODE\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)", text, re.M)
    end = re.search(r"^\s+0x([0-9a-fA-F]+)\s+__text_end = ", text, re.M)
    if not region or not end:
        return None
    return int(region[1], 16) + int(region[2], 16) - int(end[1], 16)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--map", required=True, help="GNU ld map file (-Wl,-Map)")
    ap.add_argument("--spare", type=int, default=0, metavar="N", help="bytes the code must leave free")
    ap.add_argument("--lto", metavar="PREFIX", help="the objects were optimised together, with this -dumpdir")
    ap.add_argument("objects", nargs="*", help="object files built from component sources")
    args = ap.parse_args(argv)
    try:
        with open(args.map, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError as e:
        print(f"linkcheck: error: {e}", file=sys.stderr)
        return 2
    if "Linker script and memory map" not in text:
        print(f"linkcheck: error: {args.map} is not a GNU ld map file", file=sys.stderr)
        return 2
    bad = check(text, args.objects, lto=args.lto)
    if args.spare:
        room = code_room(text)
        if room is None:
            print(f"linkcheck: error: {args.map} does not say how much room the code has", file=sys.stderr)
            return 2
        if room < args.spare:
            bad.append(f"the code leaves {room} bytes of its room free, {args.spare} are asked for (SPARE)")
    for b in bad:
        print(f"linkcheck: error: {b}", file=sys.stderr)
    if not bad:
        print(f"linkcheck: {args.map}: {len(args.objects)} inputs, all from declared components")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
