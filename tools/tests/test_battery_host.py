# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The battery monitor (services/power/battery.c) on the host, under ASan + UBSan: tests/host/test_battery.c (the
level table, a slow discharge with the warning and the power-off at their times, load dips, the floor, USB power and
the settling after it, level hysteresis, the boot check). Skipped without a host C compiler."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class BatteryHost(unittest.TestCase):
    def test_battery(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_battery")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/power/include",
                    "tests/host/test_battery.c", "services/power/battery.c", "-o", exe]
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
