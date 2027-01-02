# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Data that a manifest names (font drawings, icons, sprites): the project's own file, or else MUNIX's of that name."""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find(name, root=ROOT):
    """`name` as the build's folder has it (a project's, or MUNIX's own), else as MUNIX has it. In both: the project's, and
    it is said, since the same name may be a mistake."""
    theirs = os.path.join(root, name)
    if os.path.exists(name):
        if os.path.exists(theirs) and not os.path.samefile(name, theirs):
            print(f"{name}: the project's own file, not MUNIX's", file=sys.stderr)
        return name
    if os.path.exists(theirs):
        return theirs
    raise FileNotFoundError(f"{name}: neither in {os.getcwd()} nor in {root}")


# what a UI tokens file names, and what it means when it names none: table, key -> MUNIX's file
NAMED = {("font", "source"): "ui/fonts/munix-sans.strokes", ("font", "marks"): None,
         ("icons", "source"): "ui/fonts/munix-icons.strokes", ("icons", "sprites"): "ui/theme/sprites.txt"}


def of(tokens, table, key):
    """the file that [table] key of the tokens (as read) means; None: none"""
    name = tokens.get(table, {}).get(key) or NAMED[table, key]
    try:
        return find(name) if name else None
    except FileNotFoundError as e:
        raise SystemExit(f"[{table}] {key}: {e}") from None


def all_of(tokens):
    """every file these tokens draw from, hand-drawn sizes (.pixfix) beside a drawing too"""
    out = []
    for table, key in NAMED:
        p = of(tokens, table, key)
        fix = p.rsplit(".", 1)[0] + ".pixfix" if p and p.endswith(".strokes") else ""
        out += [x for x in (p, fix if fix and os.path.exists(fix) else None) if x]
    for p in out:                                # (each can be read; the builder packs the files that were opened)
        open(p, "rb").close()
    return out
