# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/btsound (where the music is heard) on the host, under ASan + UBSan, with the real driver, a module that answers
and a player that needs a moment to pause: each rule, then 60,000 random steps (tests/host/test_btsound.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class BtSoundHost(unittest.TestCase):
    def test_btsound(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_btsound")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Iservices/bt/include", "-Iservices/btsound/include", "-Isdk/include",
                            "-Itests/host", "tests/host/test_btsound.c", "services/btsound/btsound.c", "services/bt/bt.c", "services/bt/known.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("PASS "), r.stdout)


if __name__ == "__main__":
    unittest.main()
