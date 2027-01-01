# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/apprun (one app from the store) on the host, under ASan + UBSan (tests/host/test_apprun.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class ApprunHost(unittest.TestCase):
    def test_apprun(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_apprun")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Iservices/apprun/include", "-Iservices/apps/include", "-Iservices/res/include", "-Isdk/include",
                            "-Ikernel/include", "-Ikernel/user/include", "-Ikernel/confine/include", "-Itests/host", "tests/host/test_apprun.c", "services/apprun/apprun.c",
                            "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("APPRUN OK"), r.stdout)


if __name__ == "__main__":
    unittest.main()
