# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The MP3 module's Thumb-2 build against its host build: identical output.

The module has a hand-written Thumb-2 path (the synthesis window in synth(), coreb/modules/mp3/mp3.c) next to the
C code the host tests run. Here the module and tests/host/test_module.c are built with arm-none-eabi-gcc for Thumb-2
(semihosting, rdimon.specs) and run under qemu-arm user mode; every sample must equal the host build's (all
arithmetic is integer and wraps, so the two builds compute the same thing). Skipped without arm-none-eabi-gcc with
rdimon.specs, qemu-arm (or the path in QEMU_ARM), lame or a host C compiler.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_mp3_host import CC, LAME, ROOT, signal  # noqa: E402

ARMCC = shutil.which("arm-none-eabi-gcc")
QEMU = os.environ.get("QEMU_ARM") or shutil.which("qemu-arm") or shutil.which("qemu-arm-static")
SRCS = ["coreb/modules/mp3/mp3.c", "tests/host/test_module.c"]
FLAGS = ["-std=c11", "-fwrapv", "-O2", "-Wall", "-Wextra", "-Werror", "-Icoreb/include", "-Icoreb/modules/mp3"]


@unittest.skipUnless(CC and LAME and ARMCC and QEMU, "needs a host C compiler, lame, arm-none-eabi-gcc and qemu-arm")
class Mp3Arm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.host = os.path.join(cls.tmp.name, "host")
        cls.arm = os.path.join(cls.tmp.name, "arm.elf")
        r = subprocess.run([CC, *FLAGS, *SRCS, "-o", cls.host], cwd=ROOT, capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        r = subprocess.run([ARMCC, "-mthumb", "-march=armv7-a", "--specs=rdimon.specs", *FLAGS, *SRCS, "-o", cls.arm],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:
            raise unittest.SkipTest("arm-none-eabi-gcc cannot build a semihosted program: " + r.stderr[-200:])

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_both(self, path):
        outs = []
        for exe in ([self.host], [QEMU, "-cpu", "max", self.arm]):
            out = os.path.join(self.tmp.name, "out.raw")
            r = subprocess.run(exe + [path, out], capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            with open(out, "rb") as f:
                outs.append((r.stdout, f.read()))
        return outs

    def test_identical(self):
        # name, channels, rate, lame mode, encoder options
        for name, ch, rate, mode, opts in (("j320", 2, 44100, "j", ["-b", "320"]), ("s128", 2, 48000, "s", ["-b", "128"]),
                                           ("m24", 1, 24000, "m", ["-b", "32"]), ("v9", 2, 22050, "j", ["-V", "9"])):
            with self.subTest(name):
                raw = os.path.join(self.tmp.name, name + ".raw")
                mp3 = os.path.join(self.tmp.name, name + ".mp3")
                with open(raw, "wb") as f:
                    f.write(b"".join(struct.pack("<h", s) for fr in signal(rate * 2, ch, rate, len(name)) for s in fr))
                r = subprocess.run([LAME, "--quiet", "-r", "-s", str(rate / 1000), "--bitwidth", "16", "--signed",
                                    "--little-endian", "-m", mode, *opts, raw, mp3], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                (h_info, h), (a_info, a) = self.run_both(mp3)
                self.assertEqual(h_info, a_info)
                self.assertGreater(len(h), 0)
                self.assertTrue(h == a, f"{name}: the Thumb-2 build's output differs from the host build's")

if __name__ == "__main__":
    unittest.main()
