# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The audio clock table (soc/rknanod/clk/clk.c): callers compute the I2S divider as the returned clock / (64 * rate). It
has to come out exact and even, or LRCK runs at a multiple of the rate (M-202), and the PLL settings have to make the
clock the row names."""
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUTDIV = {3: 5, 9: 3, 10: 6}                     # PLLCFG4 code: divider


class AudioClock(unittest.TestCase):
    def test_rows(self):
        with open(os.path.join(ROOT, "soc/rknanod/clk/clk.c"), encoding="utf-8") as f:
            src = f.read()
        div = int(re.search(r"#define I2S1_CRU_DIV (\d+)u", src).group(1))
        rows = re.findall(r"\{ (\d+)u, (\d+)u, 0x(\w+)u, 0x(\w+)u, 0x(\w+)u, 0x(\w+)u \}", src)
        self.assertEqual([int(r[0]) for r in rows], [44100, 48000, 88200, 96000, 176400, 192000])
        for fs, hz, low, high, pre, out in rows:
            fs, hz, low, high, pre, out = int(fs), int(hz), int(low, 16), int(high, 16), int(pre, 16), int(out, 16)
            with self.subTest(fs=fs):
                mclk = hz // div
                self.assertEqual(hz % div, 0)
                self.assertEqual(mclk % (64 * fs), 0)
                self.assertEqual(mclk // (64 * fs) % 2, 0)
                real = 24e6 * (high << 3 | low) / pre / OUTDIV[out]
                self.assertLess(abs(real / hz - 1), 100e-6)


if __name__ == "__main__":
    unittest.main()
