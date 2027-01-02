# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The UI app's glyph cache (ui/glyphs/glyph_cache.c, feature F-006) on the host under ASan + UBSan, in front of a
real MUNIX font file (tools/fontfile.py from a synthetic Unifont source and, when the downloaded fonts are present,
Noto Sans CJK JP (MUNIX_NOTO = its .otf); services/res/fontfile.c reads it): Japanese lines with more distinct characters than the cache
holds are drawn through the cache and through a fallback that reads every glyph anew, in a pixel and a smooth font,
in both frame-buffer orders; the pictures must be equal. A new font set (the change counter) empties the cache.
Then again with the image's own font file (D-039: complete strikes at the Large sizes, listed first as the font
service does for FNT_ALL): the card's characters still come from the card's strikes, and the Large-only fonts draw
from the complete strikes with their metrics."""
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
NOTO = os.environ.get("MUNIX_NOTO", "")                  # Noto Sans CJK JP .otf; unset: no smooth strike
KANA = [chr(c) for c in range(0x3041, 0x3097)] + [chr(c) for c in range(0x30A1, 0x30FB)]
KANJI = [chr(c) for c in range(0x4E00, 0x4E00 + 240)]


def synthetic_hex(path, chars):
    """a Unifont-style source: a different 16 x 16 pattern per character"""
    with open(path, "w") as fh:
        for ch in chars:
            cp = ord(ch)
            rows = [((cp * 2654435761 >> (k % 16)) ^ (k * 0x1F3)) & 0xFFFF for k in range(16)]
            fh.write(f"{cp:04X}:" + "".join(f"{r:04X}" for r in rows) + "\n")


@unittest.skipUnless(CC, "needs a host C compiler")
class GlyphCacheHost(unittest.TestCase):
    def test_cache_equals_reference(self):
        chars = KANA + KANJI
        rnd = random.Random(3)
        lines = ["".join(rnd.choice(chars) for _ in range(14)) for _ in range(120)]
        lines += ["Mixed ASCII " + "".join(rnd.choice(chars) for _ in range(6)) + " \xe9 end" for _ in range(10)]
        # letters the image's own font has where its tokens name the marks; and one it has not, from the card's file
        lines += ["D\xe9collet\xe9 S\xe3o \u0160kol\u0101 \xdf\xe6\xf8 don\u2019t \u0239 " + rnd.choice(chars) for _ in range(4)]
        # with stored: the sizes the tokens keep only in the image's file, then an image that links them
        def one(case):
            order, stored, marks = case
            with tempfile.TemporaryDirectory() as tmp:
                board = os.path.join(tmp, "board.toml")
                with open(board, "w") as f:
                    f.write(f'[board]\ndisplay = {{ w = 296, h = 40, fb = "{order}" }}\n')
                with open(os.path.join(ROOT, "ui", "theme", "tokens.toml")) as f:
                    text = f.read()
                tokens = os.path.join(tmp, "tokens.toml")
                with open(tokens, "w") as f:
                    f.write(text.replace("[font]\n", '[font]\nmarks = "ui/fonts/munix-sans.marks"\n', 1) if marks else text)
                gen = os.path.join(tmp, "gen")
                r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "strokefont.py"), "cgen", *stored,
                                    "--tokens", tokens, "--board", board,
                                    "--out-c", os.path.join(gen, "fonts_gen.c"),
                                    "--out-h", os.path.join(gen, "include", "munix", "ui_fonts_gen.h")],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                hexp = os.path.join(tmp, "u.hex")
                synthetic_hex(hexp, chars + ["\xe9", "\u0239"])
                keep = os.path.join(tmp, "chars.txt")
                with open(keep, "w", encoding="utf-8") as fh:
                    fh.write("".join(chars) + "\xe9\u0239")
                font = os.path.join(tmp, "f.mfnt")
                args = [sys.executable, "-I", os.path.join(ROOT, "tools", "fontfile.py"), "build", "--board", board,
                        "--out", font, "--unifont", hexp, "--chars", keep]
                if NOTO and os.path.exists(NOTO):
                    args += ["--noto", NOTO, "--sizes", "13"]
                r = subprocess.run(args, capture_output=True, text=True, timeout=600)
                self.assertEqual(r.returncode, 0, r.stderr)
                exe = os.path.join(tmp, "t")
                r = subprocess.run([CC, "-std=c11", "-D_DEFAULT_SOURCE", "-DGC_HOST", "-DGC_CHECK", "-Wall", "-Wextra", "-Werror",
                                    "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                    "-Iui/core/include", "-I" + os.path.join(gen, "include"), "-Iservices/res/include",
                                    "-Isdk/include", "-Iui/glyphs/include", "tests/host/test_glyph_cache.c",
                                    "ui/glyphs/glyph_cache.c", "ui/core/text.c", "services/res/fontfile.c",
                                    os.path.join(gen, "fonts_gen.c"), "-o", exe], cwd=ROOT, capture_output=True,
                                   text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                large = os.path.join(tmp, "large.mfnt")
                r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "fontfile.py"), "build",
                                    "--board", board, "--out", large, "--stroke",
                                    os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"), *stored, "--tokens",
                                    tokens], cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                for image in (None, large):            # the card's file alone, then with the image's in front
                    cmd = [exe, font, "1" if order == "columns-rtl" else "0"] + ([image] if image else [])
                    r = subprocess.run(cmd, input="\n".join(lines) + "\n", capture_output=True, text=True,
                                       timeout=300)
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr[-2000:])
                    out = r.stdout.splitlines()
                    stats = dict(kv.split(" ") for kv in
                                 [" ".join(x) for x in zip(out[-2].split()[0::2], out[-2].split()[1::2])])
                    self.assertEqual(stats["bad"], "0", r.stdout[-2000:])
                    self.assertIn("again 3 whole 1 early 0 gaps 250 500 1000", out)
                    self.assertIn("wrong lengths 1", out)
                    self.assertGreater(int(stats["evicted"]), 0, out[-2])   # more glyphs than the cache holds
                    self.assertGreater(int(stats["hits"]), 0, out[-2])
                    self.assertEqual(out[-1], "changed 1 refetched 1 unchanged 1")
                    if image:
                        self.assertIn("metrics bad 0", out, r.stdout[-2000:])
                        self.assertIn("letters own" if marks else "letters none", out, r.stdout[-2000:])
                        self.assertEqual("weights 1 linked requests 0" in out, bool(stored), r.stdout[-2000:])

        with ThreadPoolExecutor(3) as ex:             # (a build and two runs each: side by side)
            list(ex.map(one, (("rows", ["--stored"], 0), ("columns-rtl", ["--stored"], 0), ("columns-rtl", [], 1))))


if __name__ == "__main__":
    unittest.main()
