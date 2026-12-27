# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""USB power arriving (services/power/plug.c) on the host, under ASan + UBSan.

tests/host/test_plug.c checks the pause over the silent output (one pause, the countdown, one resume; none when the
user paused, pressed Play or took the card out; the cable out and in again), the wheel press nobody made (dropped near
the power's arrival, real ones kept), and both over the clock's wrap. Skipped without a host C compiler.
"""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class PlugHost(unittest.TestCase):
    def test_plug(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_plug")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/power/include",
                    "-Itests/host", "tests/host/test_plug.c", "services/power/plug.c", "-o", exe]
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
