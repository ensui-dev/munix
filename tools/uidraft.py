# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""UI drafts: every screen and component of the UI design system (specs ui.md), built only from a tokens file, on the
panel of a board (its size and visible shape from board.toml), in every theme of the tokens file. For reviewing
designs before ui/core draws them on the device.
Fonts are stand-ins until MUNIX's own stroke font exists (D-027): DejaVu Sans (smooth) and Terminus (pixel), from the
host's font folders. Needs Pillow.
usage: uidraft.py TOKENS.toml BOARD.toml OUTDIR"""
import os
import sys
import tomllib
from PIL import Image, ImageDraw, ImageFont

TOK = tomllib.load(open(sys.argv[1], "rb"))
DISP = tomllib.load(open(sys.argv[2], "rb"))["board"]["display"]
OUT = sys.argv[3]
W, H = int(DISP["w"]), int(DISP["h"])
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen  # noqa: E402  (display_insets: the build's own panel-shape rule)

SHAPELESS = [False]
INSET = gen.display_insets(DISP)
SP, TY, BARS, LST, CONT, COV, PRG, RAD = (TOK[k] for k in ("space", "type", "bars", "list", "content", "cover",
                                                         "progress", "radius"))


def inset(y):
    d = min(y, H - 1 - y)
    return INSET[d] if d < len(INSET) else 0


def span(y0, y1):
    if SHAPELESS[0] or y0 >= H:
        return 0, W - 1
    m = max(inset(y) for y in range(max(0, y0), min(H - 1, y1) + 1))
    return m, W - 1 - m


def content(y0, y1):
    """the content columns of rows y0..y1: the panel's span, then the margin"""
    l, r = span(y0, y1)
    return max(l, CONT["margin"]), min(r, W - 1 - CONT["margin"])


def hexc(s):
    s = s.lstrip("#")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


class Theme:
    def __init__(self, name, d):
        self.name, self.style, self.font = name, d["style"], d["font"]
        self.all_bold = d.get("weight") == "bold"
        self.now_time = d.get("now_time", "both")
        self.retro = self.style == "retro"
        self.c = {k: hexc(v) for k, v in d.items() if isinstance(v, str) and v.startswith("#")}
        self.palette = [hexc(v) for v in d.get("palette", [])]
        self.sprite = {k: hexc(v) for k, v in d.get("sprite", {}).items()}
        for k in ("segments", "word", "eq"):
            setattr(self, k, [hexc(v) for v in d.get(k, [])])
        self._fonts = {}

    def f(self, role):
        if role not in self._fonts:
            spec = dict(TY[role])
            if self.all_bold:
                spec["bold"] = True
            size = spec[self.font]
            if OWN is not None:
                self._fonts[role] = OwnFont(size, self.font, spec["bold"])
                return self._fonts[role]
            if self.font == "smooth":
                path = "/usr/share/fonts/TTF/DejaVuSans%s.ttf" % ("-Bold" if spec["bold"] else "")
            else:
                path = "/usr/share/fonts/misc/ter-x%d%s.pcf.gz" % (size, "b" if spec["bold"] else "n")
            self._fonts[role] = ImageFont.truetype(path, size)
        return self._fonts[role]

    def up(self, s):
        return s.upper() if self.retro else s


# MUNIX's own stroke font (D-027) when the tokens name it; the host fonts above are the fallback stand-ins
OWN = None
if TOK.get("font", {}).get("source"):
    import strokefont  # noqa: E402
    OWN = strokefont.Font(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                       TOK["font"]["source"]))


class OwnFont:
    """a size and style of the stroke font, usable where the drafts take a Pillow font"""
    def __init__(self, size, style, bold):
        self.size, self.style, self.bold = size, style, bold
        s, self.base, self.h = OWN.metrics(size)
        self.desc = round(OWN.descent * s)

    def getbbox(self, text):
        return (0, 0, OWN.width(text, self.size, self.bold, self.style), self.base + self.desc)


_text, _textlength = ImageDraw.ImageDraw.text, ImageDraw.ImageDraw.textlength


def _own_text(self, xy, text, fill=None, font=None, **kw):
    if isinstance(font, OwnFont):
        OWN.draw(self._image, (int(round(xy[0])), int(round(xy[1]))), text, font.size, fill, font.style, font.bold)
        return None
    return _text(self, xy, text, fill=fill, font=font, **kw)


