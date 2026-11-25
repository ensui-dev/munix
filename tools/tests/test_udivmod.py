# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Host test of our 64-bit division helper (soc/rknanod/src/udivmod.c) against Python."""
import os, random, shutil, subprocess, tempfile, unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(ROOT, "soc", "rknanod", "src", "udivmod.c")
HARNESS = r'''
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
uint64_t munix_udivmod64(uint64_t n, uint64_t d, uint64_t *rem);
int main(void) {
    uint64_t n, d, r;
    while (scanf("%" SCNu64 " %" SCNu64, &n, &d) == 2) {
        uint64_t q = munix_udivmod64(n, d, &r);
        printf("%" PRIu64 " %" PRIu64 "\n", q, r);
    }
    return 0;
}
'''

@unittest.skipUnless(shutil.which("cc"), "no host C compiler")
class TestUdivmod(unittest.TestCase):
    def test_against_python(self):
        rnd = random.Random(1)
        M = (1 << 64) - 1
        cases = [(0, 1), (1, 1), (M, 1), (M, M), (M, 2), (1 << 63, 3), (12345, 1 << 40),
                 (0xFFFFFFFF, 0xFFFFFFFF), (1 << 32, 7), (5, 0), (0, 0)]
        for _ in range(2000):
            bits_n, bits_d = rnd.randint(1, 64), rnd.randint(1, 64)
            cases.append((rnd.getrandbits(bits_n), rnd.getrandbits(bits_d) or 1))
        with tempfile.TemporaryDirectory() as t:
            h = os.path.join(t, "h.c"); exe = os.path.join(t, "h")
            open(h, "w").write(HARNESS)
            subprocess.run(["cc", "-O2", "-o", exe, h, SRC], check=True)
            inp = "".join(f"{n} {d}\n" for n, d in cases)
            out = subprocess.run([exe], input=inp, capture_output=True, text=True, check=True).stdout.split("\n")
        for (n, d), line in zip(cases, out):
            q, r = map(int, line.split())
            if d == 0:
                self.assertEqual((q, r), (M, n))
            else:
                self.assertEqual((q, r), divmod(n, d), (n, d))

if __name__ == "__main__":
    unittest.main()
