# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The two copies of the library index (services/library/index/idxfile.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class IdxfileHost(unittest.TestCase):
    def test_copies(self):
        with tempfile.TemporaryDirectory(prefix="munix-idxfile-") as tmp:
            exe = os.path.join(tmp, "test_idxfile")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/library/include", "-Iservices/library/index/include", "-Isoc/rknanod/include", "services/library/index/idxfile.c",
                            "soc/rknanod/src/crc32.c",
                            "tests/host/test_idxfile.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
