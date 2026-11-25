#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Generate ui/console/font5x7.c from tools/font5x7.txt (the readable font source).

  python3 -I tools/fontgen.py [--check]     --check: exit 1 if the C file is out of date
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "tools", "font5x7.txt")
OUT = os.path.join(ROOT, "ui", "console", "font5x7.c")


def load(path=SRC):
    rows = []
    for line in open(path, encoding="ascii"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        code, glyph = line.split()
        r = glyph.split("|")
        if len(r) != 7 or any(len(x) != 5 or set(x) - set(".#") for x in r):
            raise ValueError(f"glyph {code}: need 7 rows of 5 '.'/'#'")
        rows.append((int(code, 16), [int(x.replace("#", "1").replace(".", "0"), 2) for x in r]))
    if [c for c, _ in rows] != list(range(0x20, 0x7F)):
        raise ValueError("need exactly the code points 0x20..0x7E in order")
    return rows


def render(rows):
    out = []
    for code, bits in rows:
        ch = chr(code)
        label = "' '" if ch == " " else {"\\": "backslash"}.get(ch, ch)
        out.append("    { " + ", ".join(f"0x{b:02X}" for b in bits) + f" }},  /* 0x{code:02X} {label} */")
    return ("/* SPDX-License-Identifier: GPL-2.0-only */\n"
            "/* Copyright (c) the MUNIX contributors */\n"
            "/*\n"
            " * MUNIX console font: 5x7 pixels in a 6x8 cell, ASCII 0x20..0x7E. An original\n"
            " * design drawn for MUNIX (no third-party font). One byte per row, bit 4 =\n"
            " * leftmost pixel. GENERATED from tools/font5x7.txt by tools/fontgen.py.\n"
            " */\n"
            "#include <stdint.h>\n"
            "#include \"munix/console.h\"\n\n"
            "const uint8_t console_font5x7[95][7] = {\n" + "\n".join(out) + "\n};\n")


def main(argv):
    text = render(load())
    if "--check" in argv:
        return 0 if open(OUT).read() == text else 1
    open(OUT, "w").write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