def _own_textlength(self, text, font=None, **kw):
    if isinstance(font, OwnFont):
        return OWN.width(text, font.size, font.bold, font.style)
    return _textlength(self, text, font=font, **kw)


ImageDraw.ImageDraw.text, ImageDraw.ImageDraw.textlength = _own_text, _own_textlength

THEMES = [Theme(k, v) for k, v in TOK["theme"].items()]

SPRITES = {
    "cursor": ["X.......", "XX......", "XXX.....", "XXXX....", "XXX.....", "XX......", "X.......", "........"],
    "folder": ["........", "XXX.....", "X..XXXXX", "X......X", "X......X", "X......X", "XXXXXXXX", "........"],
    "note":   ["....XXXX", "....X..X", "....X..X", "....X..X", ".XX.X.XX", "XXXXXXXX", "XXX..XX.", "........"],
    "play":   ["........", ".X......", ".XXX....", ".XXXXX..", ".XXX....", ".X......", "........", "........"],
    "pause":  ["........", ".XX.XX..", ".XX.XX..", ".XX.XX..", ".XX.XX..", ".XX.XX..", "........", "........"],
    "gear":   ["...XX...", ".X.XX.X.", "..XXXX..", "XXX..XXX", "XXX..XXX", "..XXXX..", ".X.XX.X.", "...XX..."],
    "lib":    ["........", "X.X.XX..", "X.X.XX..", "X.X.XX.X", "X.X.XX.X", "X.X.XX.X", "XXXXXXXX", "........"],
}


def sprite(img, name, x, y, col):
    p = img.load()
    iw, ih = img.size
    for j, row in enumerate(SPRITES[name]):
        for i, ch in enumerate(row):
            if ch == "X" and 0 <= x + i < iw and 0 <= y + j < ih:
                p[x + i, y + j] = col


