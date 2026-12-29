# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/cardslot (a card that goes, comes and falls silent) on the host, under ASan + UBSan (tests/host/test_cardslot.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class CardslotHost(unittest.TestCase):
    def test_cardslot(self):
        for opts in ([], ["-DCFG_SOC_RKNANOD_MSHC_WRITES=1", "-DCFG_CARDSLOT_FILES=1"]):
            with self.subTest(opts=opts), tempfile.TemporaryDirectory() as tmp:
                exe = os.path.join(tmp, "test_cardslot")
                subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-O1", "-g",
                                "-fsanitize=address,undefined", "-fno-sanitize-recover=all", *opts, "-Iservices/cardslot/include", "-Iservices/storage/include", "-Isoc/rknanod/mshc/include",
                                "-Ikernel/include", "-Ikernel/user/include", "-Itests/host", "tests/host/test_cardslot.c", "services/cardslot/cardslot.c", "services/storage/deadspot.c", "services/storage/volwr.c",
                                "-o", exe], cwd=ROOT, check=True)
                r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertTrue(r.stdout.startswith("CARDSLOT OK"), r.stdout)


if __name__ == "__main__":
    unittest.main()
