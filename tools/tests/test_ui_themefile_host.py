# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Theme files (UI backlog S-1): tools/themefile.py's output read by ui/core/themefile.c on the host under ASan +
UBSan, in both frame-buffer orders. The file made from tests/host/theme_parts.toml gives the very theme that
tools/uitheme.py generates from the same values; each mark drawn from the file equals its picture; damaged, cut and
hostile files are refused or draw within their bytes. Skipped without a host C compiler."""
import os
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import themefile  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
WEIGHT5 = [(a * 32 + 7) // 15 for a in range(16)]
SIZES = {"list": (16, 16), "quiet": (45, 32), "big": (32, 32), "boot_number": (110, 40), "charge_number": (24, 17)}


def picture(name, w, h):
    """a neutral test mark: a ring with soft edges, off centre, an empty margin, a gap (a blank line inside the ink)"""
    px, cx, cy, r = [], w * 0.55, h * 0.5, h * 0.42
    for y in range(h):
        for x in range(w):
            d = abs(((x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2) ** 0.5 - r * 0.7)
            v = max(0.0, min(1.0, h * 0.13 - d + 0.5))
            px.append(0 if x in (w // 2, 0) or y == h // 2 else round(v * 255))
    return px


def white_on_black(v):
    """4-bit coverage v as ui_blend565 mixes white over black"""
    if v == 0 or v == 15:
        return 0xFFFF if v else 0
    r = (0x07E0F81F * WEIGHT5[v] >> 5) & 0x07E0F81F
    return (r | r >> 16) & 0xFFFF


def source(tmp, **more):
    """a theme source with theme_parts.toml's values; its marks as PGM files in tmp"""
    with open(os.path.join(ROOT, "tests/host/theme_parts.toml"), "rb") as f:
        t = dict(tomllib.load(f)["theme"]["dark"])
    del t["style"], t["font"], t["id"]          # (a file has no number: the settings keep its name)
    marks = {}
    for k, (w, h) in SIZES.items():
        with open(os.path.join(tmp, k + ".pgm"), "wb") as f:
            f.write(b"P5\n# a comment\n%d %d\n255\n" % (w, h) + bytes(picture(k, w, h)))
        marks[k] = k + ".pgm"
    return {"theme": {"name": "Amber", "base": "dark", **t, **more}, "marks": marks}


