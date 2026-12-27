# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""soc/rknanod/mshc/sdcard.c on the host: the end of a failed read (tests/host/test_sdcard.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "no host C compiler")
class SdcardHost(unittest.TestCase):
    def test_failed_read(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_sdcard")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-DMSHC_WRITES=0", "-I", os.path.join(ROOT, "soc/rknanod/mshc/include"),
                            "-I", os.path.join(ROOT, "kernel/include"),
                            "-o", exe]
                           + [os.path.join(ROOT, s) for s in ("soc/rknanod/mshc/sdcard.c",
                                                              "tests/host/test_sdcard.c")], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