def icon(img, d, t, kind, x, y, col):
    """an icon in a list.icon box at (x, y): drawn (modern) or an 8 x 8 sprite centred (retro)"""
    if t.retro:
        sprite(img, kind, x + (LST["icon"] - 8) // 2, y + (LST["icon"] - 8) // 2, col)
        return
    if kind == "folder":
        d.polygon([(x, y + 2), (x + 4, y + 2), (x + 6, y + 4), (x + 12, y + 4), (x + 12, y + 11), (x, y + 11)], fill=col)
    elif kind == "note":
        d.ellipse([x + 1, y + 7, x + 6, y + 11], fill=col)
        d.rectangle([x + 5, y, x + 6, y + 9], fill=col)
        d.polygon([(x + 6, y), (x + 11, y + 2), (x + 11, y + 4), (x + 6, y + 2)], fill=col)
    elif kind == "play":
        d.polygon([(x + 2, y + 1), (x + 11, y + 6), (x + 2, y + 11)], fill=col)
    elif kind == "pause":
        d.rectangle([x + 2, y + 1, x + 4, y + 11], fill=col)
        d.rectangle([x + 8, y + 1, x + 10, y + 11], fill=col)
    elif kind == "gear":
        d.ellipse([x, y, x + 12, y + 12], outline=col, width=2)
        d.ellipse([x + 4, y + 4, x + 8, y + 8], fill=col)
    elif kind == "lib":
        for i, h in enumerate((11, 9, 11)):
            d.rectangle([x + 1 + i * 4, y + 12 - h, x + 3 + i * 4, y + 12], fill=col)


def text_h(t, role):
    return t.f(role).getbbox("Ag")[3]


def vtext(d, t, x, y, h, s, role, col):
    """text of a role, vertically centred in a band of height h at y"""
    d.text((x, y + (h - text_h(t, role)) // 2), s, font=t.f(role), fill=col)


def fit(d, t, s, role, w):
    f = t.f(role)
    if d.textlength(s, font=f) <= w:
        return s
    while s and d.textlength(s + "\u2026", font=f) > w:
        s = s[:-1]
    return s.rstrip() + "\u2026"


def mask(img):
    p = img.load()
    for y in range(H):
        for x in range(inset(y)):
            p[x, y] = (90, 90, 96)
            p[W - 1 - x, y] = (90, 90, 96)


# ---- components ----
def status_bar(img, d, t, title, playing=True):
    h = BARS["status_h"]
    d.rectangle([0, 0, W, h - 1], fill=t.c["surface"])
    if t.retro:
        d.line([0, h - 1, W, h - 1], fill=t.c["border_in"])
    l, r = content(SP["s"], h - SP["s"])
    l = max(l, span(SP["s"], h - SP["s"])[0] + SP["s"])
    r = min(r, span(SP["s"], h - SP["s"])[1] - SP["s"])
    # right: battery (20 x 10, 4 px tip area) and the percent (caption)
    bx = r - 20
    by = (h - 10) // 2
    d.rectangle([bx, by, bx + 17, by + 9], outline=t.c["text"])
    d.rectangle([bx + 18, by + 3, bx + 19, by + 6], fill=t.c["text"])
    if t.retro:
        for i in range(3):
            d.rectangle([bx + 2 + i * 5, by + 2, bx + 5 + i * 5, by + 7], fill=t.c["text"])
    else:
        d.rectangle([bx + 2, by + 2, bx + 12, by + 7], fill=t.c["text"])
    px = bx
    if BARS["status_percent"]:
        pct = "78%"
        pw = d.textlength(pct, font=t.f("caption"))
        px = bx - SP["s"] - pw
        vtext(d, t, px, 0, h, pct, "caption", t.c["text"] if t.retro else t.c["text_dim"])
    # left: the playback state
    icon(img, d, t, "play" if playing else "pause", l, (h - LST["icon"]) // 2,
         t.sprite.get("play", t.c["accent"]) if t.retro else t.c["accent"])
    # title: centred between the side elements
    room = 2 * min(W // 2 - (l + LST["icon"] + SP["l"]), (px - SP["l"]) - W // 2)
    s = fit(d, t, t.up(title), "title", room)
    tw = d.textlength(s, font=t.f("title"))
    vtext(d, t, (W - tw) / 2, 0, h, s, "title", t.c["text"])


def segments_col(t, i, n):
    if not t.segments:
        return t.c["accent"]
    k = 0 if i < n * 0.5 else (1 if i < n * 0.8 else 2)
    return t.segments[min(k, len(t.segments) - 1)]


def now_bar(img, d, t, frac=83 / 245):
    h, ph = BARS["now_h"], BARS["progress_h"]
    y = H - h
    d.rectangle([0, y, W, H], fill=t.c["surface"])
    if t.retro:
        d.line([0, y, W, y], fill=t.c["border_in"])
    band = h - ph
    l, r = content(y, y + band - 1)
    tm = "1:23" if t.now_time == "elapsed" else "1:23 / 4:05"
    tw = d.textlength(tm, font=t.f("caption"))
    vtext(d, t, r - tw, y, band, tm, "caption", t.c["text"] if t.retro else t.c["text_dim"])
    icon(img, d, t, "play", l, y + (band - LST["icon"]) // 2,
         t.sprite.get("play", t.c["accent"]) if t.retro else t.c["accent"])
    x = l + LST["icon"] + SP["m"]
    now = "Morning Light \u00b7 The Lanterns" if BARS["now_artist"] else "Morning Light"
    vtext(d, t, x, y, band, fit(d, t, t.up(now), "body", r - tw - SP["l"] - x), "body", t.c["text"])
    py = H - ph
    l, r = span(py, H - 1)
    if t.retro:
        n = (r - l) // (ph + 2)
        for i in range(n):
            xx = l + i * (ph + 2)
            d.rectangle([xx, py, xx + ph - 1, H - 1], fill=segments_col(t, i, n) if i < n * frac else t.c["divider"])
    else:
        d.rectangle([l, py + 1, r, py + 2], fill=t.c["divider"])
        d.rectangle([l, py + 1, l + int((r - l) * frac), py + 2], fill=t.c["accent"])


def window(d, t, box):
    """retro: a framed window (2 px outer border, 1 px gap, 1 px inner border); modern: nothing"""
    if not t.retro:
        return box
    x0, y0, x1, y1 = box
    d.rectangle(box, fill=t.c["window"], outline=t.c["border_out"], width=2)
    d.rectangle([x0 + 3, y0 + 3, x1 - 3, y1 - 3], outline=t.c["border_in"], width=1)
    return (x0 + 4, y0 + 4, x1 - 4, y1 - 4)


def list_view(img, d, t, items, sel, y0, rh, box=None, scroll=None):
    """items: (icon, label, value, enabled). box = (x0, y0, x1, y1) inner area of a window, or None for the panel"""
    y1 = y0 + len(items) * rh - 1
    if box:
        la, ra = box[0], box[2]
    else:
        la, ra = content(y0, y1)
    if scroll:
        ra -= LST["scrollbar_w"] + SP["s"]
    cursor_w = 8 + SP["s"] if t.retro else 0
    tx0 = la + (SP["s"] + cursor_w if t.retro else LST["pad"])
    for i, (kind, label, value, enabled) in enumerate(items):
        y = y0 + i * rh
        on = i == sel
        if on:
            if t.retro:
                d.rectangle([la + cursor_w, y + 1, ra - 1, y + rh - 2], fill=t.c["select"])
                sprite(img, "cursor", la + SP["xs"], y + (rh - 8) // 2, t.c["cursor"])
            else:
                l, r = span(y, y + rh - 1)
                x0 = max(l + SP["s"], la - SP["s"])
                d.rounded_rectangle([x0, y + 1, ra + (LST["scrollbar_w"] + SP["s"] if scroll else 0) - SP["xs"],
                                     y + rh - 2], radius=RAD["row"], fill=t.c["select"])
                d.rounded_rectangle([x0 + SP["xs"], y + SP["s"] + 1, x0 + SP["xs"] + 2, y + rh - SP["s"] - 2],
                                    radius=1, fill=t.c["accent"])
        col = t.c["text"] if enabled else t.c["text_dim"]
        tx = tx0
        if kind:
            ic = (t.sprite.get(kind, col) if enabled else t.c["text_dim"]) if t.retro else \
                 (t.c["accent"] if on else t.c["text_dim"])
            icon(img, d, t, kind, tx, y + (rh - LST["icon"]) // 2, ic)
            tx += LST["icon"] + LST["icon_gap"]
        vw = d.textlength(t.up(value), font=t.f("caption")) if value else 0
        role = "label" if (on and not t.retro) else "body"
        vtext(d, t, tx, y, rh, fit(d, t, t.up(label), role, ra - LST["pad"] - vw - LST["value_gap"] - tx), role, col)
        if value:
            vtext(d, t, ra - LST["pad"] - vw, y, rh, t.up(value), "caption",
                  t.c["text"] if (on or t.retro) else t.c["text_dim"])
        if not t.retro and i < len(items) - 1 and not on and i + 1 != sel:
            d.line([tx, y + rh - 1, ra - LST["pad"], y + rh - 1], fill=t.c["divider"])
    if scroll:
        top, frac = scroll
        x = ra + SP["s"]
        ext = len(items) * rh
        if t.retro:
            for yy in range(y0, y0 + ext, 3):
                d.point((x + 1, yy), fill=t.c["divider"])
            d.rectangle([x, y0 + int(ext * top), x + LST["scrollbar_w"] - 1, y0 + int(ext * (top + frac))],
                        fill=t.c["text"])
        else:
            d.rounded_rectangle([x, y0, x + LST["scrollbar_w"] - 1, y0 + ext], radius=1, fill=t.c["divider"])
            d.rounded_rectangle([x, y0 + int(ext * top), x + LST["scrollbar_w"] - 1, y0 + int(ext * (top + frac))],
                                radius=1, fill=t.c["text_dim"])


BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def cover_src(s):
    c = Image.new("RGB", (s, s))
    p = c.load()
    for j in range(s):
        for i in range(s):
            p[i, j] = (40 + 150 * i // s, 70 + 90 * j // s, 140 - 60 * (i + j) // (2 * s))
    dd = ImageDraw.Draw(c)
    dd.ellipse([s * 0.26, s * 0.26, s * 0.74, s * 0.74], outline=(250, 232, 200), width=max(2, s // 40))
    dd.ellipse([s * 0.44, s * 0.44, s * 0.56, s * 0.56], fill=(250, 232, 200))
    return c


def cover(img, d, t, x, y, s):
    c = cover_src(s)
    if t.retro:
        p, q = c.load(), t.palette
        amp = 255 / max(1, len(q) - 1) if len(q) <= 4 else 48
        for j in range(s):
            for i in range(s):
                o = (BAYER[j & 3][i & 3] / 16.0 - 0.5) * amp
                if len(q) <= 4:                  # tones by luminance
                    r, g, b = p[i, j]
                    v = (r * 3 + g * 6 + b) / 10 + o
                    p[i, j] = q[::-1][max(0, min(len(q) - 1, int(v / 256 * len(q))))]
                else:
                    r, g, b = (v + o for v in p[i, j])
                    p[i, j] = min(q, key=lambda k: (k[0] - r) ** 2 * 3 + (k[1] - g) ** 2 * 4 + (k[2] - b) ** 2 * 2)
        img.paste(c, (x, y))
        d.rectangle([x - 3, y - 3, x + s + 2, y + s + 2], outline=t.c["border_out"], width=2)
        d.rectangle([x - 1, y - 1, x + s, y + s], outline=t.c["border_in"], width=1)
    else:
        d.rounded_rectangle([x + 2, y + 3, x + s + 2, y + s + 3], radius=RAD["cover"], fill=t.c["shadow"])
        m = Image.new("L", (s, s), 0)
        ImageDraw.Draw(m).rounded_rectangle([0, 0, s - 1, s - 1], radius=RAD["cover"], fill=255)
        img.paste(c, (x, y), m)


def progress(img, d, t, y, frac, left, right):
    """Now playing progress at row y with its times below"""
    l, r = content(y - 4, y + 24)
    if t.retro:
        pitch = PRG["segment"]
        n = (r - l + 2) // pitch
        r = l + n * pitch - 2
        for i in range(n):
            xx = l + i * pitch
            d.rectangle([xx, y, xx + pitch - 3, y + PRG["h"] + 1], fill=segments_col(t, i, n) if i < round(n * frac)
                        else t.c["bg"], outline=t.c["divider"] if i >= round(n * frac) else None)
    else:
        x = l + int((r - l) * frac)
        d.rounded_rectangle([l, y, r, y + PRG["h"] - 1], radius=RAD["track"], fill=t.c["divider"])
        d.rounded_rectangle([l, y, x, y + PRG["h"] - 1], radius=RAD["track"], fill=t.c["accent"])
        hh = PRG["handle"]
        d.ellipse([x - hh // 2, y + PRG["h"] // 2 - hh // 2, x + hh // 2, y + PRG["h"] // 2 + hh // 2], fill=t.c["text"])
    ty = y + PRG["h"] + SP["m"]
    col = t.c["text"] if t.retro else t.c["text_dim"]
    d.text((l, ty), left, font=t.f("caption"), fill=col)
    tw = d.textlength(right, font=t.f("caption"))
    d.text((r - tw, ty), right, font=t.f("caption"), fill=col)
    return ty + text_h(t, "caption")


def info_line(d, t, y):
    l, r = content(y, y + 14)
    col = t.c["text"] if t.retro else t.c["text_dim"]
    left = t.up("FLAC \u00b7 44.1 kHz \u00b7 16 bit") if not t.retro else "FLAC 44.1K/16"
    right = "EQ \u00b7 \u221240 dB" if not t.retro else "EQ  VOL 40"
    d.text((l, y), left, font=t.f("caption"), fill=col)
    tw = d.textlength(right, font=t.f("caption"))
    d.text((r - tw, y), right, font=t.f("caption"), fill=col)


def eq_sprite(d, t, x, y):
    cols = t.eq or [t.c["accent"]]
    for i, h in enumerate((5, 9, 3, 7)):
        d.rectangle([x + i * 3, y + 9 - h, x + i * 3 + 1, y + 9], fill=cols[i % len(cols)])


def transport(img, d, t, y):
    l, r = content(y, y + LST["icon"])
    icon(img, d, t, "pause", W // 2 - LST["icon"] // 2, y, t.c["text"])


# ---- screens (template: status bar, content, now bar) ----
def new(t):
    img = Image.new("RGB", (W, H), t.c["bg"])
    return img, ImageDraw.Draw(img)


def content_area():
    return BARS["status_h"] + SP["s"], H - BARS["now_h"] - SP["s"]


def scr_menu(t, rh):
    img, d = new(t)
    status_bar(img, d, t, "MUNIX")
    items = [("play", "Now playing", "", True), ("folder", "Folders", "", True),
             ("lib", "Library", "soon", False), ("gear", "Settings", "", True)]
    top, bot = content_area()
    big = LST["row_h"][2]
    if t.retro:
        word = "MUNIX"
        f = t.f("hero")
        x = (W - d.textlength(word, font=f)) / 2
        for k, ch in enumerate(word):
            d.text((x + 2, top + SP["s"] + 2), ch, font=f, fill=t.c["shadow"])
            d.text((x, top + SP["s"]), ch, font=f, fill=t.word[k % len(t.word)])
            x += d.textlength(ch, font=f)
        wh = 4 * big + 8 + 2 * SP["s"]
        wy = bot - wh - SP["s"]
        inner = window(d, t, (48, wy, W - 49, wy + wh - 1))
        list_view(img, d, t, items, 0, inner[1] + SP["s"], big, box=inner)
    else:
        y0 = top + (bot - top - 4 * big) // 2                 # centred in the content area
        list_view(img, d, t, items, 0, y0, big)
    now_bar(img, d, t)
    return img


def scr_list(t, rh, title, items, sel, scroll=None):
    img, d = new(t)
    status_bar(img, d, t, title)
    top, bot = content_area()
    if t.retro:
        l, r = content(top, bot)
        n = (bot - top - 8 - 2 * SP["s"]) // rh
        inner = window(d, t, (l, top, r, top + n * rh + 8 + 2 * SP["s"] - 1))
        list_view(img, d, t, items[:n], sel, inner[1] + SP["s"], rh, box=inner, scroll=scroll)
    else:
        n = (bot - top) // rh
        list_view(img, d, t, items[:n], sel, top, rh, scroll=scroll)
    now_bar(img, d, t)
    return img


FOLDER = [("folder", "Field Recordings", "", True), ("folder", "Live 2019", "", True),
          ("note", "01 Morning Light", "4:05", True), ("note", "02 Harbour at Dusk", "6:12", True),
          ("note", "03 Paper Boats", "3:48", True), ("note", "04 Long Weekend", "5:31", True),
          ("note", "05 The Quiet Field", "7:02", True), ("note", "06 Salt and Glass", "4:44", True),
          ("note", "07 Night Ferry", "5:09", True)]


def settings_items(t):
    theme = {"dark": "Dark", "light": "Light", "retro": "Retro", "retro_lcd": "Retro LCD"}[t.name]
    return [(None, "Theme", theme, True), (None, "Wheel", "Volume only", True), (None, "Screen off", "30 s", True),
            (None, "Backlight", "60 %", True), (None, "Row size", "Normal", True), (None, "EQ", "Off", True),
            (None, "Keys", "Default", True), (None, "About", "", True)]


def scr_np(t, layout):
    img, d = new(t)
    status_bar(img, d, t, "Now playing")
    top = BARS["status_h"] + SP["l"]
    if layout == "a":
        s = COV["a"]
        l, r = content(top, top + s)
        cover(img, d, t, l + (SP["xs"] if t.retro else 0), top, s)
        x = l + s + SP["xl"]
        rr = r
        y = top - 2
        for line in ("Morning", "Light"):                  # heading: up to two lines
            d.text((x, y), fit(d, t, t.up(line), "heading", rr - x), font=t.f("heading"), fill=t.c["text"])
            y += text_h(t, "heading") + SP["xs"]
        y += SP["m"]
        for s2, role, col in (("The Lanterns", "body", "text"), ("Harbour Songs", "body", "text_dim"),
                              ("2021 \u00b7 1 / 12", "caption", "text_dim")):
            d.text((x, y), fit(d, t, t.up(s2), role, rr - x), font=t.f(role), fill=t.c[col])
            y += text_h(t, role) + SP["s"]
        eq_sprite(d, t, x, top + s - 10)
        y = top + s + SP["xl"]
    else:
        s = COV["b"]
        cover(img, d, t, (W - s) // 2, top - SP["s"], s)
        y = top - SP["s"] + s + SP["l"]
        for s2, role, col in (("Morning Light", "heading", "text"), ("The Lanterns \u00b7 Harbour Songs", "body", "text_dim")):
            l, r = content(y, y + 16)
            s2 = fit(d, t, t.up(s2), role, r - l)
            tw = d.textlength(s2, font=t.f(role))
            d.text(((W - tw) / 2, y), s2, font=t.f(role), fill=t.c[col])
            y += text_h(t, role) + SP["s"]
        y += SP["s"]
    y = progress(img, d, t, y, 83 / 245, "1:23", "\u22122:42" if not t.retro else "-2:42") + SP["m"]
    info_line(d, t, y)
    return img


SCREENS = [("main menu", lambda t: scr_menu(t, LST["row_h"][1])),
           ("folders", lambda t: scr_list(t, LST["row_h"][1], "Ambient", FOLDER, 2, scroll=(0.0, 0.5))),
           ("now playing a", lambda t: scr_np(t, "a")), ("now playing b", lambda t: scr_np(t, "b")),
           ("settings", lambda t: scr_list(t, LST["row_h"][1], "Settings", settings_items(t), 0))]


# ---- component sheet: one column per theme ----
def components(t):
    SHAPELESS[0] = True
    try:
        return _components(t)
    finally:
        SHAPELESS[0] = False


def _components(t):
    h = 300
    img = Image.new("RGB", (W, h), t.c["bg"])
    d = ImageDraw.Draw(img)
    y = 6
    for role in ("hero", "heading", "title", "label", "body", "caption"):
        f = t.f(role)
        s = f"{role} {TY[role][t.font]}"
        d.text((12, y), t.up(s), font=f, fill=t.c["text"] if role != "caption" else t.c["text_dim"])
        y += f.getbbox("Ag")[3] + 4
    y += 4
    for i, c in enumerate(("bg", "surface", "select", "text", "text_dim", "accent", "divider")):
        d.rectangle([12 + i * 38, y, 12 + i * 38 + 32, y + 14], fill=t.c[c], outline=(128, 128, 128))
    y += 22
    items = [("note", "Normal row", "4:05", True), ("note", "Selected row", "6:12", True),
             ("note", "Disabled row", "", False)]
    if t.retro:
        inner = window(d, t, (12, y, W - 13, y + 3 * LST["row_h"][1] + 8 + 2 * SP["s"] - 1))
        list_view(img, d, t, items, 1, inner[1] + SP["s"], LST["row_h"][1], box=inner)
        y += 3 * LST["row_h"][1] + 8 + 2 * SP["s"] + SP["m"]
    else:
        list_view(img, d, t, items, 1, y, LST["row_h"][1])
        y += 3 * LST["row_h"][1] + SP["m"]
    progress(img, d, t, y + 4, 0.4, "1:23", "4:05")
    y += 34
    x = 12
    for k in ("folder", "note", "play", "pause", "gear", "lib"):
        icon(img, d, t, k, x, y, t.sprite.get(k, t.c["text"]) if t.retro else t.c["text"])
        x += 22
    eq_sprite(d, t, x + 4, y + 2)
    return img


os.makedirs(OUT, exist_ok=True)
S = 2
lab = ImageFont.truetype("/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", 15)
sheet = Image.new("RGB", (len(SCREENS) * (W * S + 20) + 20, len(THEMES) * (H * S + 44) + 20), (90, 90, 96))
sd = ImageDraw.Draw(sheet)
for r, t in enumerate(THEMES):
    for c, (label, fn) in enumerate(SCREENS):
        img = fn(t)
        mask(img)
        img.save(os.path.join(OUT, f"v3_{t.name}_{c + 1}.png"))
        x, y = 20 + c * (W * S + 20), 20 + r * (H * S + 44)
        sd.text((x, y), f"{label}  ({t.name})", font=lab, fill=(255, 255, 255))
        sheet.paste(img.resize((W * S, H * S), Image.NEAREST), (x, y + 22))
sheet.save(os.path.join(OUT, "sheet_v3.png"))
comp = Image.new("RGB", (len(THEMES) * (W * S + 20) + 20, 300 * S + 64), (90, 90, 96))
cd = ImageDraw.Draw(comp)
for i, t in enumerate(THEMES):
    x = 20 + i * (W * S + 20)
    cd.text((x, 16), f"components ({t.name})", font=lab, fill=(255, 255, 255))
    comp.paste(components(t).resize((W * S, 300 * S), Image.NEAREST), (x, 40))
comp.save(os.path.join(OUT, "components_v3.png"))
print("ok")
