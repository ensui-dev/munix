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
