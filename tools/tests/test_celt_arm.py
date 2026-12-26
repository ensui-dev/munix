# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The CELT decoder's Thumb-2 build against its host build: identical output.

The decoder (coreb/modules/opus/celt_*.c) takes some target-only paths on Arm (SSAT for the clamps, celt_fixed.h;
three hand-written Thumb-2 loops, celt_mdct.c); everything else is integer arithmetic that wraps, so the two builds
must compute the same PCM. tests/host/test_celt.c is built with arm-none-eabi-gcc for Thumb-2 (semihosting,
rdimon.specs) and run under qemu-arm user mode: its "pvq" mode, and the int16 output of RFC 8251 vectors 01, 07 and
11 (OPUS_VECTORS; every frame size, short blocks, mono) against the host build's, byte for byte.
Skipped without arm-none-eabi-gcc with rdimon.specs, qemu-arm (or the path in QEMU_ARM) or a host C compiler.
"""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
ARMCC = shutil.which("arm-none-eabi-gcc")
QEMU = os.environ.get("QEMU_ARM") or shutil.which("qemu-arm") or shutil.which("qemu-arm-static")
FLAGS = ["-std=c11", "-D_DEFAULT_SOURCE", "-fwrapv", "-O2", "-Wall", "-Wextra", "-Werror", "-Icoreb/modules/opus",
         "-Ithird_party/rfc6716-celt-tables", "tests/host/test_celt.c", "-lm"]


def vectors():
    d = os.environ.get("OPUS_VECTORS")
    return d if d and os.path.isdir(d) else None


@unittest.skipUnless(CC and ARMCC and QEMU, "needs a host C compiler, arm-none-eabi-gcc and qemu-arm")
class CeltArm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.host = os.path.join(cls.tmp.name, "host")
        cls.arm = os.path.join(cls.tmp.name, "arm.elf")
        r = subprocess.run([CC, *FLAGS, "-o", cls.host], cwd=ROOT, capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        # newlib's uint32_t is unsigned long: the test driver's printf formats are for the host's
        r = subprocess.run([ARMCC, "-mthumb", "-march=armv7-a", "--specs=rdimon.specs", *FLAGS, "-Wno-format",
                            "-o", cls.arm],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:
            raise unittest.SkipTest("arm-none-eabi-gcc cannot build a semihosted program: " + r.stderr[-200:])

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_both(self, *args, out=None):
        res = []
        for exe in ([self.host], [QEMU, "-cpu", "max", self.arm]):
            r = subprocess.run(exe + list(args), capture_output=True, text=True, timeout=900)
            self.assertEqual(r.returncode, 0, r.stdout[-500:] + r.stderr[-500:])
            data = b""
            if out:
                with open(out, "rb") as f:
                    data = f.read()
            res.append((r.stdout, data))
        return res

    def test_pvq(self):
        (h, _), (a, _) = self.run_both("pvq")
        self.assertIn("pvq ok", h)
        self.assertEqual(h, a)

    def test_vectors_identical(self):
        d = vectors()
        if not d:
            self.skipTest("OPUS_VECTORS not set")
        out = os.path.join(self.tmp.name, "out.raw")
        for k in ("01", "07", "11"):
            with self.subTest(k):
                (_, h), (_, a) = self.run_both("dump", os.path.join(d, "testvector%s.bit" % k), out, "1", "2", out=out)
                self.assertGreater(len(h), 0)
                self.assertTrue(h == a, "vector %s: the Thumb-2 build's output differs from the host build's" % k)


if __name__ == "__main__":
    unittest.main()
