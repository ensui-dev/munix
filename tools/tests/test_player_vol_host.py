# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The wheel's arithmetic for the player's volume (services/player/include/munix/player_vol.h, and the levels of
munix/svc_player.h) on the host, under ASan + UBSan: tests/host/test_player_vol.c. Skipped without a host C compiler."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class PlayerVolHost(unittest.TestCase):
    def test_player_vol(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_player_vol")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/player/include",
                    "-Isdk/include", "tests/host/test_player_vol.c", "-o", exe]
            r = subprocess.run(base[:8] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[8:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("ok "), r.stdout)


if __name__ == "__main__":
    unittest.main()
