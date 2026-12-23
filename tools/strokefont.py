# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""MUNIX's stroke fonts (D-027): parse a .strokes source (ui/fonts/munix-sans.strokes) and render it at any size,
smooth (anti-aliased, 8x8 supersampled, 4-bit coverage) or pixel (1-bit, strokes snapped to the pixel grid).
  strokefont.py preview SRC OUT.png       a review sheet: every glyph and sample UI text at the UI's sizes
  strokefont.py pixsheet SRC OUT.png      every glyph at the small pixel sizes, magnified, for hand fixes
Hand fixes: SRC with .pixfix instead of .strokes holds hand-drawn pixel glyphs for single sizes.
Needs Pillow."""
import math
import sys
from PIL import Image, ImageDraw


class Font:
    def __init__(self, path):
        self.glyphs = {}
        self.em, self.ascent, self.descent, self.cap, self.x, self.tracking = 14.0, 10.5, 3.5, 10.0, 7.0, 0.0
        self.weight = {"regular": 1.15, "bold": 1.7}
        self.pixfix = {}
        fixpath = path.rsplit(".", 1)[0] + ".pixfix"
        try:
            self._load_pixfix(fixpath)
        except FileNotFoundError:
            pass
        cur = None
        for n, raw in enumerate(open(path, encoding="utf-8"), 1):
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            tok = line.split()
            try:
                if tok[0] == "metrics":
                    kv = dict(zip(tok[1::2], map(float, tok[2::2])))
                    self.em, self.ascent, self.descent = kv["em"], kv["ascent"], kv["descent"]
                    self.cap, self.x = kv["cap"], kv["x"]
                    self.tracking = kv.get("tracking", 0.0)
                elif tok[0] == "weight":
                    self.weight = dict(zip(tok[1::2], map(float, tok[2::2])))
                elif tok[0] == "glyph":
                    ch = chr(int(tok[1][2:], 16)) if tok[1].startswith("U+") else tok[1]
                    if len(ch) != 1 or ch in self.glyphs:
                        raise ValueError(f"bad or duplicate glyph {tok[1]!r}")
                    cur = self.glyphs[ch] = {"adv": float(tok[2]), "strokes": []}
                elif tok[0] in "LAOD" and cur is not None:
                    nums = [float(v) for t in tok[1:] for v in t.split(",")]
                    cur["strokes"].append((tok[0], nums))
                else:
                    raise ValueError("unknown item")
            except (ValueError, KeyError, IndexError) as e:
                raise SystemExit(f"{path}:{n}: {e}: {line.strip()}")

    def _load_pixfix(self, path):
        """hand-drawn pixel glyphs: 'fix CH SIZE regular|bold ADV TOP' then rows of '.' and 'X' (TOP = the first
        row's height above the baseline in px), ended by a blank line"""
        cur = None
        for n, raw in enumerate(open(path, encoding="utf-8"), 1):
            line = raw.rstrip("\n")
            if line.startswith("#"):
                continue
            if not line.strip():
                cur = None
                continue
            tok = line.split()
            if tok[0] == "fix":
                ch = chr(int(tok[1][2:], 16)) if tok[1].startswith("U+") else tok[1]
                cur = {"adv": int(tok[4]), "top": int(tok[5]), "rows": []}
                self.pixfix[(ch, int(tok[2]), tok[3] == "bold")] = cur
            elif cur is not None and set(line.strip()) <= set(".X"):
                cur["rows"].append(line.strip())
            else:
                raise SystemExit(f"{path}:{n}: bad line: {line}")

    @staticmethod
    def paths(strokes):
        """every stroke as a list of points (font units); dots as one point"""
        out = []
        for kind, v in strokes:
            if kind == "L":
                out.append(("line", list(zip(v[0::2], v[1::2]))))
            elif kind in "AO":
                cx, cy, rx, ry = v[:4]
                a0, a1 = (v[4], v[5]) if kind == "A" else (0.0, 360.0)
                n = max(4, int(abs(a1 - a0) / 6))
                pts = [(cx + rx * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
                        cy + ry * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]
                out.append(("line", pts))
            elif kind == "D":
                out.append(("dot", [(v[0], v[1])]))
        return out

    def metrics(self, size):
        s = size / self.em
        return s, round(self.ascent * s), round(self.em * s)

    def glyph(self, ch, size, style="smooth", bold=False):
        """(advance px, image 'L' of height = round(em * scale), baseline row)"""
        g = self.glyphs.get(ch) or self.glyphs.get("?")
        s, base, h = self.metrics(size)
        adv = max(1, round((g["adv"] + self.tracking) * s))
        w = self.weight["bold" if bold else "regular"] * s
        if style == "smooth":
            k = 8
            img = Image.new("L", (adv * k + 2 * k, h * k), 0)
            d = ImageDraw.Draw(img)
            sw = max(1.0, w * k)
            tf = lambda p: (k + p[0] * s * k, (base - p[1] * s) * k)  # noqa: E731
            for kind, pts in self.paths(g["strokes"]):
                q = [tf(p) for p in pts]
                if kind == "dot":
                    r = sw * 0.65
                    d.ellipse([q[0][0] - r, q[0][1] - r, q[0][0] + r, q[0][1] + r], fill=255)
                    continue
                if len(q) > 1:
                    d.line(q, fill=255, width=int(round(sw)), joint="curve")
                for x, y in (q[0], q[-1]):
                    d.ellipse([x - sw / 2, y - sw / 2, x + sw / 2, y + sw / 2], fill=255)
            img = img.resize((adv + 2, h), Image.BOX)
            img = img.point(lambda v: (v * 15 + 127) // 255 * 17)       # 4-bit coverage
            return adv, img, base
        # pixel: every coordinate snapped to a pixel column / row by one rule, so joins meet; ellipses and arcs drawn
        # on their snapped bounding box (symmetric midpoint curves) instead of from rounded sample points; the
        # stroke width rounded to whole pixels (bold: one more), as a square pen
        pw = max(1, round(w)) + (1 if bold and round(w) <= round(self.weight["regular"] * s) else 0)
        img = Image.new("L", (adv + 2 + pw, h), 0)
        d = ImageDraw.Draw(img)
        X = lambda x: 1 + math.floor(x * s + 1e-6)              # noqa: E731
        Y = lambda y: base - math.ceil(y * s - 0.5 - 1e-6)      # noqa: E731
        for dx in range(pw):
            for dy in range(pw):
                for kind, v in g["strokes"]:
                    if kind == "L":
                        q = [(X(x) + dx, Y(y) - dy) for x, y in zip(v[0::2], v[1::2])]
                        if len(q) == 1:
                            d.point(q[0], fill=255)
                        else:
                            d.line(q, fill=255, width=1)
                    elif kind in "AO":
                        cx, cy, rx, ry = v[:4]
                        box = [X(cx - rx) + dx, Y(cy + ry) - dy, X(cx + rx) + dx, Y(cy - ry) - dy]
                        if box[2] <= box[0] or box[3] <= box[1]:
                            continue
                        if kind == "O":
                            d.ellipse(box, outline=255, width=1)
                        else:                           # ours: counter-clockwise, y up; Pillow: clockwise, y down
                            d.arc(box, start=-v[5], end=-v[4], fill=255, width=1)
                    elif kind == "D":
                        d.point((X(v[0]) + dx, Y(v[1]) - dy), fill=255)
        bb = img.getbbox()                              # at least one empty column after the ink
        if bb and ch != " ":
            adv = max(adv, bb[2] - 1 + 1)
        fix = self.pixfix.get((ch, size, bool(bold)))
        if fix:                                         # a hand-drawn bitmap for this glyph at this size
            img = Image.new("L", (max(len(r) for r in fix["rows"]) + 2, h), 0)
            p = img.load()
            top = base - fix["top"]
            for j, row in enumerate(fix["rows"]):
                for i, c in enumerate(row):
                    if c == "X" and 0 <= top + j < h:
                        p[1 + i, top + j] = 255
            adv = fix["adv"]
        return adv, img, base

    def draw(self, img, xy, text, size, col, style="smooth", bold=False):
        """text onto an RGB image; returns the advance"""
        x, y = xy
        p = img.load()
        iw, ih = img.size
        for ch in text:
            adv, g, base = self.glyph(ch, size, style, bold)
            gp = g.load()
            for j in range(g.height):
                for i in range(g.width):
                    a = gp[i, j]
                    X, Y = x + i - 1, y + j
                    if a and 0 <= X < iw and 0 <= Y < ih:
                        r0, g0, b0 = p[X, Y]
                        p[X, Y] = tuple(round(o + (c - o) * a / 255) for o, c in zip((r0, g0, b0), col))
            x += adv
        return x - xy[0]

    def width(self, text, size, bold=False, style="smooth"):
        if style == "pixel":
            return sum(self.glyph(c, size, "pixel", bold)[0] for c in text)
        s = size / self.em
        return sum(max(1, round(((self.glyphs.get(c) or self.glyphs["?"])["adv"] + self.tracking) * s)) for c in text)


def preview(src, out):
    f = Font(src)
    chars = "".join(chr(c) for c in range(0x20, 0x7F))
    missing = [c for c in chars if c not in f.glyphs]
    W = 900
    blocks = [("smooth", [(11, False), (13, False), (13, True), (17, True), (24, True)]),
              ("pixel", [(12, False), (14, False), (14, True), (16, True), (32, True)])]
    samples = ["The quick brown fox jumps over the lazy dog", "01 Morning Light  4:05  FLAC 44.1 kHz / 16 bit",
               "Now playing \u00b7 Settings \u00b7 Folders \u00b7 Field Recordings"]
    h = 40 + sum(sum(sz * 2 + 6 for sz, _ in sizes) * 2 + 40 for _, sizes in blocks)
    for theme, bg, fg in (("dark", (13, 14, 18), (236, 236, 240)),):
        img = Image.new("RGB", (W, h), bg)
        d = ImageDraw.Draw(img)
        y = 10
        for style, sizes in blocks:
            f.draw(img, (10, y), f"{style.upper()} STYLE", 13, (150, 150, 160), style, True)
            y += 24
            for sz, b in sizes:
                f.draw(img, (10, y), f"{sz}{' bold' if b else ''}: " + chars[:48], sz, fg, style, b)
                y += round(sz * 1.3) + 4
                f.draw(img, (10, y), "    " + chars[48:], sz, fg, style, b)
                y += round(sz * 1.3) + 4
            for sz, b in sizes[:4]:
                for s in samples[:2]:
                    f.draw(img, (10, y), s, sz, fg, style, b)
                    y += round(sz * 1.3) + 2
            y += 16
        img = img.crop((0, 0, W, y))
        img.resize((W * 2, y * 2), Image.NEAREST).save(out)
    print(f"ok: {len(f.glyphs)} glyphs" + (f", missing {''.join(missing)!r}" if missing else ""))


def pixsheet(src, out):
    """every glyph at the small pixel sizes, regular and bold, magnified 6x with a pixel grid"""
    f = Font(src)
    chars = sorted(f.glyphs)
    rows = [(12, False), (14, False), (12, True), (14, True)]
    Z, cell = 6, 22
    img = Image.new("RGB", (len(chars[:50]) * cell * Z // 2 + 40, (len(rows) * 2) * 24 * Z // 2 + 40), (13, 14, 18))
    y = 10
    for sz, b in rows:
        for part in (chars[:50], chars[50:]):
            x = 10
            for ch in part:
                adv, g, base = f.glyph(ch, sz, "pixel", b)
                gp = g.load()
                for j in range(g.height):
                    for i in range(g.width):
                        c = (236, 236, 240) if gp[i, j] else ((40, 42, 50) if j == base else (24, 25, 32))
                        ImageDraw.Draw(img).rectangle([x + i * Z // 2, y + j * Z // 2, x + i * Z // 2 + Z // 2 - 2,
                                                       y + j * Z // 2 + Z // 2 - 2], fill=c)
                x += (g.width + 1) * Z // 2
            y += 22 * Z // 2
    img.save(out)
    print("ok")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "preview":
        preview(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 4 and sys.argv[1] == "pixsheet":
        pixsheet(sys.argv[2], sys.argv[3])
    else:
        print(__doc__)
        sys.exit(2)
