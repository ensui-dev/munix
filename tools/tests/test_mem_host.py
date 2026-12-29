# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""kernel/mem/src/mem.c (memory that changes hands) on the host, under ASan + UBSan, with its check pattern on
(tests/host/test_mem.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class MemHost(unittest.TestCase):
    def test_mem(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_mem")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Ikernel/mem/include", "-Ikernel/include", "-DMEM_CHECK=1",
                            "tests/host/test_mem.c", "kernel/mem/src/mem.c",
                            "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.__contains__("PASS "), r.stdout)


if __name__ == "__main__":
    unittest.main()
