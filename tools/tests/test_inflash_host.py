# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/inflash (the storage inside the device, and which sectors a write can reach) on the host, under ASan + UBSan (tests/host/test_inflash.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class InflashHost(unittest.TestCase):
    def test_inflash(self):
        for opts in ([], ["-DCFG_SOC_RKNANOD_MSHC_WRITES=1"], ["-DCFG_SOC_RKNANOD_MSHC_WRITES=1", "-DCFG_INFLASH_FILES=1"]):
            with self.subTest(opts=opts), tempfile.TemporaryDirectory() as tmp:
                exe = os.path.join(tmp, "test_inflash")
                subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                                "-fno-sanitize-recover=all", *opts, "-Itests/host/inflash", "-Iservices/inflash/include",
                                "-Iservices/storage/include", "-Iservices/cfgstore/include", "-Iservices/res/include",
                                "-Isoc/rknanod/mshc/include", "-Ikernel/include", "-Ikernel/user/include",
                                "tests/host/test_inflash.c", "services/inflash/inflash.c", "services/storage/part.c",
                                "services/storage/volwr.c", "-o", exe], cwd=ROOT, check=True)
                r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertTrue(r.stdout.startswith("INFLASH OK"), r.stdout)


if __name__ == "__main__":
    unittest.main()
