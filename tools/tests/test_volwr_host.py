#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/storage/volwr.c (the bounded writer of a volume) on the host, under ASan + UBSan; then with deliberate
mistakes in it, each of which the test has to catch (tests/host/test_volwr.c)."""

import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HOSTCC = shutil.which("cc")
MISTAKES = [
    ("lba > w->start", "lba >= w->start"),
    ("lba > w->start && ", ""),
    ("at < w->sectors && ", ""),
    ("n <= w->sectors - at", "n <= w->sectors"),
    ("n <= w->sectors - at", "at + n <= w->sectors"),
    ("n <= w->sectors - at", "n < w->sectors - at"),
    ("!w->shut && ", ""),
    ("w->raw && n && ", "w->raw && "),
    ("w->busy = 1;", ""),
    ("w->busy = 0;", ""),
]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class VolwrHost(unittest.TestCase):
    def run_it(self, source):
        with tempfile.TemporaryDirectory(prefix="munix-volwr-") as tmp:
            c, exe = os.path.join(tmp, "volwr.c"), os.path.join(tmp, "test_volwr")
            with open(c, "w") as f:
                f.write(source)
            subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/storage/include", c, "tests/host/test_volwr.c",
                            "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            return r.returncode == 0 and r.stdout == "ok\n", r.stdout + r.stderr[-2000:]

    def test_volwr(self):
        with open(os.path.join(ROOT, "services/storage/volwr.c")) as f:
            source = f.read()
        ok, out = self.run_it(source)
        self.assertTrue(ok, out)
        for old, new in MISTAKES:
            with self.subTest(old=old, new=new):
                self.assertEqual(source.count(old), 1)
                self.assertFalse(self.run_it(source.replace(old, new))[0], "not caught")


if __name__ == "__main__":
    unittest.main()
