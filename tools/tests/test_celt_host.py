# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The CELT decoder (coreb/modules/opus/celt_*.c, written from RFC 6716's prose, RFC 8251 and MUNIX specs opus_celt.md)
on the host, under ASan + UBSan, through tests/host/test_celt.c:

* the generated tables are current (celt_gen_tables.py's output equals celt_tables_gen.h);
* V(n, k) (closed forms and table) and the codeword decoder against § 4.3.4.2's recursion, row by row;
* the codebook costs against V(N, K) computed here from § 4.3.4.2's recursion (opus_celt.md A1), and A3's lambda
  and l against their formulas, B2's e8 and sequency orders against their rules;
* the fixed-point helpers against libm, the IMDCT against S1's direct cosine sum (every block size), the
  post-filter's comb and cross-fade against S2's per-sample formula;
* random packets and corrupted vector packets never trip the sanitizers;
* with OPUS_VECTORS (the RFC 8251 vector directory): the final range of every CELT packet of vectors 01, 07, 08, 09,
  10 and 11 equals the stored one (opus_celt.md M, the proof of every [parse] step), and the PCM of 01, 07 and 11 at
  48 kHz stereo against both testvectorNN.dec (phase flag applied) and testvectorNNm.dec (not applied, RFC 8251
  § 10): whole-file and worst-20-ms-window SNR at least 48 dB (the pass level), whole-file at least 70 dB (the aim).
"""
import math
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OPUS = os.path.join(ROOT, "coreb", "modules", "opus")
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def vectors():
    d = os.environ.get("OPUS_VECTORS")
    return d if d and os.path.isdir(d) else None


def pvq_count(n, k):
    """V(N, K): V(N, K) = V(N-1, K) + V(N, K-1) + V(N-1, K-1), V(N, 0) = 1, V(0, K > 0) = 0 (§ 4.3.4.2)"""
    row = [1] + [0] * k
    for _ in range(n):
        new = [1] + [0] * k
        for j in range(1, k + 1):
            new[j] = row[j] + new[j - 1] + row[j - 1]
        row = new
    return row[k]


def pulses(q):
    return q if q < 8 else (8 + q % 8) << (q // 8 - 1)


class CeltHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CC:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_celt")
        subprocess.run([CC, "-std=c11", "-D_DEFAULT_SOURCE", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Icoreb/modules/opus",
                        "-Ithird_party/rfc6716-celt-tables",
                        "tests/host/test_celt.c", "-lm", "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_mode(self, *args, timeout=300):
        r = subprocess.run([self.exe, *args], capture_output=True, text=True, timeout=timeout)
        self.assertEqual(r.returncode, 0, (args, r.stdout[-2000:], r.stderr[-3000:]))
        return r.stdout

    def test_generated_tables_are_current(self):
        r = subprocess.run([sys.executable, "-I", "celt_gen_tables.py"], cwd=OPUS, capture_output=True, text=True,
                           check=True)
        with open(os.path.join(OPUS, "celt_tables_gen.h")) as f:
            self.assertEqual(f.read(), r.stdout, "run celt_gen_tables.py > celt_tables_gen.h")

    def test_costs_against_codebook_sizes(self):
        sizes = set()
        for w in (1, 2, 4, 6, 8, 12, 18, 22):
            for j in range(5):
                if (w << j) // 2:
                    sizes.add((w << j) // 2)
        rows = {}
        for ln in self.run_mode("costs").split("\n"):
            if ln.strip():
                v = [int(x) for x in ln.split()]
                rows[v[0]] = (v[1], v[2:])
        self.assertEqual(set(rows), sizes)
        for n, (qmax, costs) in rows.items():
            want_qmax = max(q for q in range(41) if pvq_count(n, pulses(q)) < 1 << 32)
            self.assertEqual(qmax, want_qmax, n)
            self.assertEqual(costs[0], 0)
            for q in range(1, qmax + 1):
                v = pvq_count(n, pulses(q))
                want = 8 if n == 1 else math.ceil(8 * math.log2(v) - 1e-12)
                if (n, q) == (11, 9):
                    want += 1                    # A1: the format's one exception
                self.assertEqual(costs[q], want, (n, q))

    def test_log_tables_against_their_formulas(self):
        lam, ell = [[int(x) for x in ln.split()] for ln in self.run_mode("logs").strip().split("\n")]
        widths = [1] * 8 + [2] * 4 + [4] * 3 + [6] * 2 + [8, 12, 18, 22]
        # ceil(8 log2 x) exactly: the smallest c with 2^c >= x^8
        self.assertEqual(lam, [(x ** 8 - 1).bit_length() for x in range(1, 25)])
        self.assertEqual(ell, [(w ** 8 - 1).bit_length() for w in widths])

    def test_angle_tables_against_their_rules(self):
        lines = [[int(x) for x in ln.split()] for ln in self.run_mode("angles").strip().split("\n")]
        # e8[k] = floor(16384 2^(k/8)): v^8 <= 16384^8 2^k < (v + 1)^8
        for k, v in enumerate(lines[0]):
            self.assertTrue(v ** 8 <= 16384 ** 8 * 2 ** k < (v + 1) ** 8, (k, v))
        self.assertEqual(len(lines[0]), 8)
        # ord(k) = s - 1 - (sign changes along row k of the Hadamard matrix, entry j = (-1)^popcount(k AND j))
        for s, got in zip((2, 4, 8, 16), lines[1:]):
            want = []
            for k in range(s):
                row = [(-1) ** bin(k & j).count("1") for j in range(s)]
                want.append(s - 1 - sum(1 for j in range(s - 1) if row[j] != row[j + 1]))
            self.assertEqual(got, want, s)

    def test_pvq_codewords_against_the_recursion(self):
        self.assertIn("pvq ok", self.run_mode("pvq"))

    def test_fixed_point_helpers(self):
        self.assertIn("tab maxrel", self.run_mode("tables"))

    def test_imdct_against_the_direct_sum(self):
        out = self.run_mode("imdct")
        self.assertEqual(out.count("imdct "), 4, out)

    def test_postfilter_against_the_direct_formula(self):
        self.assertIn("pf maxerr", self.run_mode("postfilter"))

    def test_random_packets(self):
        for seed in (1, 2, 3):
            self.assertIn("fuzz ok", self.run_mode("fuzz", str(seed), "20000"))

    def test_corrupted_vector_packets(self):
        d = vectors()
        if not d:
            self.skipTest("OPUS_VECTORS not set")
        for k, seed in (("01", 1), ("07", 2), ("11", 3), ("10", 4)):
            self.assertIn("fuzz ok", self.run_mode("fuzzvec", os.path.join(d, "testvector%s.bit" % k), str(seed)))

    def test_final_range_of_every_celt_packet(self):
        d = vectors()
        if not d:
            self.skipTest("OPUS_VECTORS not set")
        for k in ("01", "07", "08", "09", "10", "11"):
            last = self.run_mode("range", os.path.join(d, "testvector%s.bit" % k)).strip().split("\n")[-1].split()
            celt, mismatch = int(last[1]), int(last[5])
            self.assertGreater(celt, 500, k)
            self.assertEqual(mismatch, 0, (k, last))
            if k in ("01", "07", "11"):
                self.assertEqual(int(last[3]), 0, "vector %s is CELT only" % k)

    def test_pcm_against_the_reference_outputs(self):
        d = vectors()
        if not d:
            self.skipTest("OPUS_VECTORS not set")
        for k in ("01", "07", "11"):
            for suffix, phase in (("", "1"), ("m", "0")):
                ref = os.path.join(d, "testvector%s%s.dec" % (k, suffix))
                v = self.run_mode("pcm", os.path.join(d, "testvector%s.bit" % k), ref, phase).split()
                whole, worst, ours, theirs = float(v[1]), float(v[2]), int(v[6]), int(v[7])
                print("testvector%s%s.dec: whole %.2f dB, worst window %.2f dB" % (k, suffix, whole, worst))
                self.assertEqual(ours, theirs, k)
                self.assertGreaterEqual(whole, 48.0, (k, suffix, v))
                self.assertGreaterEqual(worst, 48.0, (k, suffix, v))
                self.assertGreaterEqual(whole, 70.0, (k, suffix, v))


if __name__ == "__main__":
    unittest.main()
