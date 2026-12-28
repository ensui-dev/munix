# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The library's song records and their order (services/library/index/librec.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibrecHost(unittest.TestCase):
    def test_records(self):
        with tempfile.TemporaryDirectory(prefix="munix-librec-") as tmp:
            exe = os.path.join(tmp, "test_librec")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/library/include", "-Iservices/library/index/include", "services/library/index/librec.c",
                            "services/library/index/collate.c",
                            "tests/host/test_librec.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
