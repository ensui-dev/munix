#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""MUNIX theme files (UI backlog S-1): a .mthm file from a theme's TOML source and its marks, for one board's
frame-buffer order. The format: ui/core/include/munix/ui_themefile.h (its reader).

  themefile.py build --board BOARD.toml --out FILE.mthm THEME.toml
  themefile.py show FILE.mthm

The source:
  [theme]   name (1-15 printable ASCII characters: what Settings shows and keeps), base ("dark" or "light": the
            built-in theme whose fonts, icons and type it uses), then the colours as in ui/theme/tokens.toml: bg,
            surface, select, text, text_dim, accent, on_accent, divider, shadow; and a theme's own parts, each
            optional: on_surface, on_select, nowbar, on_nowbar (the ink on nowbar; without: on_surface),
            panel, band_cut = true, progress = "segmented"
  [marks]   optional: list (the playing row's glyph, 16 px), big (the same glyph at 32 px: the menu's tile and the
            boot screen), quiet (the number on Now playing), boot_number, charge_number: grey PGM pictures (P2 or P5,
            white = ink), paths relative to the source. A mark keeps its place in its picture, and the picture's
            width and height are its box
  [screens] optional: field, panel, mark, ink, track: the boot and charging screens' colours
            (without: surface, bg, accent, on_surface or text, divider), and quiet, the number's shade (divider)
