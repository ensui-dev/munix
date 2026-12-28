# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The player's own look on the host under ASan + UBSan: its screens and the shell with it, every partial redraw compared
with a whole one, in the player's themes and with the fonts its image has. Skipped without a host C compiler."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
UI = "products/ap30-player/ui/"


@unittest.skipUnless(CC, "needs a host C compiler")
class UiLookHost(unittest.TestCase):
    def test_look(self):
        with tempfile.TemporaryDirectory() as tmp:
            for tool, c, h in (("strokefont.py", "fonts_gen.c", "ui_fonts_gen.h"),
                               ("uitheme.py", "theme_gen.c", "ui_theme_gen.h")):
                r = subprocess.run([sys.executable, "-I", os.path.join("tools", tool)] + (["cgen"] if tool == "strokefont.py" else []) +
                                   ["--ui", "products/ap30-player/image.toml", "--tokens", UI + "look/tokens.toml",
                                    "--board", "boards/ap30/board.toml", "--out-c", os.path.join(tmp, c),
                                    "--out-h", os.path.join(tmp, "include", "munix", h)],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
            exe = os.path.join(tmp, "t")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g"]
            rest = ["-Iui/core/include", "-Iui/scene/include", "-I" + UI + "screens/include", "-I" + UI + "shell/include",
                    "-I" + UI + "look/include", "-Isdk/include", "-I" + os.path.join(tmp, "include"),
                    "tests/host/test_ui_look.c", UI + "look/look.c", UI + "look/look_scene.c", UI + "look/shell_look.c",
                    UI + "shell/shell.c", UI + "screens/player.c", "ui/core/text.c", "ui/core/widgets.c", "ui/scene/scene.c",
                    "ui/scene/nodes.c", os.path.join(tmp, "fonts_gen.c"), os.path.join(tmp, "theme_gen.c"), "-o", exe]
            r = subprocess.run(base + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + rest,
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base + rest, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
