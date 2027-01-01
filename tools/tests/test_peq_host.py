# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The EQ (M12a) on the host, under ASan + UBSan: services/eq/eqcoef.c (fixed-point coefficients on core A) against
the Audio EQ Cookbook formulas in floating point, coreb/dsp/peq/peq.c (the biquads core B runs): the measured gain of a
sine equals the filter's response, an inactive EQ leaves the samples bit-exact, and full-scale square waves through
ten +12 dB bands neither overflow nor upset the sanitizers. The DSP stage (coreb/dsp/peq/peq_stage.c, module ABI 1.4)
run through its struct coreb_dsp gives the same samples as the filter called directly, with the parameter blocks
services/eq/eq.c builds; the builder keeps to core B's time budget."""
import cmath
import math
import os
import random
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
                        "-fno-sanitize-recover=all", "-Icoreb/include", "-Iservices/eq/include",
                        "-Iservices/player/include", "-Ikernel/include", "-Iarch/armv7m/include",
                        "coreb/dsp/peq/peq.c", "coreb/dsp/peq/peq_stage.c", "services/eq/eqcoef.c", "services/eq/eq.c",
                        "tests/host/test_peq.c", "-lm", "-o", cls.exe],
                       cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_(self, *args, env=None):
        r = subprocess.run([self.exe, *[str(a) for a in args]], capture_output=True, text=True, timeout=120,
                           env=dict(os.environ, **env) if env else None)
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

    @staticmethod
    def peak_db(bands, fs):
        """the bands' summed response at its highest, 20 Hz to 20 kHz (0 at least): a fine grid and the bands' own"""
        c = [cookbook(*b, fs) for b in bands]
        fr = [20 * 1000 ** (k / 600) for k in range(601)] + [min(b[1] * m, 20000) for b in bands for m in (0.98, 1, 1.02)]
        return max([0.0] + [response_db(c, f, fs) for f in fr if 20 <= f < fs / 2])

    def test_room(self):
        """the reduction that keeps the bands' sum within full scale (M-042) against the float response"""
        rnd = random.Random(42)
        five = [(LOW, 60, 120, 70), (PEAK, 250, 120, 100), (PEAK, 1000, 120, 100), (PEAK, 4000, 120, 100),
                (HIGH, 12000, 120, 70)]
        sets = [(fs, five) for fs in (44100, 48000, 96000, 192000)]
        sets += [(192000, [(LOW, 20, 120, 70)]), (48000, [(PEAK, 1000, 120, 2000)]), (48000, [(PEAK, 1000, -120, 50)]),
                 (44100, [(PEAK, 1000, 120, 100)] * 10), (8000, [(PEAK, 3000, 60, 100)])]
        for _ in range(150):
            fs = rnd.choice((32000, 44100, 48000, 96000, 192000))
            sets.append((fs, [(rnd.randrange(3), int(20 * 700 ** rnd.random()), rnd.randrange(-120, 121),
                               int(30 * 30 ** rnd.random())) for _ in range(rnd.randrange(1, 11))]))
        worst = 0
        for fs, bands in sets:
            got = -20 * math.log10(int(self.run_("room", fs, *[x for b in bands for x in b])[0]) / 2 ** 28)
            want = self.peak_db(bands, fs)
            worst = max(worst, abs(got - want))
            self.assertAlmostEqual(got, want, delta=0.1, msg=f"fs {fs} {bands}")
        print("eq_room: %d sets, at most %.3f dB off" % (len(sets), worst))

    def test_room_used(self):
        """what core B gets: the larger of the block's preamp and the room the sum needs"""
        five = [x for f, t in ((60, LOW), (250, PEAK), (1000, PEAK), (4000, PEAK), (12000, HIGH))
                for x in (t, f, 120, 70 if t else 100)]
        five[3] = 70                                          # (Q as the band editor sends it; shelves ignore it)
        pre = lambda p, bands: -20 * math.log10(int(self.run_("budget", 48000, 100000000, 0, p, *bands)[3]) / 2 ** 28)
        self.assertAlmostEqual(pre(-120, five), 14.0, delta=0.15)      # neighbours add up
        self.assertAlmostEqual(pre(-160, five), 16.0, delta=0.01)      # the block asks for more
        # one boost, or none: the block's own preamp to the bit, as with a cut, where nothing is to be found out
        word = lambda p, *bands: self.run_("budget", 48000, 100000000, 0, p, *bands)[3]
        for p, g in ((-60, 60), (-40, 40), (-120, 120)):
            cut = word(p, PEAK, 1000, -g, 100)
            for t, f in ((LOW, 105), (HIGH, 6000), (PEAK, 1000)):
                self.assertEqual(word(p, t, f, g, 100), cut)
        self.assertEqual(word(0), str(2 ** 28))               # flat: unity
        self.assertEqual(word(0, PEAK, 1000, 0, 100), str(2 ** 28))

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

    def test_noise(self):
        """what the filter adds of its own stays far below the converter's noise, at low corners and high rates too, and
        it comes to rest after the music"""
        worst = -999.0
        for band in ((PEAK, 1000, 120, 100, 44100), (LOW, 20, 120, 70, 44100), (LOW, 100, 60, 70, 96000),
                     (LOW, 20, 120, 70, 192000), (PEAK, 60, 120, 500, 192000), (PEAK, 100, -120, 100, 192000),
                     (HIGH, 200, 120, 70, 44100), (HIGH, 8000, 120, 70, 44100)):
            db, left = self.run_("noise", *band)
            self.assertLess(float(db), -140.0, msg=f"{band}")
            self.assertEqual(left, "0", msg=f"{band}")
            worst = max(worst, float(db))
        print("the EQ's own noise: at most %.1f dBFS" % worst)

    def test_no_overflow(self):
        """munix/peq.h: a step's sum is below (the sum of the |coefficients|) * 2^58, so 32 would be the limit; every band
        is stable; and the filter's steps are the ones 128-bit arithmetic gives"""
        n, total, largest, unstable = (int(x) for x in self.run_("range"))
        self.assertGreater(n, 100000)
        self.assertLess(total, 19000)
        self.assertLess(largest, 8000)
        self.assertEqual(unstable, 0)
        samples, differ, acc = (int(x) for x in self.run_("worst"))
        self.assertGreater(samples, 1000000)
        self.assertEqual(differ, 0)
        self.assertLess(acc, 600)
        print("%d bands: |coefficients| add up to %.2f at most; the largest sum is %.3f of 2^63" % (n, total / 1000, acc / 1000))

    def test_stage_same_as_filter(self):
        # presets 441 Hz, bass + treble, ten bands, flat (identity: skipped), preamp only, mono; then three refusals
        self.assertEqual(self.run_("stage"), ["same", "0", "0", "0", "1", "0", "0", "-1", "-1", "-1", "changed", "6"])

    TEN = [LOW, 32, 40, 70, PEAK, 64, 30, 100, PEAK, 125, 20, 100, PEAK, 250, -20, 100, PEAK, 500, -30, 100,
           PEAK, 1000, 10, 100, PEAK, 2000, 20, 100, PEAK, 4000, 30, 100, PEAK, 8000, -20, 100, HIGH, 16000, 40, 70]
    PRE_M6 = round(10 ** (-6 / 20) * 2 ** 28)

    def test_block(self):
        # the PL_DSP_SET / settings-key form gives the same coefficients as eq_set; bad blocks change nothing
        self.assertEqual(self.run_("block"), ["same", "kept", "-1", "-1", "-1", "-1", "0", "8", "0", "1"])

    def test_budget(self):
        # 44.1 kHz, core B at 100 MHz: five bands fit in 30 %; the five smallest gains go (10, then four of 20)
        out = self.run_("budget", 44100, 100000000, 0, -60, *self.TEN)
        self.assertEqual(out[:3], ["5", "5", str(8 + 5 * 20)])
        self.assertLessEqual(abs(int(out[3]) - self.PRE_M6), 2)
        self.assertEqual(out[-2:], ["small", "-1"])
        ten = self.run_("budget", 44100, 200000000, 0, -60, *self.TEN)
        self.assertEqual(ten[:3], ["10", "0", str(8 + 10 * 20)])
        kept = [int(x) for x in out[4:-2]]
        self.assertEqual(kept, [int(ten[4 + i]) for i in (0, 1, 4, 7, 9)])   # the kept bands, in their order
        # DSD or Opus (heavy): no bands, and no preamp either (unity: the stream is not made quieter for nothing)
        heavy = self.run_("budget", 44100, 100000000, 1, -60, *self.TEN)
        self.assertEqual(heavy[:4], ["0", "10", "8", str(2 ** 28)])
        # the player's share for a costlier decoder (Opus: 24 %): four bands at 48 kHz, the six smallest gains left out
        opus = self.run_("budget", 48000, 100000000, 0, -60, *self.TEN, env={"PEQ_PERMILLE": "240"})
        self.assertEqual(opus[:3], ["4", "6", str(8 + 4 * 20)])
        five48 = self.run_("budget", 48000, 100000000, 0, -60, *self.TEN)      # 30 % at 48 kHz: five bands
        self.assertEqual(five48[:2], ["5", "5"])
        kept4 = [int(x) for x in opus[4:-2]]
        self.assertEqual(len(kept4), 4)
        self.assertTrue(set(kept4) <= set(int(x) for x in five48[4:-2]))   # four of those five: the largest gains
        # the bands left out for time, for the player's dsp_off: six at 24 %, none at 30 % with five chosen, ten
        # for DSD (heavy), and a band out of range (at or above fs / 2) is not counted as one
        cut = lambda *a, **k: self.run_(*a, env=dict(k, PEQ_CUT="1"))[-1]
        self.assertEqual(cut("budget", 48000, 100000000, 0, -60, *self.TEN, PEQ_PERMILLE="240"), "6")
        self.assertEqual(cut("budget", 48000, 100000000, 0, -60, *self.TEN[:5 * 4]), "0")
        self.assertEqual(cut("budget", 44100, 100000000, 1, -60, *self.TEN), "10")
        self.assertEqual(cut("budget", 44100, 100000000, 0, 0, PEAK, 25000, 60, 100), "0")
        # a share at or below the stage's fixed cost: no bands
        self.assertEqual(self.run_("budget", 48000, 100000000, 0, -60, *self.TEN, env={"PEQ_PERMILLE": "20"})[:2],
                         ["0", "10"])
        # a band at or above fs / 2 is left out; flat is unity
        self.assertEqual(self.run_("budget", 44100, 100000000, 0, 0, PEAK, 25000, 60, 100)[:4], ["0", "1", "8", str(2 ** 28)])


if __name__ == "__main__":
    unittest.main()
