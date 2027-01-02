# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""tools/appfit.py: an app container against its arena, the sum services/apps' app_place_ex() makes (header, code,
data, bss rounded up to 8, the 36-byte start block, the stack; the file itself read whole first)."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import appfit  # noqa: E402


def mapp(code, data, bss, stack, nrel=0, typ=1):
    hdr = struct.pack("<IHHIIIIIIIIII32s16s32s32s", 0x5050414D, 2, typ, 0x10003, 0, 0, 0, code, data, bss, stack,
                      1, nrel, b"org.munix.t", b"T", bytes(32), b"1.0.0")
    return hdr + bytes(code + data + 4 * nrel)


class AppFit(unittest.TestCase):
    def run_fit(self, blob, arena, *more):
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "t.mapp")
            with open(f, "wb") as o:
                o.write(blob)
            return subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools", "appfit.py"), f, str(arena),
                                   "--name", "t.mapp", *more], capture_output=True, text=True)

    def test_sum(self):
        # 160 + 1000 + 200 + 5 = 1365 -> 1368, + 36 start block + 2048 stack
        n, length = appfit.need(mapp(1000, 200, 5, 2048))
        self.assertEqual((n, length), (3452, 1360))

    def test_fits_to_the_byte(self):
        blob = mapp(1000, 200, 5, 2048)
        # the loader counts the arena in whole 8-byte units, and the need is 4 past one (the 36-byte start block)
        r = self.run_fit(blob, 3456)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("needs 3452 of 3456 bytes in its arena, 4 left", r.stdout)
        self.assertEqual(self.run_fit(blob, 3463).returncode, 0)
        self.assertEqual(self.run_fit(blob, 3455).returncode, 1)

    def test_too_big_fails_the_build(self):
        r = self.run_fit(mapp(1000, 200, 5, 2048), 3451)
        self.assertEqual(r.returncode, 1)
        self.assertIn("needs 3452 bytes, the arena has 3448: 4 over", r.stderr)

    def test_the_file_itself_must_fit(self):
        # relocations lie where the bss goes: a file longer than the arena cannot even be read in
        blob = mapp(16, 0, 0, 1024, nrel=1000)
        self.assertGreater(len(blob), appfit.need(blob)[0])
        r = self.run_fit(blob, len(blob) - 1)
        self.assertEqual(r.returncode, 1)

    def test_pool(self):
        # 3452 for the app, 64 for its guard zone, up to 1023 to the next whole KiB, then 2 KiB
        blob = mapp(1000, 200, 5, 2048)
        n = 3452 + 64 + 1023 + 2048
        r = self.run_fit(blob, (n + 7) & ~7, "--pool", "2", "--guard", "64")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("2 KiB for its pool, 2 wanted", r.stdout)
        r = self.run_fit(blob, (n - 1) & ~7, "--pool", "2", "--guard", "64")
        self.assertEqual(r.returncode, 1)
        self.assertIn("leaves 1 KiB for its pool, 2 are wanted", r.stderr)
        self.assertIn("leaves 0 KiB", self.run_fit(blob, 3456, "--pool", "1").stderr)

    def test_not_an_app(self):
        self.assertEqual(self.run_fit(b"MAPP", 100000).returncode, 1)
        self.assertEqual(self.run_fit(mapp(16, 0, 0, 1024, typ=2), 100000).returncode, 1)


if __name__ == "__main__":
    unittest.main()
