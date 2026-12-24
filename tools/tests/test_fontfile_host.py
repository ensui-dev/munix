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


if __name__ == "__main__":
    unittest.main()
