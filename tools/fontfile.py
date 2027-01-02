#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""MUNIX font files (feature F-006, D-035; specs ui.md § Text beyond ASCII): the characters beyond the image's
built-in set, as strikes in the formats the UI's draw loop takes, for one board's frame-buffer order.

  fontfile.py build --board BOARD.toml --out FILE.mfnt [--unifont unifont.hex(.gz)] [--noto NOTO.otf --sizes 11,13,17]
                    [--chars FILE]   (only the characters in FILE, UTF-8: a smaller file, or a test's)
                    [--stroke ui/fonts/munix-sans.strokes --tokens ui/theme/tokens.toml [--stored]]
                    (complete strikes of the image's own font for every Large text size the image has no table
                    for, D-039, F-5: the tokens' `large` sizes less the built-in ones; with --stored also those of the
                    tokens' type.stored: six in all today, the most a file holds, so one more size needs
                    another format version)

GNU Unifont (16 px bitmaps) gives the pixel strike, 1 bpp; Noto Sans CJK JP (outlines) gives the smooth strikes,
4-bit coverage, rendered here at each size. The output's glyph lines are made by tools/strokefont.py's glyph_lines,
so a fallback glyph is drawn by the same code as a built-in one. The fonts themselves are downloaded by the user
and never go into git; their licence (SIL OFL 1.1) travels with the file built from them.

File layout (little-endian):
  header   32 bytes: "MXFN", u16 version 1, u8 columns (1: lines are columns), u8 strikes, then per strike its
           entry offset (u32, up to 6 strikes)
  strike   32 bytes: u8 size, bpp, style (0 smooth, 1 pixel), weight, ascent, descent, line_h, mask_bits;
           u32 offset of its block table; u32 glyph count; u8 flags (bit 0 COMPLETE: the strike covers the image's
           built-in set too, so a size the image has no font for is drawn from it whole; D-039; 0 in older files,
           which keep their meaning); the rest zero
  blocks   256 x u32: per block of 256 code points (U+0000-U+FFFF) the offset of its sector, 0 = none
  block    one 512-byte sector: 256 x u16 offsets of its glyph records from the sector's start (0 = no glyph),
           then the records: {u8 adv, i8 dx, i8 top, u8 w, u8 h, u8 pad, u16 len} and len bytes of lines,
           each record starting on 4 bytes
"""
import argparse
import gzip
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import datafile  # noqa: E402
import strokefont  # noqa: E402

BUILTIN = set(range(0x20, 0x7F)) | {0x00B7, 0x2026, 0x2212, 0x2013}   # the image's own (D-023)
STYLE_SMOOTH, STYLE_PIXEL = 0, 1
FLAG_COMPLETE = 1                                # strike flags (D-039)
FLAG_LETTERS = 2                                 # letters with marks and other signs, drawn for this very size


def unifont_glyphs(path):
    """{code point: (adv, Gray, base)}: Unifont's 8 or 16 x 16 bitmaps, baseline at row 14 (2 rows of descent)"""
    op = gzip.open if path.endswith(".gz") else open
    out = {}
    with op(path, "rt") as fh:
        for line in fh:
            cp_s, _, bits = line.strip().partition(":")
            cp = int(cp_s, 16)
            if cp > 0xFFFF or cp in BUILTIN or cp < 0xA0:
                continue
            w = len(bits) // 4                   # 32 hex digits: 8 wide, 64: 16 wide
            g = strokefont.Gray(w + 2, 16)
            for row in range(16):
                v = int(bits[row * w // 4:(row + 1) * w // 4], 16)
                for col in range(w):
                    if v >> (w - 1 - col) & 1:
                        g[col + 1, row] = 255
            out[cp] = (w, g)
    return out


def otf_cmap(path):
    """the code points an OpenType font maps (its 'cmap' table, format 4 or 12)"""
    b = open(path, "rb").read()
    n = struct.unpack_from(">H", b, 4)[0]
    off = None
    for i in range(n):
        tag, _, o, _ = struct.unpack_from(">4sIII", b, 12 + 16 * i)
        if tag == b"cmap":
            off = o
    if off is None:
        raise SystemExit(f"{path}: no cmap table")
    nsub = struct.unpack_from(">H", b, off + 2)[0]
    best = None
    for i in range(nsub):
        plat, enc, so = struct.unpack_from(">HHI", b, off + 4 + 8 * i)
        fmt = struct.unpack_from(">H", b, off + so)[0]
        if plat == 3 and fmt in (4, 12) and (best is None or fmt == 12):
            best = (fmt, off + so)
    if not best:
        raise SystemExit(f"{path}: no Unicode cmap")
    fmt, t = best
    cps = set()
    if fmt == 12:
        ng = struct.unpack_from(">I", b, t + 12)[0]
        for i in range(ng):
            a, z, _ = struct.unpack_from(">III", b, t + 16 + 12 * i)
            cps.update(range(a, z + 1))
    else:
        segx2 = struct.unpack_from(">H", b, t + 6)[0]
        ends = struct.unpack_from(f">{segx2 // 2}H", b, t + 14)
        starts = struct.unpack_from(f">{segx2 // 2}H", b, t + 16 + segx2)
        for a, z in zip(starts, ends):
            if a != 0xFFFF:
                cps.update(range(a, z + 1))
    return cps


def noto_glyphs(path, size, cps):
    """{code point: (adv, Gray)} rendered by FreeType at size px, the pen at column 1, the baseline at the
    font's ascent row; and the metrics (ascent, descent)"""
    from PIL import Image, ImageDraw, ImageFont
    font = ImageFont.truetype(path, size)
    asc, desc = font.getmetrics()
    out = {}
    for cp in sorted(cps):
        ch = chr(cp)
        adv = int(round(font.getlength(ch)))
        img = Image.new("L", (adv + 4, asc + desc + 2), 0)
        ImageDraw.Draw(img).text((1, 0), ch, font=font, fill=255)
        g = strokefont.Gray(img.width, img.height)
        px = img.load()
        for y in range(img.height):
            for x in range(img.width):
                g[x, y] = px[x, y]
        out[cp] = (adv, g)
    return out, asc, desc


def lower(g, n):
    """the picture with n empty rows above it"""
    if not n:
        return g
    out = strokefont.Gray(g.width, g.height + n)
    for y in range(g.height):
        for x in range(g.width):
            out[x, y + n] = g[x, y]
    return out


def strike(entries, bpp, columns, base):
    """per code point a record: header and lines (glyph_lines); mask bits per strike (16 or 32)"""
    minor = 0
    boxes = {}
    for cp, (adv, g) in entries.items():
        bb = strokefont.ink_box(g, bpp, columns)
        boxes[cp] = bb
        if bb:
            minor = max(minor, (bb[3] - bb[1]) if columns else (bb[2] - bb[0]))
    mask_bytes = 2 if minor <= 16 else 4
    recs = {}
    for cp, (adv, g) in entries.items():
        bb = boxes[cp]
        if not bb:
            recs[cp] = struct.pack("<BbbBBBH", min(adv, 255), 0, 0, 0, 0, 0, 0)
            continue
        x0, y0, x1, y1 = bb
        lines = strokefont.glyph_lines(g, bb, bpp, columns, mask_bytes)
        rec = struct.pack("<BbbBBBH", min(adv, 255), x0 - 1, base - y0, x1 - x0, y1 - y0, 0, len(lines)) + lines
        recs[cp] = rec + b"\0" * (-len(rec) % 4)
    return recs, (mask_bytes * 8 if bpp == 1 else 0)


def pack(strikes, columns):
    """strikes: [(meta dict, records)] -> the file's bytes"""
    out = bytearray(32)
    out[0:4] = b"MXFN"
    struct.pack_into("<HBB", out, 4, 1, columns, len(strikes))
    entry_at = []
    for _ in strikes:
        while len(out) % 32:
            out.append(0)
        entry_at.append(len(out))
        out += bytes(32)
    for k, (meta, recs) in enumerate(strikes):
        struct.pack_into("<I", out, 8 + 4 * k, entry_at[k])
        while len(out) % 512:
            out.append(0)
        table = len(out)
        out += bytes(256 * 4)
        e = entry_at[k]
        struct.pack_into("<8BIIB", out, e, meta["size"], meta["bpp"], meta["style"], meta["weight"], meta["ascent"],
                         meta["descent"], meta["line_h"], meta["mask_bits"], table, len(recs), meta.get("flags", 0))
        blocks = {}
        for cp in recs:
            blocks.setdefault(cp >> 8, []).append(cp)
        for blk in sorted(blocks):
            while len(out) % 512:
                out.append(0)
            start = len(out)
            struct.pack_into("<I", out, table + 4 * blk, start)
            offs = bytearray(512)
            body = bytearray()
            for cp in sorted(blocks[blk]):
                at = 512 + len(body)
                if at > 0xFFFF:
                    raise SystemExit(f"strike {meta['size']}: block U+{blk:02X}xx over 64 KiB")
                struct.pack_into("<H", offs, 2 * (cp & 0xFF), at)
                body += recs[cp]
            out += offs + body
    return bytes(out)


def build(args):
    columns = strokefont.board_fb_columns(args.board)
    keep = None
    if args.chars:
        with open(args.chars, encoding="utf-8") as fh:
            keep = {ord(ch) for ch in fh.read()}
    strikes = []
    if args.unifont:
        glyphs = unifont_glyphs(args.unifont)
        if keep is not None:
            glyphs = {cp: v for cp, v in glyphs.items() if cp in keep}
        recs, mb = strike(glyphs, 1, columns, 14)
        strikes.append(({"size": 16, "bpp": 1, "style": STYLE_PIXEL, "weight": 0, "ascent": 14, "descent": 2,
                         "line_h": 16, "mask_bits": mb}, recs))
        print(f"unifont: {len(recs)} glyphs, {mb}-bit masks")
    if args.noto:
        cps = {cp for cp in otf_cmap(args.noto) if cp <= 0xFFFF and cp >= 0xA0 and cp not in BUILTIN}
        if keep is not None:
            cps &= keep
        for size in [int(x) for x in args.sizes.split(",") if x]:
            glyphs, asc, desc = noto_glyphs(args.noto, size, cps)
            recs, _ = strike(glyphs, 4, columns, asc)
            strikes.append(({"size": size, "bpp": 4, "style": STYLE_SMOOTH, "weight": 0, "ascent": asc,
                             "descent": desc, "line_h": asc + desc, "mask_bits": 0}, recs))
            print(f"noto {size} px: {len(recs)} glyphs")
    if args.stroke:                              # the image's own font at sizes it has no table for (D-039)
        if not args.tokens:
            raise SystemExit("--stroke needs --tokens (the sizes come from the type tokens)")
        t = strokefont.ui_tokens(args.tokens, args.ui)
        f = strokefont.Font(args.stroke if args.stroke != "tokens" else datafile.of(t, "font", "source"))
        need = strokefont.stored_fonts(t, args.stored)
        letters = set()                          # the pixel sizes that also get the letters beyond ASCII
        if t["font"].get("marks"):
            f.load_marks(datafile.find(t["font"]["marks"]))
            sizes = {k: r for lg in (False, True) for k, r in strokefont.role_fonts(t, lg).items()}
            drawn = {size for _, size in f.marks}    # (the marks are drawn for the bold weight)
            letters = {k for k, r in sizes.items() if k[0] == "pixel" and k[1] in drawn and k[2] and strokefont.made_chars(t, r) is None}
        for style, size, bold in sorted(set(need) | letters):
            s, base, hgt = f.metrics(size)
            glyphs, gbase = {}, base
            full = (style, size, bold) in need
            for ch in strokefont.CHARS if full else "":   # the built-in set, drawn as cgen draws the image's tables
                adv, g, gbase = f.glyph(ch, size, style, bold)
                glyphs[ord(ch)] = (adv, g)
            if (style, size, bold) in letters:
                made = {ch: f.marked(m, size, bold) if m else f.glyph(ch, size, style, bold)
                        for ch, m in f.letters(size).items()}
                low = max(gbase, *(b for _, _, b in made.values()))    # one baseline for all: the tallest letter's
                glyphs = {cp: (adv, lower(g, low - gbase)) for cp, (adv, g) in glyphs.items()}
                glyphs.update((ord(ch), (adv, lower(g, low - b))) for ch, (adv, g, b) in made.items())
                gbase = low
            missing = BUILTIN - set(glyphs) if full else set()
            if missing:
                raise SystemExit(f"--stroke: no glyph for {sorted(missing)} (a complete strike covers the built-in set)")
            bpp = 4 if style == "smooth" else 1
            recs, mb = strike(glyphs, bpp, columns, gbase)
            strikes.append(({"size": size, "bpp": bpp, "style": STYLE_SMOOTH if style == "smooth" else STYLE_PIXEL,
                             "weight": int(bold), "ascent": base, "descent": round(f.descent * s), "line_h": hgt,
                             "mask_bits": mb, "flags": (FLAG_COMPLETE if full else 0) |
                             (FLAG_LETTERS if (style, size, bold) in letters else 0)}, recs))
            print(f"stroke {style} {size} px{' bold' if bold else ''}: {len(recs)} glyphs{', complete' if full else ''}")
    if not strikes:
        raise SystemExit("nothing to build: give --unifont, --noto and / or --stroke")
    if len(strikes) > 6:
        raise SystemExit("at most 6 strikes")
    data = pack(strikes, columns)
    if os.path.dirname(args.out):
        os.makedirs(os.path.dirname(args.out), exist_ok=True)   # (a build's gen directory)
    with open(args.out, "wb") as fh:
        fh.write(data)
    print(f"{args.out}: {len(data)} bytes, {len(strikes)} strikes")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--board", required=True)
    b.add_argument("--out", required=True)
    b.add_argument("--unifont")
    b.add_argument("--noto")
    b.add_argument("--sizes", default="11,13,17")
    b.add_argument("--chars")
    b.add_argument("--stroke", help="the drawing; `tokens`: the one the tokens' [font] source names")
    b.add_argument("--stored", action="store_true", help="with --stroke: the sizes of the tokens' type.stored too")
    b.add_argument("--tokens")
    b.add_argument("--ui", help="with --stroke: the product's manifest (its [ui] section)")
    a = ap.parse_args(argv)
    if a.cmd == "build":
        build(a)


if __name__ == "__main__":
    main()
