# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""rk_dma_writes (soc/rknanod/dmac) on the host, under ASan + UBSan (tests/host/test_dmac.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class DmacHost(unittest.TestCase):
    def test_dmac(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_dmac")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Ikernel/include", "-Isoc/rknanod/include", "-Isoc/rknanod/dmac/include", "-Iarch/armv7m/include",
                            "tests/host/test_dmac.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            if "SKIPPED" in r.stdout:
                self.skipTest("the registers' addresses aren't free here")
            self.assertEqual(r.stdout, "DMAC OK\n")


if __name__ == "__main__":
    unittest.main()
