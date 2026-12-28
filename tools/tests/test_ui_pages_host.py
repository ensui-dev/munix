#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""ui/pages on the host under ASan + UBSan (tests/host/test_ui_pages.c). UI_SHOTS=DIR writes its pictures there."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class UiPagesHost(unittest.TestCase):
    def test_pages(self):
        self.run_pages(None)

    def test_pages_in_a_small_scene(self):
        self.run_pages("[ui]\nscene = { nodes = 24, arena = 1024 }\n")

    def run_pages(self, section):
        with tempfile.TemporaryDirectory() as tmp:
            gen = os.path.join(tmp, "gen")
            ui = []
            if section:
                ui = ["--ui", os.path.join(tmp, "image.toml")]
                with open(ui[1], "w") as f:
                    f.write(section)
            runs = [subprocess.Popen([sys.executable, "-I", os.path.join("tools", tool), *cmd, *ui, "--tokens", "ui/theme/tokens.toml",
                                      "--board", "boards/ap30/board.toml", "--out-c", os.path.join(gen, c),
                                      "--out-h", os.path.join(gen, "include", "munix", h)],
                                     cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
                    for tool, cmd, c, h in (("strokefont.py", ["cgen"], "fonts_gen.c", "ui_fonts_gen.h"),
                                            ("uitheme.py", [], "theme_gen.c", "ui_theme_gen.h"))]
            for r in runs:
                err = r.communicate()[1]
                self.assertEqual(r.returncode, 0, err)
            exe = os.path.join(tmp, "t")
            r = subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                                "-fno-sanitize-recover=all", *(["-DLEAN"] if section else []), "-Iui/core/include", "-Iui/scene/include", "-Iui/pages/include",
                                "-I" + os.path.join(gen, "include"), "tests/host/test_ui_pages.c", "ui/core/text.c",
                                "ui/core/widgets.c", "ui/scene/scene.c", "ui/scene/nodes.c", "ui/pages/pages.c",
                                os.path.join(gen, "fonts_gen.c"), os.path.join(gen, "theme_gen.c"), "-o", exe],
                               cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(r.stderr.startswith("ok ui pages"), r.stderr)


if __name__ == "__main__":
    unittest.main()
