# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""ui/shell on the host under ASan + UBSan: scripted navigation over a fake folder tree, the settings screen through
the settings service, and every partial redraw compared with a full redraw of the same state (identical pixels).
Skipped without a host C compiler."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class UiShellHost(unittest.TestCase):
    def test_shell(self):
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
                    "-Iui/screens/include", "-Iui/scene/include", "-Iui/scenes/include", "-Iui/shell/include", "-Iservices/settings/include",
                    "-Iservices/cfgstore/include", "-Isoc/rknanod/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_shell.c",
                    "ui/core/text.c", "ui/core/widgets.c", "ui/screens/screens.c", "ui/scene/scene.c", "ui/scenes/scenes.c", "ui/shell/shell.c", "services/settings/settings.c",
                    "services/cfgstore/cfgstore.c", "soc/rknanod/src/crc32.c", os.path.join(gen, "fonts_gen.c"),
                    os.path.join(gen, "theme_gen.c"), "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)


if __name__ == "__main__":
    unittest.main()
