# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""T51's battery log: its rules (tests/host/test_t51rec.c; skipped without a host C compiler) and its reader, tools/batlog.py."""
import contextlib
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import batlog  # noqa: E402


def sector(run, seq, part, recs):
    s = struct.pack("<IHH4BI", 0x474F4C42, run, seq, part, len(recs), 1, 1, 7)
    s += b"".join(struct.pack("<I3H2B", *r) for r in recs)
    s = s.ljust(508, b"\0")
    return s + struct.pack("<I", zlib.crc32(s))


class BatLog(unittest.TestCase):
    @unittest.skipUnless(CC, "needs a host C compiler")
    def test_rules(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "t")
            r = subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-o", exe, "tests/host/test_t51rec.c"], cwd=ROOT,
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"))

    def read(self, data, *args):
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "d")
            with open(p, "wb") as f:
                f.write(data)
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = batlog.main([p, *args])
            return rc, out.getvalue().splitlines(), err.getvalue()

    def test_reader(self):
        base = (600, 800 * 16, 799, 0x8000 | 801, 0, 77)
        a = sector(3, 0, 1, [(0, 870 * 16, 0x8000 | 869, 871, 5 | 1 << 4, 99), base])
        b = sector(3, 1, 1, [(900, 0, 0x3FF, 0, 3 | 5 << 4, 76)])
        old = sector(2, 0, 2, [base])
        rc, out, _ = self.read(b + bytes(512) + old + a)          # a ring: the order on the flash doesn't matter
        self.assertEqual(rc, 0)
        self.assertEqual(out[1:], ["1,0.0,event,start,870.0,869,871,4248,99,1,0", "1,60.0,base,base,800.0,799,801,3906,77,0,1",
                                   "1,90.0,late,music,0.0,1023,0,0,76,0,0"])
        self.assertEqual(self.read(old + a, "--run", "2")[1][1:], ["2,60.0,base,base,800.0,799,801,3906,77,0,1"])
        rc, _, err = self.read(b)                                 # its first sector is missing: said, and not 0
        self.assertEqual((rc, "missing sectors [0]" in err), (1, True))
        hurt = bytearray(a)
        hurt[40] ^= 1
        self.assertEqual(self.read(bytes(hurt))[0], 1)
        self.assertEqual(self.read(bytes(4096))[0], 1)


if __name__ == "__main__":
    unittest.main()
