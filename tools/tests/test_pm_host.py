# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The power manager (services/power/pm.c) on the host, under ASan + UBSan.

tests/host/test_pm.c checks the screen on / off rules (Power short release toggles, its press is dropped, long
presses go to the app on or off), the key policy while off (MUNIX's default passes play/pause, prev / next and the
wheel without waking; the stock firmware's four modes as presets), "another key wakes" with that press swallowed,
the idle timeout (with a wrapping clock), and the order of the power steps on the way off and back on, including a
policy change while off. Skipped without a host C compiler.
"""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class PmHost(unittest.TestCase):
    def test_pm(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_pm")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/power/include",
                    "-Itests/host/pm", "tests/host/test_pm.c", "services/power/pm.c", "-o", exe]
            r = subprocess.run(base[:9] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[9:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("ok "), r.stdout)


if __name__ == "__main__":
    unittest.main()
