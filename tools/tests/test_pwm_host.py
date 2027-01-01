# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The PWM driver (soc/rknanod/pwm) on the host, on registers that note the writes: tests/host/test_pwm.c. Skipped without a
host C compiler."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class PwmHost(unittest.TestCase):
    def test_pwm(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_pwm")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iarch/armv7m/include", "-Isoc/rknanod/include",
                    "-Isoc/rknanod/pwm/include",
                    "tests/host/test_pwm.c", "-o", exe]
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
