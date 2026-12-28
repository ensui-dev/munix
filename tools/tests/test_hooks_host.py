# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/hooks (calls into a firmware's main loop) on the host, under ASan + UBSan (tests/host/test_hooks.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class HooksHost(unittest.TestCase):
    def test_hooks(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_hooks")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Iservices/hooks/include",
                            "-Ikernel/include", "-Itests/host", "tests/host/test_hooks.c", "services/hooks/hooks.c",
                            "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("HOOKS OK"), r.stdout)


if __name__ == "__main__":
    unittest.main()
