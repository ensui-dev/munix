#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Several C files as one object ([product] joined, docs/building.md).

The parts that an image always has are compiled once more, together: small functions disappear into their callers, equal
ones become one. The result is one ordinary object. For that the compiler has to know which functions and variables somebody
outside the group uses. Everything else is the group's own.

  joined.py uses --out FILE SOURCE...          the names that occur outside the group: in the tree's sources, whatever this
                                               image has of them, so that the group comes out the same in every image
  joined.py wrap --src S --obj O --uses FILE --nm NM --out W
                                               W: a source that includes S and marks those of its names that are in FILE
  joined.py check --nm NM --object J --alone OBJ... -- OTHER...
                                               no other object of the image asks for a name that J has made its own, weakly
                                               (then it would be silently absent) or replaces one (then both would be there)
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

PLACES = ("arch", "boards", "drivers", "kernel", "products", "sdk", "services", "soc", "third_party", "ui")
KINDS = (".c", ".h", ".S", ".ld", ".toml")
# names that are put together by macros or by gen.py
MADE = re.compile(r"rk_irq\d+_handler$|fault_\w+$")
WORD = re.compile(r"[A-Za-z_]\w*")


def strip_comments(s: str) -> str:
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", s, flags=re.S)


def header_names(s: str) -> set:
    """The names a header uses, not those it only declares: what stands in its macros, in its inline functions and behind '='."""
    s = strip_comments(s)
    used = set()
    for m in re.finditer(r"^[ \t]*#(?:[^\n\\]|\\.|\\\n)*", s, flags=re.M):
        line = m.group(0)
        d = re.match(r"[ \t]*#[ \t]*define[ \t]+\w+(\([^)]*\))?", line)
        used |= set(WORD.findall(line[d.end():] if d else line))
    s = re.sub(r"^[ \t]*#(?:[^\n\\]|\\.|\\\n)*", " ", s, flags=re.M)
    depth, start, i = 0, 0, 0
    for i, c in enumerate(s):                    # bodies in braces (struct members too: harmless)
        if c == "{":
            if depth == 0:
                start = i
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                used |= set(WORD.findall(s[start:i]))
    for m in re.finditer(r"=([^;{]*);", s):
        used |= set(WORD.findall(m.group(1)))
    return used


def elsewhere(d, group):
    """A folder whose code never shares an image with the group: another product, and the first stage, an image of its own."""
    part = d.split(os.sep)
    if part[0] == "products" and len(part) > 1:
        return not any(g.startswith(os.sep.join(part[:2]) + os.sep) for g in group)
    return part[0] == "soc" and part[-1] == "first"


def trees(munix):
    """(folder, where its names begin): MUNIX's own places and, for a project beside it, all of the project."""
    for place in PLACES:
        yield os.path.join(munix, place), munix
    if munix:
        for x in sorted(os.listdir(".")):
            if os.path.isdir(x) and not x.startswith(".") and x not in ("build", "tests", "docs") and \
                    os.path.realpath(x) != os.path.realpath(munix):
                yield x, ""


def uses(sources, out, munix=""):
    group = {os.path.normpath(x) for x in sources}
    names = set()
    for place, base in trees(munix):
        for r, dirs, files in os.walk(place):
            dirs[:] = sorted(x for x in dirs if not elsewhere(os.path.relpath(os.path.join(r, x), base or "."), group)
                             and not (munix and os.path.realpath(os.path.join(r, x)) == os.path.realpath(munix)))
            for f in files:
                p = os.path.join(r, f)
                if os.path.relpath(p, base or ".") in group or not f.endswith(KINDS):
                    continue
                with open(p, encoding="utf-8", errors="replace") as h:
                    s = h.read()
                if f.endswith(".toml"):
                    s = re.sub(r"#[^\n]*", " ", s)
                elif not f.endswith(".h"):
                    s = strip_comments(s)
                names |= header_names(s) if f.endswith(".h") else set(WORD.findall(s))
    write(out, "\n".join(sorted(names)) + "\n")


def write(path, text):                           # only when it says something new: what depends on it stays as it is
    if os.path.exists(path):
        with open(path, encoding="utf-8") as h:
            if h.read() == text:
                return
    with open(path, "w", encoding="utf-8") as h:
        h.write(text)


def symbols(nm, objs):
    """(name, type letter) of every global symbol, file by file."""
    text = subprocess.run([nm, "-g", *objs], check=True, capture_output=True, text=True).stdout
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 2 and len(f[-2]) == 1:
            yield f[-1], f[-2]


def wrap(src, obj, usesfile, nm, out):
    with open(usesfile, encoding="utf-8") as h:
        used = set(h.read().split())
    mine = sorted({n for n, t in symbols(nm, [obj]) if t not in "Uwv" and (n in used or MADE.match(n))})
    write(out, f"/* made by tools/joined.py */\n#include \"{src}\"\n" +
          "".join(f"extern __typeof__({n}) {n} __attribute__((externally_visible));\n" for n in mine))


def check(nm, joined, alone, others):
    have = {n for n, t in symbols(nm, [joined]) if t not in "Uwv"}
    own = {n for n, t in symbols(nm, alone) if t not in "Uwv"} - have
    wrong = sorted({n for n, _ in symbols(nm, others)} & own)
    for n in wrong:
        print(f"joined: {n} is used or replaced outside the group, but tools/joined.py found no source that names it", file=sys.stderr)
    return 1 if wrong else 0


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    others = []
    if "--" in argv:
        i = argv.index("--")
        argv, others = argv[:i], argv[i + 1:]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="what", required=True)
    u = sub.add_parser("uses")
    u.add_argument("--out", required=True)
    u.add_argument("--munix", default="", help="MUNIX's folder, when the build runs in a project's")
    u.add_argument("source", nargs="+")
    w = sub.add_parser("wrap")
    for a in ("--src", "--obj", "--uses", "--nm", "--out"):
        w.add_argument(a, required=True)
    c = sub.add_parser("check")
    c.add_argument("--nm", required=True)
    c.add_argument("--object", required=True)
    c.add_argument("--alone", nargs="+", required=True)
    a = ap.parse_args(argv)
    if a.what == "uses":
        uses(a.source, a.out, a.munix)
    elif a.what == "wrap":
        wrap(a.src, a.obj, a.uses, a.nm, a.out)
    else:
        return check(a.nm, a.object, a.alone, others)
    return 0


if __name__ == "__main__":
    sys.exit(main())
