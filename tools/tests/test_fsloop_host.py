# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Walks over a damaged volume end (services/storage/fs.c, M-132), under ASan + UBSan: tests/host/test_fsloop.c."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class FsLoop(unittest.TestCase):
    def test_ends(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "t")
            subprocess.run([CC, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/storage/include", "-Ikernel/include", "-Isdk/include",
                            "services/storage/fs.c", "services/storage/fsw.c", "tests/host/test_fsloop.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn(", 0 failures", r.stdout)


if __name__ == "__main__":
    unittest.main()
