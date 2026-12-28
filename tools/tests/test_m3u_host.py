# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Playlist files (services/library/playlists/m3u.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class M3uHost(unittest.TestCase):
    def test_playlists(self):
        with tempfile.TemporaryDirectory(prefix="munix-m3u-") as tmp:
            exe = os.path.join(tmp, "test_m3u")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/storage/include", "-Iservices/library/include",
                            "-Iservices/library/index/include", "-Iservices/library/playlists/include", "services/library/playlists/m3u.c",
                            "services/library/pager.c", "services/storage/fs.c",
                            "tests/host/test_m3u.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
