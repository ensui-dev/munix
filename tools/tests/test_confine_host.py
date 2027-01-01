# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""kernel/confine and the layout in front of it on the host, under ASan + UBSan (tests/host/test_confine.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class ConfineHost(unittest.TestCase):
    def test_confine(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_confine")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Ikernel/confine/include", "-Ikernel/include", "-Iservices/apprun/include",
                            "-Iservices/apps/include", "-Isdk/include", "tests/host/test_confine.c", "kernel/confine/src/confine.c",
                            "kernel/confine/src/appcheck.c", "services/apprun/appsafe.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=100)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("CONFINE OK"), r.stdout)


if __name__ == "__main__":
    unittest.main()
