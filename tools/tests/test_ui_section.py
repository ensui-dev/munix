#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""A product's [ui] section: what the generators make of it, their messages, and ui/core and the shell on the host with
the lean tables and with the full ones."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
LEAN = """[ui]
name = "Stopwatch"
themes = ["dark"]
styles = ["smooth"]
large_text = false
chars = { hero = "0123456789:.", heading = "" }
"""


def generate(tmp, section, stored=False, tokens="ui/theme/tokens.toml"):
    """(the messages when a tool failed, else "", the fonts' C text)"""
    gen = os.path.join(tmp, "gen")
    ui = []
    if section is not None:
        path = os.path.join(tmp, "image.toml")
        with open(path, "w") as f:
            f.write('[product]\nname = "x"\n' + section)
        ui = ["--ui", path]
    runs = []
    for tool, c, h in (("strokefont.py", "fonts_gen.c", "ui_fonts_gen.h"), ("uitheme.py", "theme_gen.c", "ui_theme_gen.h")):
        args = [sys.executable, "-I", os.path.join("tools", tool)] + (["cgen"] if tool == "strokefont.py" else [])
        args += ["--stored"] if stored and tool == "strokefont.py" else []
        runs.append(subprocess.Popen(args + ui + ["--tokens", tokens, "--board", "boards/ap30/board.toml",
                                                  "--out-c", os.path.join(gen, c),
                                                  "--out-h", os.path.join(gen, "include/munix", h)],
                                     cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True))
    errs = [r.communicate()[1] for r in runs]
    if any(r.returncode for r in runs):
        return "".join(errs), ""
    with open(os.path.join(gen, "fonts_gen.c")) as f:
        return "", f.read()


class UiSection(unittest.TestCase):
    def test_errors(self):
        for section, words in (('themes = ["blue"]', "'blue'"), ('styles = ["round"]', "'round'"), ("themes = []", "at least one"),
                               ('themes = ["retro"]\nstyles = ["smooth"]', "needs 'pixel'"), ('chars = { big = "1" }', "'big'"),
                               ('scene = { nodes = 4 }', "8 to 128"),
                               ('scene = { arena = 1001 }', "multiple of 8"), ('scene = { rows = 9 }', "'rows'"),
                               ('name = "\\u6e2f"', "the font has no"), ('name = "A name that is much too long"', "wider")):
            with tempfile.TemporaryDirectory() as tmp:
                err, _ = generate(tmp, "[ui]\n" + section + "\n")
                self.assertIn(words, err, section)
                self.assertNotIn("Traceback", err)

    def test_the_first_theme_named_is_the_default(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(generate(tmp, '[ui]\nthemes = ["light", "dark"]\n')[0], "")
            with open(os.path.join(tmp, "gen", "theme_gen.c")) as f:
                c = f.read()
            self.assertLess(c.index("/* light */ .name"), c.index("/* dark */ .name"))

    def test_every_theme_has_a_number_of_its_own(self):
        with open(os.path.join(ROOT, "ui", "theme", "tokens.toml")) as f:
            good = f.read()
        for old, new, words in (("id = 1\n", "", "[theme.light] needs an id"), ("id = 1\n", "id = 256\n", "[theme.light] needs an id"),
                                ("id = 1\n", "id = true\n", "[theme.light] needs an id"),
                                ("id = 3\n", "id = 0\n", "[theme.retro_lcd] and [theme.dark] have the same id, 0")):
            with tempfile.TemporaryDirectory() as tmp:
                self.assertEqual(good.count(old), 1)
                path = os.path.join(tmp, "tokens.toml")
                with open(path, "w") as f:
                    f.write(good.replace(old, new))
                err, _ = generate(tmp, None, tokens=path)
                self.assertIn(words, err)
                self.assertNotIn("Traceback", err)

    def test_an_empty_section_changes_nothing(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            for stored in (False, True):
                self.assertEqual(generate(a, None, stored), generate(b, "[ui]\n", stored))

    def test_the_name_is_linked_where_the_size_is_stored(self):
        with tempfile.TemporaryDirectory() as tmp:
            err, c = generate(tmp, '[ui]\nname = "Quartz"\n', stored=True)
            self.assertEqual(err, "")
            self.assertIn("the lines of 'Quartz 0123456789%-.dBOf'", c)

    @unittest.skipUnless(CC, "needs a host C compiler")
    def test_on_the_host(self):
        for section in (LEAN, None):
            with tempfile.TemporaryDirectory() as tmp:
                err, _ = generate(tmp, section)
                self.assertEqual(err, "")
                gen, exe = os.path.join(tmp, "gen"), os.path.join(tmp, "t")
                r = subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all"] +
                                   (["-DLEAN"] if section else []) +
                                   ["-Iui/core/include", "-Iproducts/ap30-player/ui/screens/include", "-Iui/scene/include", "-Iproducts/ap30-player/ui/scenes/include",
                                    "-Iproducts/ap30-player/ui/shell/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_section.c",
                                    "ui/core/text.c", "ui/core/widgets.c", "products/ap30-player/ui/screens/screens.c", "products/ap30-player/ui/screens/player.c",
                                    "ui/scene/scene.c", "ui/scene/nodes.c", "products/ap30-player/ui/scenes/scenes.c", "products/ap30-player/ui/shell/shell.c", "products/ap30-player/ui/shell/draw.c",
                                    os.path.join(gen, "fonts_gen.c"), os.path.join(gen, "theme_gen.c"), "-o", exe],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
                self.assertEqual((r.returncode, r.stderr), (0, "ok ui section\n"))


if __name__ == "__main__":
    unittest.main()
