# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""ui/scene against full redraws, on the host under ASan + UBSan (tests/host/test_ui_scene.c): the same events drawn
by the scene and by full redraws, identical after every step, nothing changed outside the scene's rectangles; prints
the pixels each sends per kind of step. UI_SCENE_REPORT=1 prints the
table. Skipped without a host C compiler."""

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
class UiSceneHost(unittest.TestCase):
    def test_scene(self):
        self.run_scene(parts=False)

    def test_scene_theme_parts(self):
        self.run_scene(parts=True)

    def run_scene(self, parts):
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
                    "-Iproducts/ap30-player/ui/screens/include", "-Iui/scene/include", "-Iproducts/ap30-player/ui/scenes/include", "-Iproducts/ap30-player/ui/shell/include", "-Iservices/settings/include",
                    "-Iservices/cfgstore/include", "-Isoc/rknanod/include", "-I" + os.path.join(gen, "include"), "tests/host/test_ui_scene.c",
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
            if os.environ.get("UI_SCENE_REPORT"):
                print("\n" + r.stdout)
            frames = [ln for ln in r.stdout.splitlines() if ln.startswith("frames ")]
            # the same UI built as an app (services.md § 3): ui/core, the screens, the scene and the shell with
            # MUNIX_APP, the generated tables compiled apart (the base's copy) and reached only through ui_shared
            gen_objs = []
            for c in ("fonts_gen.c", "theme_gen.c"):
                o = os.path.join(tmp, c + ".o")
                r = subprocess.run([CC, "-std=c11", "-O1", "-c", "-Iui/core/include", "-I" + os.path.join(gen, "include"),
                                    os.path.join(gen, c), "-o", o], cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                gen_objs.append(o)
            app = [x for x in base if not x.endswith("_gen.c")]
            app[app.index("-o")] = "-DMUNIX_APP"
            app[app.index(exe)] = "-o"
            app += [exe + "_app"]
            app = app[:-2] + gen_objs + app[-2:]
            r = subprocess.run(app[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + app[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(app, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe + "_app"], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)
            self.assertEqual([ln for ln in r.stdout.splitlines() if ln.startswith("frames ")], frames)
            self.assertEqual(len(frames), 1)


if __name__ == "__main__":
    unittest.main()
