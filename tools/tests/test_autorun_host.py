# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The frame of unattended tests (tests/common/autorun) on the host: what each start does (tests/host/test_autorun.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "no host C compiler")
class Autorun(unittest.TestCase):
    def test_every_start(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "t")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-I", "tests/common/autorun/include",
                            "tests/host/test_autorun.c", "-o", exe], cwd=ROOT, check=True)
            self.assertIn("autorun ok", subprocess.run([exe], check=True, capture_output=True, text=True).stdout)


if __name__ == "__main__":
    unittest.main()
