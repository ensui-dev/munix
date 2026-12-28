# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Settings > Theme with theme files on the host under ASan + UBSan (tests/host/test_ui_themes.c): every theme from the
list, on every screen, the scene's partial frames against whole ones. The files are made here from
tests/host/theme_parts.toml's values; UI_THEMES=DIR adds the .mthm files of a directory (made for the AP30 board),
UI_SHOTS=DIR keeps each theme's screens as PPM. Skipped without a host C compiler."""
import glob
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_ui_themefile_host import CC, ROOT, source, themefile  # noqa: E402


@unittest.skipUnless(CC, "needs a host C compiler")
class UiThemesHost(unittest.TestCase):
    def test_themes(self):
        with tempfile.TemporaryDirectory() as tmp:
            gen = os.path.join(tmp, "gen")
            for tool, c, h in (("strokefont.py", "fonts_gen.c", "ui_fonts_gen.h"),
                               ("uitheme.py", "theme_gen.c", "ui_theme_gen.h")):
                r = subprocess.run([sys.executable, "-I", os.path.join("tools", tool)] +
                                   (["cgen"] if tool == "strokefont.py" else []) +
                                   ["--tokens", "ui/theme/tokens.toml", "--board", "boards/ap30/board.toml",
                                    "--out-c", os.path.join(gen, c), "--out-h", os.path.join(gen, "include", "munix", h)],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
            files = []
            full = source(tmp)
            plain = {"theme": {**full["theme"], "name": "Plain", "base": "light"}}
            for k in ("on_surface", "on_select", "nowbar", "on_nowbar", "panel", "band_cut", "progress"):
                plain["theme"].pop(k, None)      # a file that brings colours only: no parts, no marks
            for name, src in (("amber", full), ("plain", plain)):
                files.append(os.path.join(tmp, name + ".mthm"))
                with open(files[-1], "wb") as f:
                    f.write(themefile.pack(src, 1, tmp))
            if os.environ.get("UI_THEMES"):
                files += sorted(glob.glob(os.path.join(os.environ["UI_THEMES"], "*.mthm")))
            exe = os.path.join(tmp, "t")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iui/core/include",
                    "-Iproducts/ap30-player/ui/screens/include", "-Iui/scene/include", "-Iproducts/ap30-player/ui/scenes/include", "-Iproducts/ap30-player/ui/shell/include",
                    "-Isoc/rknanod/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_themes.c",
                    "ui/core/text.c", "ui/core/widgets.c", "ui/core/themefile.c", "products/ap30-player/ui/screens/screens.c", "products/ap30-player/ui/screens/player.c",
                    "ui/scene/scene.c", "ui/scene/nodes.c", "products/ap30-player/ui/scenes/scenes.c", "products/ap30-player/ui/shell/shell.c", "products/ap30-player/ui/shell/draw.c", "soc/rknanod/src/crc32.c",
                    os.path.join(gen, "fonts_gen.c"), os.path.join(gen, "theme_gen.c"), "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            shots = os.environ.get("UI_SHOTS")
            if shots:
                shots = os.path.join(shots, "themes")
                os.makedirs(shots, exist_ok=True)
            r = subprocess.run([exe, shots or "-"] + files, capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)
            if shots:
                print(r.stderr.strip(), file=sys.stderr)


if __name__ == "__main__":
    unittest.main()
