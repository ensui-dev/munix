# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The freestanding memset / memcpy / memmove / memcmp of the base (soc/rknanod/src/libc.c) and of the SDK
(sdk/src/libc.c) on the host, under ASan + UBSan, against the host's C library: every length up to 300, every
alignment, overlaps both ways; and the base's CRC-32 (soc/rknanod/src/crc32.c) against a bit-by-bit one."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")
RENAME = ["-Dmemset=t_memset", "-Dmemcpy=t_memcpy", "-Dmemmove=t_memmove", "-Dmemcmp=t_memcmp"]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibcHost(unittest.TestCase):
    def check(self, src):
        with tempfile.TemporaryDirectory() as tmp:
            obj, exe = os.path.join(tmp, "libc.o"), os.path.join(tmp, "t")
            san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            subprocess.run([HOSTCC, "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-fno-builtin", *san,
                            *RENAME, "-c", src, "-o", obj], cwd=ROOT, check=True)
            subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-g", *san, "tests/host/test_libc.c", obj, "-o", exe],
                           cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("ok "), r.stdout)

    def test_base(self):
        self.check("soc/rknanod/src/libc.c")

    def test_sdk(self):
        self.check("sdk/src/libc.c")

    def test_crc32(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "t")
            subprocess.run([HOSTCC, "-std=c11", "-O2", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Isoc/rknanod/include",
                            "soc/rknanod/src/crc32.c", "tests/host/test_crc32.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("ok "), r.stdout)


if __name__ == "__main__":
    unittest.main()
