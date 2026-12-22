# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/player/ringcopy.h (the word copy into core B's input ring) on the host: tests/host/test_ringcopy.c,
every alignment pair and length against a byte copy, ring copies across the wrap; AddressSanitizer catches a read
past the source's last word."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class RingCopyHost(unittest.TestCase):
    def test_ringcopy(self):
        with tempfile.TemporaryDirectory() as d:
            for opt in ("-O0", "-O2"):
                exe = os.path.join(d, "trc" + opt)
                base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", opt, "-g", "-Iservices/player",
                        "tests/host/test_ringcopy.c", "-o", exe]
                r = subprocess.run(base[:1] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[1:],
                                   cwd=ROOT, capture_output=True, text=True)
                if r.returncode:
                    subprocess.run(base, cwd=ROOT, check=True)
                r = subprocess.run([exe], capture_output=True, text=True, timeout=60,
                                   env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertIn(" 0 failures", r.stdout)


if __name__ == "__main__":
    unittest.main()
