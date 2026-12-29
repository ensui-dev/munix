# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/light/light.c (the brightness set, one on trial, the screen on and off) on the host, under ASan + UBSan (tests/host/test_light.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class LightHost(unittest.TestCase):
    def test_light(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_light")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Iservices/light/include",
                            "tests/host/test_light.c", "services/light/light.c",
                            "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("PASS "), r.stdout)


if __name__ == "__main__":
    unittest.main()
