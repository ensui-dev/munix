# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/storage/area.c on the host: a service's piece of MUNIX's area on the internal flash (tests/host/test_area.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "no host C compiler")
class AreaHost(unittest.TestCase):
    def test_area(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_area")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", os.path.join(ROOT, "services/storage/include"), "-o", exe]
                           + [os.path.join(ROOT, s) for s in ("services/storage/area.c", "services/storage/part.c",
                                                              "tests/host/test_area.c")], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