"""
import argparse
import os
import struct
import sys
import tomllib
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import strokefont  # noqa: E402
from uitheme import rgb565  # noqa: E402

VERSION, HEAD, APP_MAX, FILE_MAX = 1, 144, 2048, 8192
F_BARS, F_SEL, F_CUT, F_SEG, F_NOWBAR = 1, 2, 4, 8, 16
NEED = ["bg", "surface", "select", "text", "text_dim", "accent", "on_accent", "divider", "shadow"]
COLS = NEED + ["on_surface", "on_select", "nowbar", "panel", "on_nowbar", "quiet", "field", "boot_panel",
               "mark", "ink", "track"]
MARKS = ["list", "quiet", "big", "boot_number", "charge_number"]
APP_MARKS = 3


def pgm(path):
    """a grey PGM as strokefont's Gray"""
    with open(path, "rb") as fh:
        b = fh.read()
    tok, i = [], 0
    while len(tok) < 4:
        while i < len(b) and b[i:i + 1].isspace():
            i += 1
        if b[i:i + 1] == b"#":
            while i < len(b) and b[i] != 10:
                i += 1
            continue
        j = i
        while j < len(b) and not b[j:j + 1].isspace():
            j += 1
        if j == i:
            raise SystemExit(f"{path}: not a PGM picture")
        tok.append(b[i:j])
        i = j
    if tok[0] not in (b"P2", b"P5") or not all(t.isdigit() for t in tok[1:]):
        raise SystemExit(f"{path}: not a grey PGM picture (P2 or P5)")
    w, h, top = (int(t) for t in tok[1:])
    if not (0 < w <= 255 and 0 < h <= 127 and 0 < top <= 255):
        raise SystemExit(f"{path}: {w} x {h}, maximum {top}: a mark is at most 255 x 127, 8 bits")
    px = list(b[i + 1:]) if tok[0] == b"P5" else [int(t) for t in b[i:].split()]
    if len(px) < w * h or max(px[:w * h]) > top:
        raise SystemExit(f"{path}: the picture's data is short or out of range")
    g = strokefont.Gray(w, h)
    for k in range(w * h):
        g[k % w, k // w] = (px[k] * 255 + top // 2) // top
    return g


def mark(g, columns):
    """(glyph fields, lines): the ink's box, its place in the picture kept (the pen at column 0, the top at row 0)"""
    q = strokefont.Gray(g.width, g.height)       # below half a coverage step: no ink
    for j in range(g.height):
        for i in range(g.width):
            q[i, j] = (g[i, j] + 8) // 17 * 17
    bb = q.getbbox()
    if not bb:
        raise SystemExit("a mark has no ink")
    x0, y0, x1, y1 = bb
    if x0 > 127:
        raise SystemExit("a mark's ink starts past column 127")
    return (g.width, x0, -y0, x1 - x0, y1 - y0), strokefont.glyph_lines(q, bb, 4, columns, 0)


def name16(s, what):
    if not isinstance(s, str) or not 1 <= len(s) <= 15 or not all(" " <= c <= "~" for c in s) or s != s.strip():
        raise SystemExit(f"{what} {s!r}: 1 to 15 printable ASCII characters, no space at its ends")
    return s.encode().ljust(16, b"\0")


def pack(src, columns, where="."):
    for sec in src:
        if sec not in ("theme", "marks", "screens"):
            raise SystemExit(f"unknown section [{sec}]")
    t, mk, sc = dict(src.get("theme", {})), src.get("marks", {}), src.get("screens", {})
    name, base = name16(t.pop("name", ""), "name"), t.pop("base", "")
    if base not in ("dark", "light"):
        raise SystemExit(f"base {base!r}: dark or light")
    cut, prog = t.pop("band_cut", False), t.pop("progress", "line")
    if not isinstance(cut, bool) or prog not in ("line", "segmented"):
        raise SystemExit("band_cut is true or false, progress is \"line\" or \"segmented\"")
    known = {"theme": (t, NEED + ["on_surface", "on_select", "nowbar", "on_nowbar", "panel"]), "marks": (mk, MARKS),
             "screens": (sc, ["quiet", "field", "panel", "mark", "ink", "track"])}
    for sec, (d, ok) in known.items():
        for k in d:
            if k not in ok:
                raise SystemExit(f"[{sec}]: unknown key {k}")
    for k in NEED:
        if k not in t:
            raise SystemExit(f"[theme]: {k} is missing")
    if "on_nowbar" in t and not ("nowbar" in t and "on_surface" in t):
        raise SystemExit("on_nowbar needs nowbar and on_surface")
    for d in (t, sc):
        for k, v in d.items():
            if not isinstance(v, str) or len(v) != 7 or v[0] != "#" or set(v[1:].lower()) - set("0123456789abcdef"):
                raise SystemExit(f"{k} = {v!r}: a colour is \"#rrggbb\"")
    c = {k: t[k] for k in NEED}
    c.update(on_surface=t.get("on_surface", "#000000"), on_select=t.get("on_select", "#000000"),
             nowbar=t.get("nowbar", "#000000"), panel=t.get("panel", t["surface"]),
             on_nowbar=t.get("on_nowbar", t.get("on_surface", "#000000")), quiet=sc.get("quiet", t["divider"]),
             field=sc.get("field", t["surface"]), boot_panel=sc.get("panel", t["bg"]), mark=sc.get("mark", t["accent"]),
             ink=sc.get("ink", t.get("on_surface", t["text"])), track=sc.get("track", t["divider"]))
    flags = (F_BARS * ("on_surface" in t) | F_SEL * ("on_select" in t) | F_CUT * cut | F_SEG * (prog == "segmented") |
             F_NOWBAR * ("nowbar" in t))
    recs, data, app = bytearray(), bytearray(), 0
    for i, m in enumerate(MARKS):
        if i == APP_MARKS:
            data += b"\0" * (-(HEAD + len(data)) % 4)
            app = HEAD + len(data)
        if m in mk:
            g, lines = mark(pgm(os.path.join(where, mk[m])), columns)
            recs += struct.pack("<BbbBBxH", *g, len(data))
            data += lines
        else:
            recs += bytes(8)
    total = HEAD + len(data)
    if app > APP_MAX or total > FILE_MAX:
        raise SystemExit(f"the marks are too large: {app} bytes for the app (at most {APP_MAX}), {total} in all "
                         f"(at most {FILE_MAX})")
    head = b"MXTH" + struct.pack("<HBB", VERSION, columns, flags) + name + base.encode().ljust(16, b"\0")
    head += struct.pack("<II", total, app)
    body = struct.pack("<24H", *([rgb565(c[k]) for k in COLS] + [0] * (24 - len(COLS)))) + recs + data
    crc_app = zlib.crc32(body[:app - 56], zlib.crc32(head))
    return head + struct.pack("<II", crc_app, zlib.crc32(body[app - 56:])) + body


def show(b):
    if len(b) < HEAD or b[:4] != b"MXTH":
        raise SystemExit("not a theme file")
    ver, columns, flags = struct.unpack_from("<HBB", b, 4)
    total, app, crc_app, crc_scr = struct.unpack_from("<4I", b, 40)
    ok = total == len(b) and HEAD <= app <= total and crc_app == zlib.crc32(b[56:app], zlib.crc32(b[:48])) and \
        crc_scr == zlib.crc32(b[app:])
    parts = [n for k, n in enumerate(("bars", "selection", "band cut", "segments", "now bar")) if flags >> k & 1]
    print(f"{b[8:24].rstrip(bytes(1)).decode('ascii', 'replace')} on {b[24:40].rstrip(bytes(1)).decode('ascii', 'replace')}, "
          f"version {ver}, {'columns' if columns else 'rows'}, {total} bytes ({app} for the app), "
          f"{'sound' if ok else 'DAMAGED'}; its own: {', '.join(parts) or 'none'}")
    for k, n in enumerate(COLS):
        print(f"  {n:<11} 0x{struct.unpack_from('<H', b, 56 + 2 * k)[0]:04x}")
    for k, n in enumerate(MARKS):
        adv, dx, top, w, h, off = struct.unpack_from("<BbbBBxH", b, 104 + 8 * k)
        print(f"  {n:<13} " + (f"{w} x {h} at ({dx}, {-top}) in {adv} wide" if w else "none"))
    return 0 if ok else 1


def main(argv):
    ap = argparse.ArgumentParser(prog="themefile.py")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("--board", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("source")
    p = sub.add_parser("show")
    p.add_argument("file")
    a = ap.parse_args(argv)
    if a.cmd == "show":
        with open(a.file, "rb") as fh:
            return show(fh.read())
    with open(a.source, "rb") as fh:
        src = tomllib.load(fh)
    out = pack(src, strokefont.board_fb_columns(a.board), os.path.dirname(os.path.abspath(a.source)))
    with open(a.out, "wb") as fh:
        fh.write(out)
    return show(out)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
