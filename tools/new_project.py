#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""An empty firmware of your own, in a folder of its own: it builds, starts, shows a number and counts up with A.

  python3 munix/tools/new_project.py FOLDER [--board ap30] [--name NAME] [--licence SPDX]

FOLDER may hold munix/ already and nothing the tool would write over. Where MUNIX isn't in FOLDER/munix yet, the tool says how
to put it there. docs/new-firmware.md goes on from here.
"""
from __future__ import annotations

import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import gen  # noqa: E402

FROM = os.path.join(ROOT, "tools", "new_project")
FILES = {"Makefile": "Makefile", "image.toml": "image.toml", "README.md": "README.md", "gitignore": ".gitignore",
         "part.toml": "parts/@NAME@/component.toml", "main.c": "parts/@NAME@/main.c", "build.yml": ".github/workflows/build.yml"}


def make(folder, board="ap30", name=None, licence="GPL-2.0-only"):
    """Writes the files; returns their names. ValueError says what is wrong, and then nothing has been written."""
    name = name or os.path.basename(os.path.abspath(folder)).lower()
    if not re.fullmatch(r"[a-z][a-z0-9-]{0,19}", name):
        raise ValueError(f"{name!r} can't be the name: small letters, digits and '-', at most 20 (--name)")
    if not os.path.isfile(os.path.join(ROOT, "boards", board, "board.toml")):
        raise ValueError(f"no board {board!r}: there are " + ", ".join(sorted(os.listdir(os.path.join(ROOT, "boards")))))
    wrong, _ = gen.licence_check(licence, "product", "own")     # (or the build would be the first to say it)
    if wrong:
        raise ValueError(f"--licence {licence}: {wrong[0]}. Apps and codec modules of yours may have others: docs/new-firmware.md")
    with open(os.path.join(ROOT, "kernel", "VERSION"), encoding="utf-8") as f:
        version = f.read().strip()
    word = {"NAME": name, "IDENT": name.replace("-", "_").upper(), "BUFFER": name.replace("-", "_"), "BOARD": board,
            "LICENCE": licence, "MUNIX": version, "FILE": name.replace("-", "").upper()[:8]}
    fill = lambda s: re.sub(r"@([A-Z]+)@", lambda m: word[m.group(1)], s)  # noqa: E731
    out = {}
    for src, dst in FILES.items():
        with open(os.path.join(FROM, src), encoding="utf-8") as f:
            out[os.path.join(folder, fill(dst))] = fill(f.read())
    there = [p for p in out if os.path.exists(p)]
    if there:
        raise ValueError("already there: " + ", ".join(there))
    for p, text in out.items():
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8") as f:
            f.write(text)
    return sorted(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--board", default="ap30")
    ap.add_argument("--name", help="default: the folder's")
    ap.add_argument("--licence", default="GPL-2.0-only", help="of your own files (default: GPL-2.0-only)")
    a = ap.parse_args(argv)
    try:
        for p in make(a.folder, a.board, a.name, a.licence):
            print(p)
    except ValueError as e:
        print(f"new_project: {e}", file=sys.stderr)
        return 1
    if not os.path.exists(os.path.join(a.folder, "munix", "project.mk")):
        print(f"\nMUNIX isn't in {os.path.join(a.folder, 'munix')} yet:\n"
              f"  cd {a.folder} && git init && git submodule add https://github.com/ensui-dev/munix munix")
    print("\nThen: make")
    return 0


if __name__ == "__main__":
    sys.exit(main())
