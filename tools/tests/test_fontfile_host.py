# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""MUNIX font files (feature F-006): tools/fontfile.py builds a file from a synthetic Unifont source, and the base's
reader (services/res/fontfile.c, under ASan + UBSan) gives back for every code point the record the tool encoded
(header and lines byte for byte, in both frame-buffer orders), marks the ones the strike lacks, and reads a glyph
of a block already met from its cache."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import fontfile  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")

# a few Unifont-style glyphs: an 8-wide one, two 16-wide ones in two blocks, a blank one
HEX = {
    0x00E9: "0000000018240000" + "3C42427E40423C00",
    0x3042: "0000" * 2 + "0100" + "0FF8" + "0100" + "0FF0" + "1128" + "1124" + "2222" + "2222" + "2442" + "1844" +
            "0038" + "0000" * 3,
    0x4E00: "0000" * 7 + "FFFF" + "0000" * 8,
    0x3000: "0000" * 16,
}


@unittest.skipUnless(CC, "needs a host C compiler")
class FontFileHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_fontfile")
        subprocess.run([CC, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Iservices/res/include", "services/res/fontfile.c",
                        "tests/host/test_fontfile.c", "-o", cls.exe], cwd=ROOT, check=True)
        cls.hexpath = os.path.join(cls.tmp.name, "u.hex")
        with open(cls.hexpath, "w") as fh:
            for cp, bits in sorted(HEX.items()):
                fh.write(f"{cp:04X}:{bits}\n")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def build(self, order):
        board = os.path.join(self.tmp.name, f"board_{order}.toml")
        with open(board, "w") as fh:
            fh.write(f'[board]\ndisplay = {{ w = 296, h = 240, fb = "{order}" }}\n')
        out = os.path.join(self.tmp.name, f"f_{order}.mfnt")
        subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "fontfile.py"), "build", "--board", board,
                        "--out", out, "--unifont", self.hexpath], check=True, capture_output=True)
        return board, out

    def test_records_both_orders(self):
        for order in ("rows", "columns-rtl"):
            board, path = self.build(order)
            columns = fontfile.strokefont.board_fb_columns(board)
            recs, mb = fontfile.strike(fontfile.unifont_glyphs(self.hexpath), 1, columns, 14)
            cps = sorted(HEX) + [0x3043, 0x0041, 0x10000]
            r = subprocess.run([self.exe, path, "0"] + [f"{c:x}" for c in cps], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            lines = r.stdout.splitlines()
            self.assertTrue(lines[0].startswith("strike 0 size 16 bpp 1 style 1 ascent 14 descent 2 mask 16"),
                            lines[0])
            self.assertEqual(lines[1], "find pixel 14: 0, smooth 12: -1")
            got = {int(ln.split()[0], 16): ln.split() for ln in lines[2:] if not ln.startswith("reads")}
            for cp in cps:
                g = got[cp]
                if cp not in recs:
                    self.assertEqual(g[1], "1", f"U+{cp:04X} should be missing")
                    continue
                rec = recs[cp]
                adv, dx, top, w, h, _, ln = struct.unpack_from("<BbbBBBH", rec)
                self.assertEqual([int(x) for x in g[1:9]], [0, adv, dx, top, w, h, 1, mb], f"U+{cp:04X}")
                padded = (ln + 3) & ~3
                self.assertEqual(int(g[9]), padded)
                data = bytes.fromhex(g[10]) if len(g) > 10 else b""
                self.assertEqual(data[:ln], rec[8:8 + ln], f"U+{cp:04X} lines")
            reads, hits = [int(x) for x in lines[-1].split()[1::2]]
            self.assertGreater(hits, 0)                  # the table and block sectors met again come from the cache

    def test_not_a_font(self):
        bad = os.path.join(self.tmp.name, "bad.mfnt")
        with open(bad, "wb") as fh:
            fh.write(b"\0" * 1024)
        r = subprocess.run([self.exe, bad, "0", "3042"], capture_output=True, text=True)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("open -2", r.stdout)


    def glyph_at(self, d, strike, cp):
        """where the record of cp lies in the file d"""
        off = struct.unpack_from("<I", d, 8 + 4 * strike)[0]
        table = struct.unpack_from("<I", d, off + 8)[0]
        blk = struct.unpack_from("<I", d, table + 4 * (cp >> 8))[0]
        return blk + struct.unpack_from("<H", d, blk + 2 * (cp & 0xFF))[0]

    def test_lines_beyond_the_record(self):
        """a record that names more lines than it has isn't handed on: masks, and smooth lines of any length"""
        _, path = self.build("columns-rtl")
        good = open(path, "rb").read()
        at = self.glyph_at(good, 0, 0x3042)

        def run(d, strike, cp):
            bad = os.path.join(self.tmp.name, "lines.mfnt")
            with open(bad, "wb") as fh:
                fh.write(d)
            return subprocess.run([self.exe, bad, str(strike), f"{cp:x}"], capture_output=True, text=True).stdout

        self.assertNotIn("error", run(good, 0, 0x3042))
        for off, val in ((3, 255), (6, 2), (4, 17)):     # w; the length's low byte; h, a line of 16 bits
            d = bytearray(good)
            d[at + off] = val
            self.assertIn("glyph 3042 error -2", run(d, 0, 0x3042))
        d = bytearray(good)
        d[struct.unpack_from("<I", d, 8)[0] + 7] = 0     # one bit a pixel without a mask
        self.assertIn("open -2", run(d, 0, 0x3042))

        board = os.path.join(self.tmp.name, "board_columns-rtl.toml")
        out = os.path.join(self.tmp.name, "smooth.mfnt")
        subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "fontfile.py"), "build", "--board", board,
                        "--out", out, "--stroke", os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"),
                        "--tokens", os.path.join(ROOT, "ui", "theme", "tokens.toml")], check=True, capture_output=True)
        good = open(out, "rb").read()
        smooth = [k for k in range(good[7]) if good[struct.unpack_from("<I", good, 8 + 4 * k)[0] + 1] == 4]
        self.assertTrue(smooth)
        at = self.glyph_at(good, smooth[0], 0x41)
        self.assertNotIn("error", run(good, smooth[0], 0x41))
        for off, val in ((3, good[at + 3] + 1), (9, 255)):               # a line more; the first line's pixels
            d = bytearray(good)
            d[at + off] = val
            self.assertIn("glyph 41 error -2", run(d, smooth[0], 0x41))

    def test_complete_strikes(self):
        # D-039: the image's own font at the Large sizes it has no table for, as complete strikes
        board = os.path.join(self.tmp.name, "board_c.toml")
        with open(board, "w") as fh:
            fh.write('[board]\ndisplay = { w = 296, h = 240, fb = "columns-rtl" }\n')
        out = os.path.join(self.tmp.name, "large.mfnt")
        subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "fontfile.py"), "build", "--board", board,
                        "--out", out, "--stroke", os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"),
                        "--tokens", os.path.join(ROOT, "ui", "theme", "tokens.toml")], check=True, capture_output=True)
        for s in ("0", "1"):
            r = subprocess.run([self.exe, out, s, "41", "7e", "2026", "3042"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            lines = r.stdout.splitlines()
            strikes = [ln for ln in lines if ln.startswith("strike ")]
            self.assertEqual(len(strikes), 2)
            for ln in strikes:
                self.assertTrue(ln.endswith(" count 99 flags 1"), ln)    # the built-in set, complete
            got = {ln.split()[0]: ln.split()[1] for ln in lines if ln[:4] in ("0041", "007e", "2026", "3042")}
            self.assertEqual((got["0041"], got["007e"], got["2026"], got["3042"]), ("0", "0", "0", "1"))   # 3042: not in it

    def test_letters_with_marks(self):
        """a letter with a mark is its letter's own pixels and the mark's, nothing touching between them, and the letters
        stand on the same line"""
        f = fontfile.strokefont.Font(os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"))
        f.load_marks(os.path.join(ROOT, "ui", "fonts", "munix-sans.marks"))
        for size in (12, 14, 16):
            have = f.letters(size)
            for ch in "\xe0\xe1\xe2\xe3\xe4\xe5\xe6\xe7\xe8\xe9\xea\xeb\xec\xed\xee\xef\xf0\xf1\xf2\xf3\xf4\xf5\xf6\xf8\xf9\xfa\xfb\xfc\xfd\xfe\xff\xdf" \
                      "\u0142\u0159\u0165\u0171\u011f\u0131\u0219\u0123\u2019\u201c\u201d\u20ac":
                self.assertIn(ch, have)
                self.assertIn(ch.upper() if len(ch.upper()) == 1 else ch, [*have, *fontfile.strokefont.CHARS])
            for ch, made in have.items():
                if not made or made[0] in "ij":
                    continue
                adv, g, base = f.marked(made, size, True)
                a0, l, b0 = f.glyph(made[0], size, "pixel", True)
                ink = {(x, y - base) for y in range(g.height) for x in range(g.width) if g[x, y]}
                letter = {(x, y - b0) for y in range(l.height) for x in range(l.width) if l[x, y]}
                rows = f.marks[(made[1], size)][2]
                shift = [d for d in range(8) if {(x + d, y) for x, y in letter} <= ink]
                self.assertTrue(shift, (ch, size))
                self.assertEqual(len(ink), len(letter) + sum(r.count("X") for r in rows), (ch, size))
                self.assertGreaterEqual(adv, a0)
                self.assertLess(max(x for x, _ in ink), adv + 1)

    def test_font_service(self):
        """the font service for apps (services/appsrv/font) over the image's file and a volume's: without FNT_ALL
        the volume's alone, as before; with it one list, the image's first and marked complete, each glyph from its
        own file; a card gone leaves the image's"""
        board = os.path.join(self.tmp.name, "board_s.toml")
        with open(board, "w") as fh:
            fh.write('[board]\ndisplay = { w = 296, h = 240, fb = "columns-rtl" }\n')
        img = os.path.join(self.tmp.name, "img.mfnt")
        subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "fontfile.py"), "build", "--board", board,
                        "--out", img, "--stroke", os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"),
                        "--tokens", os.path.join(ROOT, "ui", "theme", "tokens.toml")], check=True, capture_output=True)
        _, vol = self.build("columns-rtl")
        exe = os.path.join(self.tmp.name, "test_fontapp")
        subprocess.run([CC, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-D_GNU_SOURCE", "-Iservices/appsrv/font/include", "-Iservices/appsrv/include",
                        "-Iservices/res/include", "-Isdk/include", "-Ikernel/include",
                        "services/appsrv/font/font_app.c", "services/res/fontfile.c", "tests/host/test_fontapp.c",
                        "-o", exe], cwd=ROOT, check=True)
        r = subprocess.run([exe, img, vol], capture_output=True, text=True, timeout=60)
        if r.stdout.startswith("SKIP"):
            self.skipTest(r.stdout.strip())
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn(" 0 failures", r.stdout)

if __name__ == "__main__":
    unittest.main()
