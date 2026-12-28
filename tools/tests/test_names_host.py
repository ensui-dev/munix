# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The names in the library index (services/library/index/names.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class NamesHost(unittest.TestCase):
    def test_names(self):
        with tempfile.TemporaryDirectory(prefix="munix-names-") as tmp:
            exe = os.path.join(tmp, "test_names")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/library/include", "-Iservices/library/index/include", "services/library/index/names.c", "services/library/index/extsort.c",
                            "services/library/index/collate.c",
                            "tests/host/test_names.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            print(r.stdout.splitlines()[0] if r.stdout else "")
            self.assertEqual((r.returncode, r.stdout[-3:]), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
