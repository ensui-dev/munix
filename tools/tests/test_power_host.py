# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/powerloop (the battery, Power held, the idle time in one call) on the host: tests/host/test_power.c."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class PowerHost(unittest.TestCase):
    def test_power(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_power")
            with open(os.path.join(tmp, "config.h"), "w") as f:      # what munix/input.h needs of the board
                f.write("enum board_key { KEY_NONE, KEY_RIGHT, KEY_UP, KEY_LEFT, KEY_DOWN, KEY_SELECT, KEY_START, KEY_B, KEY_A, KEY_COUNT };\n")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/power/include",
                    "-Iservices/powerloop/include", "-Iservices/input/include", "-Iboards/ap30/base/include", "-Ikernel/include", "-I" + tmp,
                    "tests/host/test_power.c", "services/powerloop/power.c", "services/power/battery.c",
                    "services/power/pm.c", "-o", exe]
            r = subprocess.run(base[:8] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[8:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("POWER OK"), r.stdout)


if __name__ == "__main__":
    unittest.main()
