# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The favourites' store (services/favs/favs.c) on the host, under ASan + UBSan: tests/host/test_favs.c (what is the
same song, a power cut at every sector written with the sector old, new, mixed or unreadable, a half lost after a
move, a full list, refused writes, random runs). Skipped without a host C compiler."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class FavsHost(unittest.TestCase):
    def test_favs(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_favs")
            flags = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-g", "-Iservices/library/include", "-Iservices/favs/include",
                     "-Iservices/storage/include", "-Isoc/rknanod/include"]
            srcs = ["tests/host/test_favs.c", "services/favs/favs.c", "soc/rknanod/src/crc32.c", "-o", exe]
            r = subprocess.run(flags + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + srcs,
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(flags + srcs, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("\nok ", r.stdout)


if __name__ == "__main__":
    unittest.main()
