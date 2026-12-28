# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The Library screens (products/ap30-player/ui/ui_library.c with the player's ui/shell) on the host under ASan + UBSan, against a stand-in for the
library's service: browsing and the way back, letters, lists that change while open, the messages without lists; every
partial redraw compared with a full one. Skipped without a host C compiler."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def parts_tokens(tmp):
    """The tokens with tests/host/theme_parts.toml (every part a theme may bring) in place of the dark theme."""
    with open(os.path.join(ROOT, "ui/theme/tokens.toml")) as f:
        text = f.read()
    with open(os.path.join(ROOT, "tests/host/theme_parts.toml")) as f:
        part = f.read()
    a, b = text.index("\n[theme.dark]") + 1, text.index("\n[theme.light]") + 1
    path = os.path.join(tmp, "tokens_parts.toml")
    with open(path, "w") as f:
        f.write(text[:a] + part[part.index("\n[theme.dark]") + 1:].rstrip("\n") + "\n\n" + text[b:])
    return path


@unittest.skipUnless(CC, "needs a host C compiler")
class UiLibraryHost(unittest.TestCase):
    def test_shell(self):
        self.run_shell(parts=False)

    def test_shell_theme_parts(self):
        self.run_shell(parts=True)

    def run_shell(self, parts):
        with tempfile.TemporaryDirectory() as tmp:
            gen = os.path.join(tmp, "gen")
            tok, board = parts_tokens(tmp) if parts else "ui/theme/tokens.toml", "boards/ap30/board.toml"
            for tool, c, h in (("strokefont.py", "fonts_gen.c", "ui_fonts_gen.h"),
                               ("uitheme.py", "theme_gen.c", "ui_theme_gen.h")):
                args = [sys.executable, "-I", os.path.join("tools", tool)] + (["cgen"] if tool == "strokefont.py" else [])
                r = subprocess.run(args + ["--tokens", tok, "--board", board, "--out-c", os.path.join(gen, c),
                                           "--out-h", os.path.join(gen, "include", "munix", h)],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
            exe = os.path.join(tmp, "t")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iui/core/include",
                    "-Iproducts/ap30-player/ui/screens/include", "-Iui/scene/include", "-Iproducts/ap30-player/ui/scenes/include", "-Iproducts/ap30-player/ui/shell/include", "-Iservices/settings/include", "-Isdk/include", "-Iproducts/ap30-player/ui",
                    "-Iservices/cfgstore/include", "-Isoc/rknanod/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_library.c",
                    "ui/core/text.c", "ui/core/widgets.c", "products/ap30-player/ui/screens/screens.c", "products/ap30-player/ui/screens/player.c", "ui/scene/scene.c", "ui/scene/nodes.c", "products/ap30-player/ui/scenes/scenes.c", "products/ap30-player/ui/shell/shell.c", "products/ap30-player/ui/shell/draw.c", "services/settings/settings.c",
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
