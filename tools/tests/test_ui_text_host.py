# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""ui/core text on the host under ASan + UBSan: the font tables generated for both frame-buffer orders
(tools/strokefont.py cgen), tests/host/test_ui_text.c drawing a scene on a row-major and a column-major canvas, and
every pixel compared with the Python reference (strokefont's rasteriser and the same blend). Skipped without a host C
compiler."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import strokefont  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
W, H = 296, 240
SPREAD = 0x07E0F81F
WEIGHT5 = [(a * 32 + 7) // 15 for a in range(16)]


def spread(c):
    return (c | c << 16) & SPREAD


def blend(bg, fg, a):
    if a == 0:
        return bg
    if a >= 15:
        return fg
    w = WEIGHT5[a]
    r = ((spread(fg) * w + spread(bg) * (32 - w)) >> 5) & SPREAD
    return (r | r >> 16) & 0xFFFF


def reference(font):
    scr = [[0x0841] * W for _ in range(H)]
    for y in range(96, 131):
        scr[y] = [0x31AD] * W
    cases = [((5, 10), "Morning Light \u00b7 4:05", "smooth", 13, False, 0xFFFF),
             ((-3, 40), "MUNIX\u2026 \u22122:42 \u2013", "smooth", 24, True, 0xFEE0),
             ((20, 100), "HARBOUR AT DUSK", "pixel", 14, True, 0xFEEC),
             ((24, 104), "overlap", "smooth", 17, True, 0x4E7B),
             ((250, 205), "Ag", "pixel", 32, True, 0xFFFF),
             ((100, 150), "caption 11 x", "smooth", 11, False, 0xC618),   # (the box: checked in test_ui_text.c)
             ((100, 170), "pixel 12b", "pixel", 12, True, 0xFFE0)]
    for (x, y), text, style, size, bold, col in cases:
        for ch in text:
            adv, g, base = font.glyph(ch if ch in strokefont.CHARS else "?", size, style, bold)
            for j in range(g.height):
                for i in range(g.width):
                    v = g[i, j]
                    X, Y = x + i - 1, y + j
                    if v and 0 <= X < W and 0 <= Y < H:
                        scr[Y][X] = blend(scr[Y][X], col, v // 17) if style == "smooth" else (col if v >= 128 else scr[Y][X])
            x += adv
    return ["".join(f"{p:04x}" for p in row) for row in scr]


@unittest.skipUnless(CC, "needs a host C compiler")
class UiTextHost(unittest.TestCase):
    def test_text(self):
        font = strokefont.Font(os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"))
        expected = reference(font)
        tokens = os.path.join(ROOT, "ui", "theme", "tokens.toml")
        for order in ("rows", "columns-rtl"):
            with tempfile.TemporaryDirectory() as tmp:
                board = os.path.join(tmp, "board.toml")
                with open(board, "w") as f:
                    f.write(f'[board]\ndisplay = {{ w = {W}, h = {H}, fb = "{order}" }}\n')
                gen = os.path.join(tmp, "gen")
                r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "strokefont.py"), "cgen",
                                    "--tokens", tokens, "--board", board, "--out-c", os.path.join(gen, "fonts_gen.c"),
                                    "--out-h", os.path.join(gen, "include", "munix", "ui_fonts_gen.h")],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                exe = os.path.join(tmp, "t")
                base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iui/core/include",
                        "-I" + os.path.join(gen, "include"), "tests/host/test_ui_text.c", "ui/core/text.c",
                        os.path.join(gen, "fonts_gen.c"), "-o", exe]
                r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                                   cwd=ROOT, capture_output=True, text=True)
                if r.returncode != 0:
                    r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertTrue(r.stderr.startswith("ok "), r.stderr)
                lines = r.stdout.splitlines()
                for name in ("rows", "columns"):
                    i = lines.index(name)
                    got = lines[i + 1:i + 1 + H]
                    bad = [y for y in range(H) if got[y] != expected[y]]
                    self.assertFalse(bad, f"{order} font order, {name} canvas: rows {bad[:5]} differ")


if __name__ == "__main__":
    unittest.main()
