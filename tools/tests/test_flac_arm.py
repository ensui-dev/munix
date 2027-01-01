# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The FLAC module's Thumb-2 build against its host build: identical output.

The module's prediction filters are hand-written for core B (flac_lpc64, flac_lpc32 in coreb/modules/flac/flac.c); the
host tests run the plain C form. Here the module and tests/host/test_module.c are built with arm-none-eabi-gcc for Thumb-2
(semihosting, rdimon.specs) and run under qemu-arm user mode, over every filter order from 1 to 32, 16 and 24 bits, short
blocks, and damaged files. Skipped without arm-none-eabi-gcc with rdimon.specs, qemu-arm (or the path in QEMU_ARM), flac
or a host C compiler.
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_flac_host import CC, FLAC, ROOT, raw_bytes, signal  # noqa: E402

ARMCC = shutil.which("arm-none-eabi-gcc")
QEMU = os.environ.get("QEMU_ARM") or shutil.which("qemu-arm") or shutil.which("qemu-arm-static")
SRCS = ["coreb/modules/flac/flac.c", "tests/host/test_module.c"]
FLAGS = ["-std=gnu11", "-fwrapv", "-O2", "-Wall", "-Wextra", "-Werror", "-DMODULE_ALONE", "-Icoreb/include"]


def crc(data, poly, bits):
    c = 0
    for b in data:
        c ^= b << (bits - 8)
        for _ in range(8):
            c = (c << 1 ^ (poly if c >> (bits - 1) & 1 else 0)) & ((1 << bits) - 1)
    return c


class Bits:
    def __init__(self):
        self.s = []

    def put(self, v, n):
        self.s.append(format(v & ((1 << n) - 1), f"0{n}b") if n else "")

    def data(self):
        s = "".join(self.s)
        s += "0" * (-len(s) % 8)
        return int(s, 2).to_bytes(len(s) // 8, "big")


def stream_header(block, bps, total):
    """fLaC and a STREAMINFO block: mono, 48 kHz (RFC 9639)"""
    b = Bits()
    for v, n in ((1, 1), (0, 7), (34, 24), (block, 16), (block, 16), (0, 24), (0, 24), (48000, 20), (0, 3), (bps - 1, 5),
                 (total, 36), (0, 128)):
        b.put(v, n)
    return b"fLaC" + b.data()


def lpc_frame(rnd, number, n, bps, order, prec, shift):
    """one mono frame of n samples with an LPC subframe: random start, coefficients and residuals"""
    h = Bits()
    for v, k in ((0x3FFE, 14), (0, 2), (6, 4), (0, 4), (0, 4), (0, 3), (0, 1)):     # block size in 8 bits; the rest as in
        h.put(v, k)                                                                 # STREAMINFO
    num = bytes([number]) if number < 128 else bytes([0xC0 | number >> 6, 0x80 | number & 63])
    head = h.data() + num + bytes([n - 1])
    b = Bits()
    b.put(0x20 | (order - 1), 7)
    b.put(0, 1)
    for _ in range(order):
        b.put(rnd.randrange(-1 << (bps - 1), 1 << (bps - 1)), bps)
    b.put(prec - 1, 4)
    b.put(shift, 5)
    for _ in range(order):
        b.put(rnd.randrange(-1 << (prec - 1), 1 << (prec - 1)), prec)
    b.put(0, 6)                                     # Rice, one partition
    b.put(9, 4)
    for _ in range(n - order):
        v = rnd.randrange(4096)
        b.put(1, (v >> 9) + 1)
        b.put(v, 9)
    body = head + bytes([crc(head, 0x07, 8)]) + b.data()
    return body + crc(body, 0x8005, 16).to_bytes(2, "big")


@unittest.skipUnless(CC and FLAC and ARMCC and QEMU, "needs a host C compiler, flac, arm-none-eabi-gcc and qemu-arm")
class FlacArm(unittest.TestCase):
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

    def same(self, path, what):
        outs = []
        for exe in ([self.host], [QEMU, "-cpu", "max", self.arm]):
            out = os.path.join(self.tmp.name, "out.raw")
            r = subprocess.run(exe + [path, out], capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, f"{what}: {r.stdout}{r.stderr}")
            with open(out, "rb") as f:
                outs.append((r.stdout, f.read()))
        self.assertEqual(outs[0][0], outs[1][0], what)
        self.assertTrue(outs[0][1] == outs[1][1], f"{what}: the Thumb-2 build's output differs from the host build's")
        return outs[0][1]

    def encode(self, name, bps, n, opts):
        raw, out = (os.path.join(self.tmp.name, name + e) for e in (".raw", ".flac"))
        with open(raw, "wb") as f:
            f.write(raw_bytes(signal(n, 2, bps, 48000, 7), bps))
        r = subprocess.run([FLAC, "-s", "-f", "--force-raw-format", "--endian=little", "--sign=signed", "--channels=2",
                            f"--bps={bps}", "--sample-rate=48000", "--lax", *opts, "-o", out, raw], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return out

    def test_every_order(self):
        """frames made here (an encoder picks the orders it likes): each order from 1 to 32 with random coefficients of
        several precisions and shifts, so the filters with 32-bit and 64-bit sums both see all of them"""
        for bps in (16, 24):
            rnd = random.Random(bps)
            n, frames = 139, []
            for order in range(1, 33):
                for prec, shift in ((3, 0), (5, 2), (9, 7), (15, 15), (15, 11)):
                    frames.append(lpc_frame(rnd, len(frames), n, bps, order, prec, shift))
            path = os.path.join(self.tmp.name, f"made{bps}.flac")
            with open(path, "wb") as f:
                f.write(stream_header(n, bps, n * len(frames)) + b"".join(frames))
            data = self.same(path, f"{bps} bits")
            self.assertEqual(len(data), n * len(frames) * 4)
            words = memoryview(data).cast("i")
            for k in range(len(frames)):            # none was taken for a broken frame, which plays as silence
                self.assertTrue(any(words[k * n:(k + 1) * n]), f"{bps} bits, frame {k}")

    def test_encoded(self):
        for bps in (16, 24):
            for order, block in ((8, 4096), (12, 4096), (12, 8192), (32, 1152)):
                what = f"{bps} bits, order {order}, blocks of {block}"
                data = self.same(self.encode("o", bps, 20000, ["-l", str(order), "-b", str(block)]), what)
                self.assertEqual(len(data), 20000 * 8, what)

    def test_damaged(self):
        """whatever a broken file makes the filters compute: the same, and no crash"""
        rnd = random.Random(5)
        with open(self.encode("d", 24, 20000, ["-l", "32", "-b", "4096"]), "rb") as f:
            good = f.read()
        for k in range(60):
            bad = bytearray(good)
            for _ in range(rnd.randrange(1, 6)):
                bad[rnd.randrange(60, len(bad))] = rnd.randrange(256)
            path = os.path.join(self.tmp.name, "bad.flac")
            with open(path, "wb") as f:
                f.write(bad)
            self.same(path, f"damaged file {k}")


if __name__ == "__main__":
    unittest.main()
