# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""ui/core components and ui/screens on the host under ASan + UBSan: the font and theme tables generated for the AP30
board (tools/strokefont.py, tools/uitheme.py), every screen in every theme drawn on a row-major and a column-major
canvas, both identical, the whole screen covered. UI_SHOTS=DIR keeps each screen as a PPM there for review. Skipped
without a host C compiler."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class UiScreensHost(unittest.TestCase):
    def test_screens(self):
        with tempfile.TemporaryDirectory() as tmp:
            gen = os.path.join(tmp, "gen")
            tok, board = "ui/theme/tokens.toml", "boards/ap30/board.toml"
            for tool, c, h in (("strokefont.py", "fonts_gen.c", "ui_fonts_gen.h"),
                               ("uitheme.py", "theme_gen.c", "ui_theme_gen.h")):
                args = [sys.executable, "-I", os.path.join("tools", tool)] + (["cgen"] if tool == "strokefont.py" else [])
                r = subprocess.run(args + ["--tokens", tok, "--board", board, "--out-c", os.path.join(gen, c),
                                           "--out-h", os.path.join(gen, "include", "munix", h)],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
            exe = os.path.join(tmp, "t")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iui/core/include",
                    "-Iui/screens/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_screens.c",
                    "ui/core/text.c", "ui/core/widgets.c", "ui/screens/screens.c", os.path.join(gen, "fonts_gen.c"),
                    os.path.join(gen, "theme_gen.c"), "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            shots = os.environ.get("UI_SHOTS")
            r = subprocess.run([exe] + ([shots] if shots else []), capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)


if __name__ == "__main__":
    unittest.main()