class ThemeFileTool(unittest.TestCase):
    def test_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            good = source(tmp)
            self.assertEqual(themefile.pack(good, 1, tmp)[:4], b"MXTH")
            for bad in ({"name": ""}, {"name": "a name too long!"}, {"name": "caf\u00e9"}, {"name": " x"},
                        {"base": "retro"}, {"bg": "red"}, {"bg": "#12345"}, {"progress": "wavy"}, {"band_cut": 1},
                        {"colour": "#000000"}, {"on_nowbar": "white"}):
                with self.subTest(bad=bad), self.assertRaises(SystemExit):
                    themefile.pack({**good, "theme": {**good["theme"], **bad}}, 1, tmp)
            less = dict(good["theme"])
            del less["accent"]
            with self.assertRaises(SystemExit):
                themefile.pack({"theme": less}, 1, tmp)
            with self.assertRaises(SystemExit):
                themefile.pack({**good, "extra": {}}, 1, tmp)
            for data in (b"P6\n1 1\n255\n\0\0\0", b"P5\n4 4\n255\n\0", b"P5\n300 4\n255\n" + bytes(1200),
                         b"P5\n2 2\n255\n" + bytes(4), b"P2\n1 1\n15\n16\n", b"P5\n4"):
                with open(os.path.join(tmp, "list.pgm"), "wb") as f:
                    f.write(data)
                with self.subTest(data=data[:12]), self.assertRaises(SystemExit):
                    themefile.pack(good, 1, tmp)

    def test_nowbar_ink(self):
        """the now bar's own ink: the status bar's unless the theme names one"""
        with tempfile.TemporaryDirectory() as tmp:
            at = 56 + 2 * themefile.COLS.index("on_nowbar")
            t = source(tmp)["theme"]
            t.pop("on_nowbar", None)
            surface = 56 + 2 * themefile.COLS.index("on_surface")
            b = themefile.pack({"theme": t}, 1)
            self.assertEqual(b[at:at + 2], b[surface:surface + 2])
            b = themefile.pack({"theme": {**t, "on_nowbar": "#ffffff"}}, 1)
            self.assertEqual(b[at:at + 2], b"\xff\xff")
            del t["nowbar"]
            with self.assertRaises(SystemExit):
                themefile.pack({"theme": {**t, "on_nowbar": "#ffffff"}}, 1)

    def test_no_marks(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = source(tmp)
            self.assertEqual(len(themefile.pack({"theme": s["theme"]}, 0)), themefile.HEAD)


@unittest.skipUnless(CC, "needs a host C compiler")
class UiThemeFileHost(unittest.TestCase):
    def test_columns(self):
        self.run_order("columns-rtl", 1)

    def test_rows(self):
        self.run_order("rows", 0)

    def run_order(self, order, columns):
        with tempfile.TemporaryDirectory() as tmp:
            board, tok, gen = (os.path.join(tmp, n) for n in ("board.toml", "tokens.toml", "gen"))
            with open(board, "w") as f:
                f.write(f'[board]\ndisplay = {{ w = 296, h = 240, fb = "{order}" }}\n')
            with open(os.path.join(ROOT, "ui/theme/tokens.toml")) as f, \
                    open(os.path.join(ROOT, "tests/host/theme_parts.toml")) as g, open(tok, "w") as out:
                out.write(f.read() + "\n" + g.read().replace("[theme.dark]\nid = 0\n", "[theme.parts]\nid = 4\n"))
            for tool, c, h in (("strokefont.py", "fonts_gen.c", "ui_fonts_gen.h"),
                               ("uitheme.py", "theme_gen.c", "ui_theme_gen.h")):
                r = subprocess.run([sys.executable, "-I", os.path.join("tools", tool)] +
                                   (["cgen"] if tool == "strokefont.py" else []) +
                                   ["--tokens", tok, "--board", board, "--out-c", os.path.join(gen, c),
                                    "--out-h", os.path.join(gen, "include", "munix", h)],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
            path = os.path.join(tmp, "amber.mthm")
            with open(path, "wb") as f:
                f.write(themefile.pack(source(tmp), columns, tmp))
            exe = os.path.join(tmp, "t")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iui/core/include",
                    "-Isoc/rknanod/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_themefile.c",
                    "ui/core/themefile.c", "ui/core/text.c", "soc/rknanod/src/crc32.c",
                    os.path.join(gen, "fonts_gen.c"), os.path.join(gen, "theme_gen.c"), "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            for what in ("theme", "draw", "fuzz"):
                r = subprocess.run([exe, what, path, str(columns)], capture_output=True, text=True, timeout=300)
                self.assertEqual(r.returncode, 0, f"{what}: {r.stderr}")
                self.assertTrue(r.stderr.startswith("ok "), r.stderr)
                if what == "draw":
                    self.check_marks(r.stdout.splitlines())

    def check_marks(self, lines):
        self.assertEqual(len(lines), 60 * len(SIZES))
        for m, (name, (w, h)) in enumerate(SIZES.items()):
            px = picture(name, w, h)
            for y in range(60):
                want = "".join(f"{white_on_black((px[(y - 10) * w + x - 10] + 8) // 17):04x}"
                               if 10 <= y < 10 + h and 10 <= x < 10 + w else "0000" for x in range(140))
                self.assertEqual(lines[m * 60 + y], want, f"{name}, row {y - 10}")


if __name__ == "__main__":
    unittest.main()
