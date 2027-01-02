# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""A UI's own drawings: the font, the icons and the small pictures its tokens name ([font] source, [icons] source and
sprites; tools/datafile.py), from a project's folder or MUNIX's."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOKENS = os.path.join(ROOT, "ui", "theme", "tokens.toml")
BOARD = os.path.join(ROOT, "boards", "ap30", "board.toml")
SANS, ICONS, ART = "ui/fonts/munix-sans.strokes", "ui/fonts/munix-icons.strokes", "ui/theme/sprites.txt"


def text(*p):
    with open(os.path.join(*p), encoding="utf-8") as f:
        return f.read()


class ThemeFiles(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.dir = t.name
        self.tokens = text(TOKENS)

    def put(self, name, s):
        p = os.path.join(self.dir, name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8") as f:
            f.write(s)

    def make(self, font=None, icons=None, art=None):
        """both generators in the project's folder, with tokens that name these files: (text tables, themes), or what they say"""
        s = self.tokens
        if font is not None:
            s = s.replace(f'source = "{SANS}"', f'source = "{font}"' if font else "")
        if icons or art:
            s += "\n[icons]\n" + (f'source = "{icons}"\n' if icons else "") + (f'sprites = "{art}"\n' if art else "")
        self.put("look/tokens.toml", s)
        out = []
        for tool, name in ((["strokefont.py", "cgen"], "fonts"), (["uitheme.py"], "theme")):
            c, h = (os.path.join(self.dir, "out", f"{name}.{x}") for x in "ch")
            r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", tool[0]), *tool[1:], "--tokens", "look/tokens.toml",
                                "--board", BOARD, "--out-c", c, "--out-h", h], cwd=self.dir, capture_output=True, text=True)
            if r.returncode:
                self.assertNotIn("Traceback", r.stderr)
                return r.stderr
            out.append(text(c) + text(h))
        return tuple(out)

    def test_own_drawings(self):
        plain = self.make()
        self.assertEqual(self.make(font=""), plain)              # named or not: MUNIX's
        self.assertEqual(self.make(icons=ICONS, art=ART), plain)
        wide = re.sub(r"^(glyph \S+ )([\d.]+)", lambda m: m[1] + str(float(m[2]) + 3), text(ROOT, SANS), flags=re.M)
        self.put("look/wide.strokes", wide)
        fonts, theme = self.make(font="look/wide.strokes")
        self.assertNotEqual(fonts, plain[0])
        self.assertEqual(theme, plain[1])                        # the icons aren't letters
        self.put("look/icons.strokes", re.sub(r"^(weight regular )[\d.]+", r"\g<1>3.0", text(ROOT, ICONS), flags=re.M))
        fonts, theme = self.make(icons="look/icons.strokes")
        self.assertEqual(fonts, plain[0])
        self.assertNotEqual(theme, plain[1])
        both = theme
        turned = "\n".join(x.translate(str.maketrans(".X", "X.")) if re.fullmatch(r"[.X]{8}", x.strip()) else x
                           for x in text(ROOT, ART).split("\n"))
        self.put("look/art.txt", turned)
        fonts, theme = self.make(art="look/art.txt")
        self.assertEqual(fonts, plain[0])
        self.assertNotIn(theme, (plain[1], both))

    def test_what_is_missing_is_said(self):
        said = self.make(font="look/none.strokes")
        self.assertIn("[font] source: look/none.strokes: neither in", said)
        self.assertIn(ROOT, said)                                # both places
        self.assertIn(self.dir, said)
        self.put("look/few.strokes", text(ROOT, ICONS).replace("glyph P ", "glyph Q "))
        self.assertIn("look/few.strokes: no icon P", self.make(icons="look/few.strokes"))
        self.put("look/few.txt", text(ROOT, ART).replace("sprite C", "sprite D"))
        self.assertIn("look/few.txt: no icon C", self.make(art="look/few.txt"))
        self.put("look/mute.strokes", text(ROOT, SANS).replace("glyph ? ", "glyph U+2603 "))
        self.assertIn("no '?'", self.make(font="look/mute.strokes"))

    def test_the_build_sees_a_change(self):
        """tools/gen.py makes every drawing the tokens name an input"""
        r = subprocess.run([sys.executable, "-I", "tools/gen.py", "products/ap30-player/image.toml", "--out", os.path.join(self.dir, "gen")],
                           cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        rules = [x for x in text(self.dir, "gen", "sources.mk").split("\n") if "&:" in x]
        for out, names in (("fonts_gen.c", (SANS, SANS.replace("strokes", "pixfix"))), ("theme_gen.c", (ICONS, ART, SANS)),
                           ("large.mfnt", (SANS, SANS.replace("strokes", "marks")))):
            rule = next(x for x in rules if out in x)
            for n in names:
                self.assertIn(n, rule)


if __name__ == "__main__":
    unittest.main()
