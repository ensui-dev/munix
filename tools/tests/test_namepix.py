#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The name on the start-up screen (products/ap30-player/ui/look/namepix.py): the table gives back the drawing."""
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LOOK = os.path.join(ROOT, "products", "ap30-player", "ui", "look")


def run(src, out):
    return subprocess.run([sys.executable, os.path.join(LOOK, "namepix.py"), src, "--out", out],
                          capture_output=True, text=True)


class NamePix(unittest.TestCase):
    def table(self, src):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "new", "name_px.h")
            r = run(src, out)
            self.assertEqual(r.returncode, 0, r.stderr)
            with open(out, encoding="utf-8") as fh:
                s = fh.read()
        num = {k: int(v) for k, v in re.findall(r"NAME_PX_(\w+) = (\d+)", s)}
        return num, [int(v) for v in re.findall(r"\d+", s[s.index("= {") + 3:s.index("};", s.index("= {"))])]

    def test_same_drawing(self):
        src = os.path.join(LOOK, "name.txt")
        with open(src, encoding="utf-8") as fh:
            want = [["." != c for c in x.strip()] for x in fh if x[0] not in "#a \n" or len(x) > 60 and x[0] != "#"]
        num, t = self.table(src)
        got, i = [], 0
        while t[i]:
            row = [False] * num["W"]
            for k in range(t[i + 1]):
                a, b = t[i + 2 + 2 * k:i + 4 + 2 * k]
                self.assertTrue(a < b <= num["W"])
                row[a:b] = [True] * (b - a)
            got += [row] * t[i]
            i += 2 + 2 * t[i + 1]
        self.assertEqual(i, len(t) - 1)
        self.assertEqual(len(got), num["ROWS"])
        self.assertEqual(got, want)

    def test_bad_drawings(self):
        for text in ("at 1\na\n", "at 1 2\n", "at 1 2\nab\na\n", "at 1 2\nA.\n", "at 1 2\n" + "a" * 256 + "\n"):
            with tempfile.TemporaryDirectory() as d:
                src = os.path.join(d, "n.txt")
                with open(src, "w", encoding="utf-8") as fh:
                    fh.write(text)
                self.assertNotEqual(run(src, os.path.join(d, "o.h")).returncode, 0, text[:20])


if __name__ == "__main__":
    unittest.main()
