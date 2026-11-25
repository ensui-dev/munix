# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Host tests for tools/blinkdecode.py (synthetic blink signals, no video needed)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import blinkdecode as bd  # noqa: E402

FPS = 29.0


def encode(values, nibbles):
    """Brightness samples for a value list, following docs/t0.md's timing."""
    sig = []

    def emit(level, seconds):
        sig.extend([level] * max(1, round(seconds * FPS)))

    emit(0, 3.0)
    for v, n in zip(values, nibbles):
        emit(170, 2.0)
        emit(0, 1.0)
        digits = [(v >> (4 * (n - 1 - k))) & 0xF for k in range(n)]
        for j, d in enumerate(digits):
            for _ in range(d + 1):
                emit(170, 0.15)
                emit(0, 0.25)
            emit(0, 1.0 if j < n - 1 else 0.0)
    emit(0, 4.0)
    return sig


class Decode(unittest.TestCase):
    def test_t0_values_round_trip(self):
        vals = [0x00, 0x7, 0xF8, 0x412FC230, 0x18DF, 0x030]
        nib = [n for _, n in bd.NAMES["t0"]]
        runs = bd.runs_from_signal(encode(vals, nib), FPS)
        got = bd.decode_runs(runs)
        self.assertEqual(len(got), 6)
        for v, n, g in zip(vals, nib, got):
            self.assertEqual(len(g), n)
            self.assertEqual(int(bd.fmt(g), 16), v)

    def test_cut_off_value_is_partial(self):
        nib = [4]
        sig = encode([0x18DF], nib)
        runs = bd.runs_from_signal(sig[: len(sig) // 2], FPS)
        got = bd.decode_runs(runs)
        self.assertEqual(len(got), 1)
        self.assertLess(len(got[0]), 4)

    def test_noise_before_start_is_ignored(self):
        sig = [0, 170, 0, 170, 0] + encode([0x5], [1])
        self.assertEqual(bd.decode_runs(bd.runs_from_signal(sig, FPS)), [[5]])


M2 = [n for _, n in bd.NAMES["m2"]]
BOOT1 = [0x00, 0x01, 0x2D6, 0x2DE, 0x18C, 0x1F4]
BOOT2 = [0x13, 0x02, 0x2D6, 0x2DE, 0x18C, 0x1E9]


def reset_cut(values, nibbles, keep_samples):
    """A round cut short by a reset: the first keep_samples samples, then ~1.5 s dark."""
    return encode(values, nibbles)[:keep_samples] + [0] * int(1.5 * FPS)


class Rounds(unittest.TestCase):
    def test_reset_mid_round_keeps_alignment(self):
        # boot 1: two rounds, a third cut during value #1 by the reset, then boot 2
        sig = encode(BOOT1, M2) * 2 + reset_cut(BOOT1, M2, int(5 * FPS)) + encode(BOOT2, M2) * 2
        rounds, skipped = bd.decode_rounds(bd.runs_from_signal(sig, FPS), bd.NAMES["m2"])
        boots = bd.boots_of(rounds)
        self.assertEqual([(v, n) for v, n in boots], [(BOOT1, 2), (BOOT2, 2)])

    def test_m2_checks_pass_and_fail(self):
        ok = bd.check_m2([(BOOT1, 2), (BOOT2, 4)])
        self.assertTrue(all(p for _, p in ok), ok)
        fault = bd.check_m2([(BOOT1, 2), ([0x23] + BOOT2[1:], 1)])
        self.assertFalse(all(p for _, p in fault))
        no_wd = bd.check_m2([(BOOT1, 3)])
        self.assertIn(("watchdog test observed (a boot reports record 0x13)", False), no_wd)
        slow = bd.check_m2([(BOOT1[:2] + [0x1000, 0x1000, 0x18C, 0x1F4], 1), (BOOT2, 1)])
        self.assertFalse(all(p for _, p in slow))

    def test_t0_checks(self):
        good = [0x00, 0x7, 0xF8, 0x412FC230, 0x18DF, 0x030]
        self.assertTrue(all(p for _, p in bd.check_t0([(good, 2)])))
        bad = good[:3] + [0x410FC240] + good[4:]                  # Cortex-M4 CPUID
        self.assertFalse(all(p for _, p in bd.check_t0([(bad, 1)])))


M3 = [n for _, n in bd.NAMES["m3"]]
M3_GOOD = [0x00, 0x00, 0x00, 0x0, 0x00, 0x1, 0x0, 0x02, 0x0400, 0x5DC0, 0xFFF, 0x000, 0x412FC230, 0x00, 0x17,
           0x00A0, 0x03E8, 0x0300, 0x0310, 0x01, 0x06, 0x2000]


class M3Checks(unittest.TestCase):
    def test_m3_round_trip_and_checks(self):
        runs = bd.runs_from_signal(encode(M3_GOOD, M3) * 2, FPS)
        rounds, _ = bd.decode_rounds(runs, bd.NAMES["m3"])
        boots = bd.boots_of(rounds)
        self.assertEqual(boots, [(M3_GOOD, 2)])
        ok = bd.check_m3(boots)
        self.assertTrue(all(p for _, p in ok), ok)

    def test_m3_failures(self):
        bad = list(M3_GOOD)
        bad[1] = 0x64                                   # READY timeout, core B locked up
        bad[20] = 0x03                                  # HardFault instead of UsageFault
        fails = [c for c, p in bd.check_m3([(bad, 1)]) if not p]
        self.assertEqual(len(fails), 3, fails)
        hung = list(M3_GOOD)
        hung[2], hung[4] = 0x31, 0x08                   # a boot hung filling HIGHRAM
        fails = [c for c, p in bd.check_m3([(hung, 1)]) if not p]
        self.assertEqual(len(fails), 2, fails)


if __name__ == "__main__":
    unittest.main()
