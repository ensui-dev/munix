# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/lend/lend.c (a piece of RAM with an owner and a borrower) on the host, under ASan + UBSan: every order of
eight calls, and the USB class waiting for its lent transfer buffers (tests/host/test_lend.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class LendHost(unittest.TestCase):
    def test_lend(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_lend")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Iservices/usb/include", "-Iservices/lend/include",
                            "-Ikernel/include", "-Itests/host", "tests/host/test_lend.c", "services/lend/lend.c",
                            "services/usb/msc.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("PASS "), r.stdout)


if __name__ == "__main__":
    unittest.main()
