# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Places of a card not to read again (services/storage/deadspot.c, M-064) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class DeadspotHost(unittest.TestCase):
    def test_places(self):
        with tempfile.TemporaryDirectory(prefix="munix-deadspot-") as tmp:
            exe = os.path.join(tmp, "test_deadspot")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/storage/include", "services/storage/deadspot.c",
                            "tests/host/test_deadspot.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
