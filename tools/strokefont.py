# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""MUNIX's stroke fonts (D-027): parse a .strokes source (ui/fonts/munix-sans.strokes) and render it at any size,
smooth (anti-aliased, 8x8 supersampled, 4-bit coverage) or pixel (1-bit, strokes snapped to the pixel grid).
  strokefont.py preview SRC OUT.png       a review sheet: every glyph and sample UI text at the UI's sizes
  strokefont.py pixsheet SRC OUT.png      every glyph at the small pixel sizes, magnified, for hand fixes
  strokefont.py cgen --tokens T --board B [--stored] [--ui P] --out-c C --out-h H
                                          ui/core's C font tables for the sizes a product's themes use, in its
                                          board's frame-buffer order (the build runs it: ui/core component.toml)
Hand fixes: SRC with .pixfix instead of .strokes holds hand-drawn pixel glyphs for single sizes.
The rasteriser is pure Python (deterministic: the generated C is the same everywhere); Pillow only for the
preview sheets."""
import math
import os
import sys
import unicodedata

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import datafile  # noqa: E402


class Gray:
    """a small greyscale bitmap (values 0..255); load() returns itself for img[i, j] access like Pillow's"""
    def __init__(self, w, h):
        self.width, self.height, self.px = w, h, [0] * (w * h)

    def load(self):
        return self

    def __getitem__(self, ij):
        return self.px[ij[1] * self.width + ij[0]]

    def __setitem__(self, ij, v):
        i, j = ij
        if 0 <= i < self.width and 0 <= j < self.height:
            self.px[j * self.width + i] = v

    def getbbox(self):
        xs = [k % self.width for k, v in enumerate(self.px) if v]
        ys = [k // self.width for k, v in enumerate(self.px) if v]
        return (min(xs), min(ys), max(xs) + 1, max(ys) + 1) if xs else None


SS = 4                                                  # smooth: 4 x 4 samples per pixel -> 16 levels -> 4 bits


def _smooth(paths, s, base, w, h, sw):
    """coverage of round-capped strokes of width sw px: each sample inside when within sw / 2 of a segment"""
    hit = bytearray(w * SS * h * SS)
    W = w * SS
    r = sw / 2.0
    for kind, pts in paths:
        q = [(1 + x * s, base - y * s) for x, y in pts]
        segs = [(q[0], q[0])] if kind == "dot" or len(q) == 1 else list(zip(q, q[1:]))
        rr = r * 1.3 if kind == "dot" else r
        for (x0, y0), (x1, y1) in segs:
            dx, dy = x1 - x0, y1 - y0
            ll = dx * dx + dy * dy
            i0 = max(0, int((min(x0, x1) - rr) * SS)); i1 = min(W - 1, int((max(x0, x1) + rr) * SS) + 1)
            j0 = max(0, int((min(y0, y1) - rr) * SS)); j1 = min(h * SS - 1, int((max(y0, y1) + rr) * SS) + 1)
            for j in range(j0, j1 + 1):
                py = (j + 0.5) / SS
                for i in range(i0, i1 + 1):
                    px = (i + 0.5) / SS
                    t = 0.0 if ll == 0 else max(0.0, min(1.0, ((px - x0) * dx + (py - y0) * dy) / ll))
                    ex, ey = px - (x0 + t * dx), py - (y0 + t * dy)
                    if ex * ex + ey * ey <= rr * rr:
                        hit[j * W + i] = 1
    out = Gray(w, h)
    for j in range(h):
        for i in range(w):
            n = sum(hit[(j * SS + v) * W + i * SS + u] for v in range(SS) for u in range(SS))
            out.px[j * w + i] = (n * 15 + 8) // 16 * 17            # 4-bit coverage, as 0..255
    return out


def _line(img, x0, y0, x1, y1):
    """Bresenham, both ends included"""
    dx, dy = abs(x1 - x0), -abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err = dx + dy
    while True:
        img[x0, y0] = 255
        if x0 == x1 and y0 == y1:
            return
        e2 = 2 * err
        if e2 >= dy:
            err += dy
            x0 += sx
        if e2 <= dx:
            err += dx
            y0 += sy


def _ellipse_arc(img, box, a0, a1):
    """the pixels of the ellipse inscribed in box = (x0, y0, x1, y1) (inclusive, rows down) whose angle lies in
    [a0, a1] degrees (counter-clockwise, y up); symmetric: computed for one quadrant's columns and rows and mirrored"""
    x0, y0, x1, y1 = box
    cx, cy, a, b = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2, (y1 - y0) / 2
    pts = set()
    for x in range(x0, x1 + 1):                          # by column: flat parts
        u = (x - cx) / a if a else 0.0
        dy = b * math.sqrt(max(0.0, 1 - u * u))
        y = math.floor(cy - dy + 0.5)
        pts.update({(x, y), (x, y0 + y1 - y)})
    for y in range(y0, y1 + 1):                          # by row: steep parts
        v = (y - cy) / b if b else 0.0
        dx = a * math.sqrt(max(0.0, 1 - v * v))
        x = math.floor(cx - dx + 0.5)
        pts.update({(x, y), (x0 + x1 - x, y)})
    full = (a1 - a0) >= 360
    for x, y in pts:
        if not full:
            ang = math.degrees(math.atan2((cy - y) / (b or 1), (x - cx) / (a or 1))) % 360
            lo = a0 % 360
            span = a1 - a0
            if (ang - lo) % 360 > span + 4:              # 4 degrees of slack so arc ends meet their lines
                continue
        img[x, y] = 255


def _pixel(strokes, s, base, w, h, pw):
    """strokes snapped to the pixel grid by one rule; a square pen pw px wide"""
    img = Gray(w, h)
    X = lambda x: 1 + math.floor(x * s + 1e-6)              # noqa: E731
    Y = lambda y: base - math.ceil(y * s - 0.5 - 1e-6)      # noqa: E731
    for dx in range(pw):
        for dy in range(pw):
            for kind, v in strokes:
                if kind == "L":
                    q = [(X(x) + dx, Y(y) - dy) for x, y in zip(v[0::2], v[1::2])]
                    if len(q) == 1:
                        img[q[0]] = 255
                    for (xa, ya), (xb, yb) in zip(q, q[1:]):
                        _line(img, xa, ya, xb, yb)
                elif kind in "AO":
                    cx, cy, rx, ry = v[:4]
                    box = (X(cx - rx) + dx, Y(cy + ry) - dy, X(cx + rx) + dx, Y(cy - ry) - dy)
                    if box[2] <= box[0] or box[3] <= box[1]:
                        continue
                    _ellipse_arc(img, box, *((0.0, 360.0) if kind == "O" else (v[4], v[5])))
                elif kind == "D":
                    img[X(v[0]) + dx, Y(v[1]) - dy] = 255
    return img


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
                    like = self.glyphs[tok[4]]["strokes"] if len(tok) > 3 and tok[3] == "of" else []
                    cur = self.glyphs[ch] = {"adv": float(tok[2]), "strokes": list(like)}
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

    # what Unicode's table says otherwise than letters are drawn: the Czech and Slovak ď ľ ť with an apostrophe, the
    # Latvian ones with a comma below, ģ with one above
    DRAWN = {**{c: (c0, "\u0315") for c, c0 in zip("\u010f\u013e\u0165\u013d", "dltL")},
             **{c: (c0, "\u0326") for c, c0 in zip("\u0122\u0136\u0137\u013b\u013c\u0145\u0146\u0156\u0157", "GKkLlNnRr")},
             "\u0123": ("g", "\u0312")}

    def load_marks(self, path):
        """the marks over and under letters (ui/fonts/munix-sans.marks): {(mark, size): (where, gap, rows)}"""
        self.marks, cur = {}, None
        for n, raw in enumerate(open(path, encoding="utf-8"), 1):
            tok = raw.split()
            if not tok or raw.startswith("#"):
                cur = None if not tok else cur
            elif tok[0] == "mark" and len(tok) == 5 and tok[3] in ("over", "under", "right"):
                cur = []
                for size in tok[2].split(","):
                    self.marks[(chr(int(tok[1][2:], 16)), int(size))] = (tok[3], int(tok[4]), cur)
            elif cur is not None and set(tok[0]) <= set(".X"):
                cur.append(tok[0])
            else:
                raise SystemExit(f"{path}:{n}: bad line: {raw.strip()}")

    def letters(self, size):
        """the characters beyond the built-in set this font has at a pixel size: its own, and a letter with one mark"""
        out = {c: None for c in self.glyphs if c not in CHARS}
        for cp in [*range(0xC0, 0x250), *range(0x1E00, 0x1F00)]:
            made = self.DRAWN.get(chr(cp)) or unicodedata.normalize("NFD", chr(cp))
            if chr(cp) not in out and len(made) == 2 and made[0] in self.glyphs and (made[1], size) in self.marks:
                out[chr(cp)] = tuple(made)
        return out

    def marked(self, made, size, bold):
        """(advance, Gray, baseline row) of a letter with a mark, in pixels"""
        letter, mark = made
        where, gap, rows = self.marks[(mark, size)]
        if where == "over":                              # (without their dots)
            letter = {"i": "\u0131", "j": "\u0237"}.get(letter, letter)
        adv, g, base = self.glyph(letter, size, "pixel", bold)
        x0, y0, x1, y1 = g.getbbox()
        mw, up = len(rows[0]), 0
        if where == "right":
            left, mx, my = 0, x1 + gap, y0
            adv = max(adv, mx + mw)
        else:                                            # centred on the letter's ink; a wider mark moves the letter
            mx = (x0 + x1 - mw + 1) // 2
            left = max(0, 1 - mx)
            mx += left
            adv = max(adv + left, mx + mw)
            my = y0 - gap - len(rows) if where == "over" else base + 1 + gap
            up = max(0, -my)
        img = Gray(max(g.width + left, mx + mw + 1), max(g.height + up, my + up + len(rows)))
        for y in range(g.height):
            for x in range(g.width):
                if g[x, y]:
                    img[x + left, y + up] = 255
        for j, row in enumerate(rows):
            for i, c in enumerate(row):
                if c == "X":
                    img[mx + i, my + up + j] = 255
        return adv, img, base + up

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
        """(advance px, Gray of height = round(em * scale) with values 0..255, baseline row). Pure Python and
        deterministic, so the generated C tables are the same on every machine."""
        g = self.glyphs.get(ch) or self.glyphs.get("?")
        s, base, h = self.metrics(size)
        adv = max(1, round((g["adv"] + self.tracking) * s))
        w = self.weight["bold" if bold else "regular"] * s
        if style == "smooth":
            img = _smooth(self.paths(g["strokes"]), s, base, adv + 2, h, w)
        else:
            pw = max(1, round(w)) + (1 if bold and round(w) <= round(self.weight["regular"] * s) else 0)
            # the square pen grows up from each stroke, so a stroke at the cap height needs pw - 1 rows above it:
            # without them the top row of every capital was cut (one row where the other strokes have pw)
            base += pw - 1
            h += pw - 1
            img = _pixel(g["strokes"], s, base, adv + 2 + pw, h, pw)
            bb = img.getbbox()                          # at least one empty column after the ink
            if bb and ch != " ":
                adv = max(adv, bb[2])
            fix = self.pixfix.get((ch, size, bool(bold)))
            if fix:                                     # a hand-drawn bitmap for this glyph at this size
                img = Gray(max(len(r) for r in fix["rows"]) + 2, h)
                top = base - fix["top"]
                for j, row in enumerate(fix["rows"]):
                    for i, c in enumerate(row):
                        if c == "X" and 0 <= top + j < h:
                            img.px[(top + j) * img.width + 1 + i] = 255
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
    from PIL import Image, ImageDraw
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
    from PIL import Image, ImageDraw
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


# ---- C tables for ui/core (deterministic: committed, checked by tools/tests/test_strokefont.py) ----
EXTRAS = [0x00B7, 0x2026, 0x2212, 0x2013]                # after ASCII 0x20..0x7E, in this order (ui_font.h)
CHARS = [chr(c) for c in range(0x20, 0x7F)] + [chr(c) for c in EXTRAS]


ROLES = ("caption", "body", "label", "title", "heading", "hero")
NAME = "MUNIX"                                   # the name on screen of a product that gives none


def ui_tokens(tokens, ui=None):
    """The product's tokens: the file's, less what its manifest's [ui] section (ui: the manifest's path) leaves out
    (docs/new-firmware.md). Beside the file's own tables: "ui" = {"name", "styles", "chars": {role: characters}}."""
    import tomllib
    with open(tokens, "rb") as fh:
        t = tomllib.load(fh)
    sec = {}
    if ui:
        with open(ui, "rb") as fh:
            sec = tomllib.load(fh).get("ui", {})

    def known(what, given, have):
        for x in given:
            if x not in have:
                raise SystemExit(f"{ui}: [ui] {what}: no {x!r} here (there are: {', '.join(have)})")
        if not given:
            raise SystemExit(f"{ui}: [ui] {what}: at least one")
        return [x for x in have if x in given]   # (in the tokens' order)
    themes = sec.get("themes", list(t["theme"]))
    known("themes", themes, list(t["theme"]))
    themes = list(dict.fromkeys(themes))         # (in the product's order: the first is its default)
    styles = known("styles", sec.get("styles", ["smooth", "pixel"]), ["smooth", "pixel"])
    chars = sec.get("chars", {})
    if chars:
        known("chars", list(chars), list(ROLES))
    for n in themes:
        th = t["theme"][n]
        if th["style"] == "retro" and th["font"] not in styles:
            raise SystemExit(f"{ui}: [ui] styles: the theme {n!r} needs {th['font']!r}")
        if th["font"] not in styles:
            th["font"] = styles[0]
    t["theme"] = {n: t["theme"][n] for n in themes}
    if not sec.get("large_text", True):
        for r in ROLES:
            t["type"][r].pop("large", None)
    scene = sec.get("scene", {})
    if scene:
        known("scene", list(scene), ["nodes", "arena"])
    for k, lo, hi, step in (("nodes", 8, 128, 1), ("arena", 256, 8192, 8)):
        if k in scene and not (lo <= scene[k] <= hi and scene[k] % step == 0):
            raise SystemExit(f"{ui}: [ui] scene: {k} is {lo} to {hi}" + (f", a multiple of {step}" if step > 1 else ""))
    name = sec.get("name", NAME)
    for ch in name:
        if ch not in CHARS:
            raise SystemExit(f"{ui}: [ui] name: the font has no {ch!r}")
    for sizes in t["type"].get("stored", {}).values():
        for k in sizes:
            sizes[k] = sizes[k].replace("{name}", name)
    chars = {r: c + (name if r == "hero" else "") for r, c in chars.items()}
    t["ui"] = {"name": name, "styles": styles, "large": sec.get("large_text", True), "chars": chars,
               "scene": scene}
    return t


def roles(t):
    return [(k, v) for k, v in t["type"].items() if k != "stored"]


def role_fonts(t, large=False):
    """every (style, size, bold) the themes' text roles use (large: at Large, a role's `large` sizes, else its own:
    F-5), with the roles that use it"""
    out = {}
    for th in t["theme"].values():
        # a modern theme follows the user's font-style setting (D-027): both styles; a retro theme keeps its own
        for st in t["ui"]["styles"] if th["style"] == "modern" else [th["font"]]:
            for role, spec in roles(t):
                size = (spec.get("large", spec) if large else spec)[st]
                out.setdefault((st, int(size), bool(spec["bold"]) or th.get("weight") == "bold"), set()).add(role)
    return out


def stored_named(t):
    """{(style, size, bold): the characters that stay in the code}, as the tokens' type.stored has them"""
    named = t["type"].get("stored", {})
    return {(st, int(s.rstrip("b")), s.endswith("b")): keep for st, l in named.items() for s, keep in l.items()}


def stored_fonts(t, stored=False):
    """every (style, size, bold) the image keeps in its font file, with metrics only in its code: the Large sizes no
    normal role has (D-039) and, with stored (an image that carries the file), those the tokens name"""
    named = set(stored_named(t)) if stored else set()
    built, large = set(role_fonts(t)), set(role_fonts(t, True))
    return sorted((large - built) | (named & (built | large)))


def made_chars(t, using):
    """the characters a size is made for, by the roles that use it ([ui] chars): None = all"""
    if any(r not in t["ui"]["chars"] for r in using):
        return None
    return "".join(sorted(set("".join(t["ui"]["chars"][r] for r in using))))


def font_name(style, size, bold):
    return f"ui_font_{style}_{size}{'b' if bold else ''}"


def board_fb_columns(board):
    """1 when the board's frame buffer stores screen columns contiguously (board.toml display.fb = "columns-rtl")"""
    import tomllib
    with open(board, "rb") as fh:
        disp = tomllib.load(fh).get("board", {}).get("display", {})
    return 1 if disp.get("fb", "rows") == "columns-rtl" else 0


def glyph_lines(g, bb, bpp, columns, mask_bytes):
    """a glyph's line data in the draw loop's format (font_c; tools/fontfile.py for the font files): per line along
    the major axis, a mask (1 bpp) or first / length / 4-bit coverage (4 bpp)"""
    x0, y0, x1, y1 = bb
    data = bytearray()
    for m in (range(x0, x1) if columns else range(y0, y1)):
        line = [g[m, j] for j in range(y0, y1)] if columns else [g[i, m] for i in range(x0, x1)]
        if bpp == 1:
            v = 0
            for k, px in enumerate(line):
                if px >= 128:
                    v |= 1 << k
            data += v.to_bytes(mask_bytes, "little")
        else:
            nib = [px // 17 for px in line]
            nz = [k for k, a in enumerate(nib) if a]
            first, n = (nz[0], nz[-1] - nz[0] + 1) if nz else (0, 0)
            data += bytes((first, n))
            span = nib[first:first + n]
            for k in range(0, n, 2):
                data.append(span[k] << 4 | (span[k + 1] if k + 1 < n else 0))
    return bytes(data)


def lab_cp(lab):
    """the character of a glyph's label (cgen: U+XXXX or its repr)"""
    import ast
    return chr(int(lab[2:], 16)) if lab.startswith("U+") else ast.literal_eval(lab.replace("* /", "*/"))


def ink_box(g, bpp, columns):
    """the ink box; a 1-bpp line longer than a 32-bit mask is cut at its far end (the descender of ( ) | in the
    32 px font of the word mark, the volume and the letter, which show none of them)"""
    bb = g.getbbox()
    if bb and bpp == 1:
        x0, y0, x1, y1 = bb
        if columns and y1 - y0 > 32:
            bb = (x0, y0, x1, y0 + 32)
        elif not columns and x1 - x0 > 32:
            bb = (x0, y0, x0 + 32, y1)
    return bb


def font_c(name, entries, bpp, columns, size, base, desc, hgt, label, ascent=None, metrics_only=False,
           bold=False, keep="", only=None):
    """one ui_font in C from rendered glyphs: entries = [(label, adv, Gray)], images with the pen at column 1 and the
    baseline at row `base`. Returns (header line, C text). The formats are chosen for the draw loop on a Cortex-M3
    (D-030), per glyph, along the board's major axis (columns when the frame buffer keeps screen columns contiguous):
     - 1 bpp: one mask per line, bit k = the k-th pixel along it (16 or 32 bits): the loop visits only the set bits;
     - 4 bpp: per line one byte for the first inked pixel, one for the inked length, then that span's coverage, two
       pixels a byte (high nibble first), each line starting on a byte.
    metrics_only: the glyph records without their lines (bits NULL): a Large size the image draws from its font file
    (D-039), measured here without a fetch. only: the characters made ([ui] chars), None all; another one keeps its
    metrics and draws the empty box."""
    glyphs, data = [], bytearray()
    kept = metrics_only and bool(keep)           # some lines stay: the others' offset says they are stored
    minor_max = 0

    def box(g):
        return ink_box(g, bpp, columns)
    for _, adv, g in entries:
        bb = box(g)
        if bb:
            minor_max = max(minor_max, (bb[3] - bb[1]) if columns else (bb[2] - bb[0]))
    mask_bytes = 2 if minor_max <= 16 else 4
    for lab, adv, g in entries:
        bb = box(g)
        if bb is None:
            glyphs.append((adv, 0, 0, 0, 0, 0))
            continue
        x0, y0, x1, y1 = bb
        if bpp == 1:
            while len(data) % mask_bytes:
                data.append(0)
            off = len(data) // mask_bytes
        else:
            off = len(data)
        if (kept and lab_cp(lab) not in keep) or (only is not None and lab_cp(lab) not in only):
            off = 0xFFFF
        else:
            data += glyph_lines(g, bb, bpp, columns, mask_bytes)
        # dx: ink column relative to the pen; top: rows above the baseline row of the first ink row
        glyphs.append((adv, x0 - 1, base - y0, x1 - x0, y1 - y0, off))
    if max((gl[5] for gl in glyphs), default=0) > 0xFFFF:
        raise SystemExit(f"{name}: offsets do not fit 16 bits")
    c = [f"\n/* {name}: {label}; {'one mask per line' if bpp == 1 else 'per line: first, length, 4-bit coverage'} */\n"]
    if metrics_only:
        c[0] = (f"\n/* {name}: {label}; the lines of {keep!r}; the others come from the image's font file */\n"
                if kept else
                f"\n/* {name}: {label}; metrics only: its lines come from the image's font file (D-039) */\n")
    if only is not None:
        c[0] = f"\n/* {name}: {label}; made for {only!r} alone (the product's [ui] chars) */\n"
    if metrics_only and not kept:
        pass
    elif bpp == 1:
        words = [int.from_bytes(data[k:k + mask_bytes], "little") for k in range(0, len(data), mask_bytes)]
        c.append(f"static const {'uint16_t' if mask_bytes == 2 else 'uint32_t'} {name}_bits[{max(1, len(words))}] = {{\n")
        for k in range(0, len(words), 12):
            c.append("    " + ", ".join(f"0x{v:0{mask_bytes * 2}x}" for v in words[k:k + 12]) + ",\n")
    else:
        c.append(f"static const uint8_t {name}_bits[{max(1, len(data))}] = {{\n")
        for k in range(0, len(data), 16):
            c.append("    " + ", ".join(f"0x{v:02x}" for v in data[k:k + 16]) + ",\n")
    if not metrics_only or kept:
        c.append("};\n")
    c.append(f"static const struct ui_glyph {name}_glyphs[{len(entries)}] = {{\n")
    for (lab, *_), (adv, dx, top, w, hh, off) in zip(entries, glyphs):
        c.append(f"    {{ {adv}, {dx}, {top}, {w}, {hh}, {off} }},  /* {lab} */\n")
    c.append("};\n")
    mb = mask_bytes * 8 if bpp == 1 else 0
    # the ascent the layout uses: the font's own, raised to the tallest glyph's top so no ink lies above the text box
    asc = max([ascent if ascent is not None else base] + [gl[2] for gl in glyphs if gl[4]])
    bits = "0" if metrics_only and not kept else f"{name}_bits"
    c.append(f"const struct ui_font {name} = {{ {size}, {bpp}, {asc}, {desc}, {hgt}, {columns}, {mb}, {int(bold)}, "
             f"{name}_glyphs, {{ .{'m' + str(mb) if bpp == 1 else 'b'} = {bits} }} }};\n")
    nbytes = 0 if metrics_only and not kept else len(data)
    what = "metrics only" if metrics_only and not kept else f"{nbytes} bytes of glyphs"
    return f"extern const struct ui_font {name};    /* {label}, {what} */\n", "".join(c)


def cgen(src, tokens, columns=0, stored=False, ui=None):
    """the text fonts' C tables for the sizes a product's themes use; columns = 1 stores glyph lines as columns"""
    t = ui_tokens(tokens, ui)
    src = src or datafile.of(t, "font", "source")
    f = Font(src)
    lack = [ch for ch in CHARS if ch not in f.glyphs]
    if "?" in lack:
        raise SystemExit(f"{src}: no '?', which stands for every character a font doesn't have")
    if lack:
        print(f"{src}: drawn as '?': {' '.join(lack)}", file=sys.stderr)
    hdr = ("/* SPDX-License-Identifier: MIT */\n/* Copyright (c) the MUNIX contributors */\n"
           "/* GENERATED by tools/strokefont.py cgen from the font the product's UI tokens name, for the sizes the\n"
           f"   product's themes use, glyph bits {'by column' if columns else 'by row'} (the board's frame-buffer "
           "order). Do not edit. */\n")
    h = [hdr, "#ifndef MUNIX_UI_FONTS_GEN_H\n#define MUNIX_UI_FONTS_GEN_H\n\n#include \"munix/ui_font.h\"\n\n"]
    c = [hdr, "#include <stdint.h>\n#include \"munix/ui_fonts_gen.h\"\n"]
    large_only, named = stored_fonts(t, stored), stored_named(t) if stored else {}
    using = role_fonts(t)
    built = [f for f in sorted(using) if f not in large_only]
    for style, size, bold in built + large_only:
        name = font_name(style, size, bold)
        s, base, hgt = f.metrics(size)
        entries = []
        gbase = base
        for ch in CHARS:
            adv, g, gbase = f.glyph(ch, size, style, bold)
            lab = f"U+{ord(ch):04X}" if ord(ch) > 0x7E else repr(ch).replace("*/", "* /")
            entries.append((lab, adv, g))
        hl, cl = font_c(name, entries, 4 if style == "smooth" else 1, columns, size, gbase, round(f.descent * s), hgt,
                        f"{style} {size} px{' bold' if bold else ''}", ascent=base, bold=bold,
                        metrics_only=(style, size, bold) in large_only,
                        keep=named.get((style, size, bold), ""),
                        only=None if (style, size, bold) in large_only else made_chars(t, using[(style, size, bold)]))
        h.append(hl)
        c.append(cl)
    h.append("\n#endif\n")
    return "".join(h), "".join(c)


def cgen_main(argv):
    """cgen --tokens T --board B --out-c C --out-h H (the build runs it per product: ui/core component.toml)"""
    import argparse
    ap = argparse.ArgumentParser(prog="strokefont.py cgen")
    ap.add_argument("--src", help="another drawing than the tokens' [font] source")
    ap.add_argument("--tokens", required=True)
    ap.add_argument("--board", required=True)
    ap.add_argument("--stored", action="store_true", help="the image carries its font file (tools/fontfile.py "
                    "--stored): the sizes of the tokens' type.stored without their lines")
    ap.add_argument("--ui", help="the product's manifest: its [ui] section chooses themes, styles and characters")
    ap.add_argument("--out-c", required=True)
    ap.add_argument("--out-h", required=True)
    a = ap.parse_args(argv)
    h, c = cgen(a.src, a.tokens, board_fb_columns(a.board), a.stored, a.ui)
    for path, text in ((a.out_h, h), (a.out_c, c)):
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        if not os.path.exists(path) or open(path).read() != text:
            open(path, "w").write(text)
    return 0


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "cgen":
        sys.exit(cgen_main(sys.argv[2:]))
    elif len(sys.argv) == 4 and sys.argv[1] == "preview":
        preview(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 4 and sys.argv[1] == "pixsheet":
        pixsheet(sys.argv[2], sys.argv[3])
    else:
        print(__doc__)
        sys.exit(2)
