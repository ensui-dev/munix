# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Inputs that once crashed or hung a codec module (found by tools/fuzz_modules.sh) must run through cleanly.

Each module is built with tests/host/fuzz_module.c and tests/host/fuzz_replay.c (AddressSanitizer / UBSan when the
compiler has them, -fwrapv as on the device) and replays every file in tests/host/fuzz_regress/<module>/.
"""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
REGRESS = os.path.join(ROOT, "tests", "host", "fuzz_regress")


@unittest.skipUnless(CC, "needs a host C compiler")
class FuzzRegress(unittest.TestCase):
    def test_modules(self):
        mods = sorted(d for d in os.listdir(REGRESS) if os.path.isdir(os.path.join(REGRESS, d)))
        self.assertTrue(mods)
        with tempfile.TemporaryDirectory() as tmp:
            for m in mods:
                with self.subTest(module=m):
                    exe = os.path.join(tmp, "replay_" + m)
                    base = [CC, "-std=c11", "-fwrapv", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Icoreb/include",
                            f"-Icoreb/modules/{m}", f"coreb/modules/{m}/{m}.c", "tests/host/fuzz_module.c",
                            "tests/host/fuzz_replay.c", "-o", exe]
                    r = subprocess.run(base[:5] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
                                       + base[5:], cwd=ROOT, capture_output=True, text=True)
                    if r.returncode != 0:
                        r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    files = sorted(os.path.join(REGRESS, m, f) for f in os.listdir(os.path.join(REGRESS, m)))
                    self.assertTrue(files)
                    r = subprocess.run([exe] + files, capture_output=True, text=True, timeout=120,
                                       env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
                    self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
