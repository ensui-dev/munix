# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The Opus range decoder (coreb/modules/opus/opus_ec.c) against a range ENCODER written here from RFC 6716 § 5.1's
prose (with the verified erratum 4853: § 5.1.1's rng update for fl = 0 is rng - rng/ft * (ft - fh), as the decoder's).
Random frames of every kind of symbol (general, power-of-two totals, binary, icdf tables, raw bits, uniform integers
of up to 32 bits) are encoded; the decoder must give back every symbol and finish with the encoder's final rng (the
check § 5.1 names). The fast binary and table methods are also run against the general method on the same frames.
ec_tell must equal ceil(ec_tell_frac / 8) after every symbol (§ 4.1.6), and never shrink. Under ASan + UBSan."""
import os
import random
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def ilog(x):
    return x.bit_length()


class Encoder:
    """RFC 6716 § 5.1, the prose: state (val, rng, rem, ext), carry propagation, raw bits from the end, § 5.1.5"""
    def __init__(self):
        self.val, self.rng, self.rem, self.ext = 0, 1 << 31, -1, 0
        self.nbits = 33                          # § 4.1.6 / § 5.1.6: so ec_tell is 1 at the start
        self.out = bytearray()
        self.raw = []                            # raw bits in order written (each a list of bits, LSB first)

    def carry_out(self, c):                      # § 5.1.1.2
        if c == 255:
            self.ext += 1
            return
        b = c >> 8
        if self.rem != -1:
            self.out.append((self.rem + b) & 0xFF)
        if self.ext:
            self.out += bytes([0 if b else 255] * self.ext)
            self.ext = 0
        self.rem = c & 255

    def normalize(self):                         # § 5.1.1.1
        while self.rng <= 1 << 23:
            self.carry_out(self.val >> 23)
            self.val = (self.val << 8) & 0x7FFFFFFF
            self.rng <<= 8
            self.nbits += 8

    def encode(self, fl, fh, ft):                # § 5.1.1 (+ erratum 4853)
        r = self.rng // ft
        if fl > 0:
            self.val += self.rng - r * (ft - fl)
            self.rng = r * (fh - fl)
        else:
            self.rng -= r * (ft - fh)
        self.normalize()

    def bits(self, v, n):                        # § 5.1.3
        self.raw += [(v >> i) & 1 for i in range(n)]
        self.nbits += n

    def tell_frac(self):                         # § 4.1.6.2, the same in the encoder (§ 5.1.6)
        lg = ilog(self.rng)
        r = self.rng >> (lg - 16)
        for _ in range(3):
            r = (r * r) >> 15
            b = r >> 16
            lg = 2 * lg + b
            if b:
                r >>= 1
        return self.nbits * 8 - lg

    def tell(self):
        return self.nbits - ilog(self.rng)

    def uint(self, t, ft):                       # § 5.1.4
        ftb = ilog(ft - 1)
        if ftb <= 8:
            self.encode(t, t + 1, ft)
        else:
            s = ftb - 8
            self.encode(t >> s, (t >> s) + 1, ((ft - 1) >> s) + 1)
            self.bits(t & ((1 << s) - 1), s)

    def done(self):                              # § 5.1.5
        lo, hi = self.val, self.val + self.rng   # [lo, hi)
        end, b = lo, 0
        for bb in range(32, -1, -1):             # the most trailing zero bits that still fit
            m = (1 << bb) - 1
            e = (lo + m) & ~m
            if e + m < hi and e + m >= lo and e >= lo:
                end, b = e, bb
                break
        while end:
            self.carry_out(end >> 23)
            end = (end << 8) & 0x7FFFFFFF
        if (self.rem not in (0, -1)) or self.ext > 0:
            self.carry_out(0)
        nraw = (len(self.raw) + 7) // 8
        rawb = bytearray(nraw)
        for i, bit in enumerate(self.raw):
            rawb[i // 8] |= bit << (i % 8)
        # the frame: as many bytes as the bits used (ec_tell, which keeps room to terminate: § 4.1.6), the range coder
        # bytes, zero padding, then the raw bytes reversed; the last coder byte ORs with the first raw byte when they
        # meet (§ 5.1.5)
        size = max(-(-self.tell() // 8), 1)
        assert len(self.out) + nraw <= size + 1, (len(self.out), nraw, size)
        frame = bytearray(size)
        frame[:len(self.out)] = self.out
        for i, v in enumerate(rawb):
            frame[size - 1 - i] |= v
        return bytes(frame), self.rng


def random_frame(rnd, n):
    """n random symbols: (kind, params, value) for the decoder's ops, encoded as they go"""
    enc = Encoder()
    ops = []
    for _ in range(n):
        kind = rnd.choice("sbliru")
        if kind == "s":
            ft = rnd.randint(1, 65535)
            # a random partition of ft: pick symbol k's range
            cuts = sorted(rnd.sample(range(1, ft), min(ft - 1, rnd.randint(0, 6)))) if ft > 1 else []
            edges = [0] + cuts + [ft]
            k = rnd.randrange(len(edges) - 1)
            fl, fh = edges[k], edges[k + 1]
            enc.encode(fl, fh, ft)
            ops.append(("s %d %d %d" % (fl, fh, ft), ("range", fl, fh)))
        elif kind == "b":
            ftb = rnd.randint(1, 15)
            ft = 1 << ftb
            a, c = sorted(rnd.sample(range(ft + 1), 2))
            enc.encode(a, c, ft)
            ops.append(("b %d %d %d" % (a, c, ftb), ("range", a, c)))
        elif kind == "l":
            logp = rnd.randint(1, 15)
            bit = rnd.random() < 0.3
            ft = 1 << logp
            if bit:
                enc.encode(ft - 1, ft, ft)
            else:
                enc.encode(0, ft - 1, ft)
            ops.append(("l %d" % logp, ("eq", int(bit))))
        elif kind == "i":
            ftb = rnd.randint(1, 8)
            ft = 1 << ftb
            nsym = rnd.randint(1, min(ft, 12))
            cuts = sorted(rnd.sample(range(1, ft), nsym - 1)) if nsym > 1 else []
            fh = cuts + [ft]
            icdf = [ft - x for x in fh]          # ends with 0
            k = rnd.randrange(nsym)
            fl = 0 if k == 0 else fh[k - 1]
            enc.encode(fl, fh[k], ft)
            ops.append(("i %d %s" % (ftb, " ".join(map(str, icdf))), ("eq", k)))
        elif kind == "r":
            nb = rnd.randint(0, 25)
            v = rnd.getrandbits(nb) if nb else 0
            enc.bits(v, nb)
            ops.append(("r %d" % nb, ("eq", v)))
        else:
            ft = rnd.choice([rnd.randint(2, 300), rnd.randint(2, 1 << 20), rnd.randint(2, (1 << 32) - 1)])
            t = rnd.randrange(ft)
            enc.uint(t, ft)
            ops.append(("u %d" % ft, ("eq", t)))
        ops[-1] = ops[-1] + ((enc.tell(), enc.tell_frac()),)
    frame, rng = enc.done()
    return frame, ops, rng


class OpusEcHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CC:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_opus_ec")
        subprocess.run([CC, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Icoreb/modules/opus", "coreb/modules/opus/opus_ec.c",
                        "tests/host/test_opus_ec.c", "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def decode(self, frame, ops):
        fp = os.path.join(self.tmp.name, "f.bin")
        op = os.path.join(self.tmp.name, "o.txt")
        with open(fp, "wb") as f:
            f.write(frame)
        with open(op, "w") as f:
            f.write("".join(o[0] + "\n" for o in ops))
        r = subprocess.run([self.exe, fp, op], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        lines = r.stdout.split("\n")
        rows = [tuple(int(x) for x in ln.split()) for ln in lines[:len(ops)]]
        tail = lines[len(ops)].split()
        return rows, int(tail[1]), int(tail[3])

    def check(self, frame, ops, rng):
        rows, drng, err = self.decode(frame, ops)
        last = 0
        for (o, (how, *want), (etell, efrac)), (got, tell, frac) in zip(ops, rows):
            if how == "range":
                fl, fh = want
                self.assertTrue(fl <= got < fh, (o, got, fl, fh))
            else:
                self.assertEqual(got, want[0], o)
            self.assertEqual((tell, frac), (etell, efrac), o)  # the encoder's bit counts (§ 5.1.6)
            self.assertEqual(tell, -(-frac // 8), o)          # ec_tell = ceil(ec_tell_frac / 8)
            self.assertGreaterEqual(frac, last, o)
            last = frac
        self.assertEqual(drng, rng)                            # the encoder's final rng (§ 5.1)
        self.assertEqual(err, 0)

    def test_random_frames(self):
        rnd = random.Random(6716)
        for n in [0, 1, 2, 5, 20, 100, 400] + [rnd.randint(1, 300) for _ in range(300)]:
            frame, ops, rng = random_frame(rnd, n)
            self.check(frame, ops, rng)

    def test_fast_methods_match_the_general_one(self):
        """the same frames, each binary and table symbol decoded the general way instead: same values, same rng"""
        rnd = random.Random(8251)
        for _ in range(150):
            frame, ops, rng = random_frame(rnd, rnd.randint(1, 200))
            general = []
            for o, want, tells in ops:
                f = o.split()
                if f[0] == "l":
                    logp = int(f[1]); ft = 1 << logp
                    # decoded with ec_decode_bin: a "1" is fs >= ft - 1
                    general.append(("b %d %d %d" % ((ft - 1, ft, logp) if want[1] else (0, ft - 1, logp)),
                                    ("range",) + ((ft - 1, ft) if want[1] else (0, ft - 1)), tells))
                elif f[0] == "i":
                    ftb = int(f[1]); icdf = list(map(int, f[2:])); ft = 1 << ftb; k = want[1]
                    fl = 0 if k == 0 else ft - icdf[k - 1]
                    general.append(("b %d %d %d" % (fl, ft - icdf[k], ftb), ("range", fl, ft - icdf[k]), tells))
                else:
                    general.append((o, want, tells))
            self.check(frame, general, rng)

    def test_empty_and_overread(self):
        """a frame of no bytes decodes zeros forever; raw bits past the frame are zeros (§ 4.1.2.1, § 4.1.4)"""
        rows, _, _ = self.decode(b"", [("r 25",), ("u 1000000",), ("l 1",)])
        self.assertEqual(rows[0][0], 0)


if __name__ == "__main__":
    unittest.main()
