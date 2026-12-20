# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The EQ (M12a) on the host, under ASan + UBSan: services/player/eqcoef.c (fixed-point coefficients on core A)
against the Audio EQ Cookbook formulas in floating point, coreb/exec/peq.c (the biquads core B runs): the measured
gain of a sine equals the filter's response, an inactive EQ leaves the samples bit-exact, and full-scale square waves
through ten +12 dB bands neither overflow nor upset the sanitizers."""
import cmath
import math
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")
PEAK, LOW, HIGH = 0, 1, 2


def cookbook(t, f0, g10, q100, fs):
    """the Cookbook's biquad, normalised by a0: (b0, b1, b2, a1, a2)"""
    A = 10 ** (g10 / 10 / 40)
    w0 = 2 * math.pi * f0 / fs
    c, s = math.cos(w0), math.sin(w0)
    if t == PEAK:
        al = s / (2 * q100 / 100)
        b, a = (1 + al * A, -2 * c, 1 - al * A), (1 + al / A, -2 * c, 1 - al / A)
    else:
        al = s / 2 * math.sqrt(2)
        sa = 2 * math.sqrt(A) * al
        if t == LOW:
            b = (A * ((A + 1) - (A - 1) * c + sa), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sa))
            a = ((A + 1) + (A - 1) * c + sa, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sa)
        else:
            b = (A * ((A + 1) + (A - 1) * c + sa), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sa))
            a = ((A + 1) - (A - 1) * c + sa, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sa)
    return tuple(x / a[0] for x in (*b, a[1], a[2]))


def response_db(coefs, f, fs):
    z = cmath.exp(-1j * 2 * math.pi * f / fs)
    h = 1
    for b0, b1, b2, a1, a2 in coefs:
        h *= (b0 + b1 * z + b2 * z * z) / (1 + a1 * z + a2 * z * z)
    return 20 * math.log10(abs(h))


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class PeqHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="munix-peq-")
        cls.exe = os.path.join(cls.tmp, "test_peq")
        subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Icoreb/include", "-Iservices/player/include",
                        "coreb/exec/peq.c", "services/player/eqcoef.c", "tests/host/test_peq.c", "-lm", "-o", cls.exe],
                       cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_(self, *args):
        r = subprocess.run([self.exe, *[str(a) for a in args]], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.split()

    BANDS = [(PEAK, 1000, 60, 100), (PEAK, 31, 120, 70), (PEAK, 18000, -120, 300), (PEAK, 441, 60, 100),
             (LOW, 100, 60, 0), (LOW, 20, -90, 0), (HIGH, 8000, 45, 0), (HIGH, 15000, -120, 0), (PEAK, 50, 120, 2000)]

    def test_coefficients_match_float(self):
        for fs in (44100, 48000, 96000, 192000):
            for t, f0, g, q in self.BANDS:
                got = [int(x) / 2 ** 28 for x in self.run_("coef", t, f0, g, q or 70, fs)]
                want = cookbook(t, f0, g, q or 70, fs)
                for k, (a, b) in enumerate(zip(got, want)):
                    # a Q28 step is 3.7e-9; a few of them from the rounded sums before the division
                    self.assertAlmostEqual(a, b, delta=3e-8, msg=f"fs {fs} band {(t, f0, g, q)} coef {k}")

    def test_measured_gain(self):
        fs = 44100
        for t, f0, g, q in self.BANDS[:8]:
            want = response_db([cookbook(t, f0, g, q or 70, fs)], 1000, fs)
            l, r = (float(x) for x in self.run_("gain", fs, 1000, 0, t, f0, g, q or 70))
            self.assertAlmostEqual(l, want, delta=0.02, msg=f"{(t, f0, g, q)}")
            self.assertAlmostEqual(r, want, delta=0.02)
        # at the centre: a +6 dB peak gives +6 dB; with a -6 dB preamp, 0 dB
        self.assertAlmostEqual(float(self.run_("gain", fs, 441, 0, PEAK, 441, 60, 100)[0]), 6.0, delta=0.02)
        self.assertAlmostEqual(float(self.run_("gain", fs, 441, -60, PEAK, 441, 60, 100)[0]), 0.0, delta=0.02)
        # three bands together, at 192 kHz
        bands = [(LOW, 100, 60, 70), (PEAK, 2000, -40, 200), (HIGH, 10000, 30, 70)]
        want = response_db([cookbook(*b, 192000) for b in bands], 3000, 192000)
        got = float(self.run_("gain", 192000, 3000, 0, *[x for b in bands for x in b])[0])
        self.assertAlmostEqual(got, want, delta=0.02)

    def test_refused(self):
        self.assertEqual(self.run_("coef", PEAK, 25000, 60, 100, 48000), ["err"])      # above fs / 2
        self.assertEqual(self.run_("coef", PEAK, 1000, 130, 100, 48000), ["err"])      # beyond +12 dB
        self.assertEqual(self.run_("coef", PEAK, 1000, 60, 5, 48000), ["err"])         # Q too small
        self.assertEqual(self.run_("coef", 3, 1000, 60, 100, 48000), ["err"])          # no such type

    def test_bypass_is_bit_exact(self):
        self.assertEqual(self.run_("bypass"), ["same"])

    def test_stress(self):
        out = self.run_("stress")
        self.assertEqual(out[0], "max")
        self.assertLessEqual(int(out[1]), 2 ** 31)            # saturated, never wrapped


if __name__ == "__main__":
    unittest.main()
