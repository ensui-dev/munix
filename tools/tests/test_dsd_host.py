# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The DSD module (coreb/modules/dsd) on the host.

tests/host/dsdgen.c writes DSF / DSDIFF files from a second-order delta-sigma modulator (a tone per channel) and the
raw bit streams; tests/host/dsdref.c computes the same filter chain tap by tap in double precision. Checked:
  * the module's output equals the reference within a few LSB of int32 (the byte tables, the half-band folding, the
    history kept across decode calls and the delay all match the direct definition), for DSF with either bit order,
    DSDIFF, mono and stereo, DSD64, DSD128 and the 48 kHz family;
  * rate, channels, frame count; each channel's tone at its frequency and level;
  * a seek gives exactly the samples of a straight decode from the requested frame;
  * gapless (module ABI 1.3): a stream cut into two files, decoded one after the other with "continues", gives exactly
    the samples of the whole, also when the parts differ in container and bit order (DSF LSB first + DSDIFF);
    told "does not continue", the second part starts from silence and differs right after the join;
  * DSD256, DST compression and broken headers are refused; cut and damaged files end without a crash
    (AddressSanitizer / UBSan when available);
  * the committed dsd_coef.h is what tools/dsdfilt.py generates.
"""
import math
import os
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
WARN = ["-std=c11", "-fwrapv", "-Wall", "-Wextra", "-Werror", "-O1", "-g"]
SAN = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")


def build(out, srcs, extra=(), san=True):
    base = [CC] + WARN + ["-Icoreb/include", "-Icoreb/modules/dsd"] + list(srcs) + ["-o", out] + list(extra)
    if san:
        r = subprocess.run(base[:1] + SAN + base[1:], cwd=ROOT, capture_output=True, text=True)
        if r.returncode == 0:
            return
    r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
    if r.returncode:
        raise AssertionError(r.stderr)


def ints(path):
    with open(path, "rb") as f:
        b = f.read()
    return list(struct.unpack("<%di" % (len(b) // 4), b))


REV = bytes(int("{:08b}".format(b)[::-1], 2) for b in range(256))


def write_dsf(path, chans, rate, lsb=True):
    """chans: per channel, bytes in time order MSB first"""
    blk, ch, n = 4096, len(chans), len(chans[0])
    groups = (n + blk - 1) // blk
    data = bytearray()
    for g in range(groups):
        for c in chans:
            part = c[g * blk:(g + 1) * blk].ljust(blk, b"\0")
            data += part.translate(REV) if lsb else part
    hdr = b"DSD " + struct.pack("<QQQ", 28, 28 + 52 + 12 + len(data), 0)
    hdr += b"fmt " + struct.pack("<QIIIIIIQII", 52, 1, 0, 2 if ch == 2 else 1, ch, rate, 1 if lsb else 8, n * 8, blk, 0)
    hdr += b"data" + struct.pack("<Q", 12 + len(data))
    with open(path, "wb") as f:
        f.write(hdr + data)


def write_dff(path, chans, rate):
    ch, n = len(chans), len(chans[0])
    snd = bytes(b for i in range(n) for c in chans for b in (c[i],))
    chnl = struct.pack(">H", ch) + b"".join(b"SLFT" if i == 0 and ch == 2 else b"SRGT" if ch == 2 else b"C   "
                                          for i in range(ch))
    props = b"SND " + b"FS  " + struct.pack(">QI", 4, rate) + b"CHNL" + struct.pack(">Q", len(chnl)) + chnl + \
        b"CMPR" + struct.pack(">Q", 4 + 1 + 14) + b"DSD " + bytes([14]) + b"not compressed" + b"\0"
    body = b"DSD " + b"FVER" + struct.pack(">QI", 4, 0x01050000) + b"PROP" + struct.pack(">Q", len(props)) + props
    body += b"DSD " + struct.pack(">Q", len(snd)) + snd + (b"\0" if len(snd) & 1 else b"")
    with open(path, "wb") as f:
        f.write(b"FRM8" + struct.pack(">Q", len(body)) + body)


def goertzel(x, f, fs):
    w = 2 * math.pi * f / fs
    c = 2 * math.cos(w)
    s1 = s2 = 0.0
    for v in x:
        s1, s2 = v + c * s1 - s2, s1
    p = s1 * s1 + s2 * s2 - c * s1 * s2
    return 2 * math.sqrt(max(p, 0.0)) / len(x)


@unittest.skipUnless(CC, "needs a host C compiler")
class DsdHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        t = cls.tmp.name
        cls.mod = os.path.join(t, "test_dsd")
        cls.gen = os.path.join(t, "dsdgen")
        cls.ref = os.path.join(t, "dsdref")
        build(cls.mod, ["coreb/modules/dsd/dsd.c", "tests/host/test_module.c"])
        build(cls.gen, ["tests/host/dsdgen.c"], ["-lm"], san=False)
        build(cls.ref, ["tests/host/dsdref.c"], ["-lm"], san=False)
        cls.n = 0

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def make(self, kind, mult, ch, secs, f0=1000.0, amp=0.5, bits=1):
        DsdHost.n += 1
        p = os.path.join(self.tmp.name, "t%d.%s" % (DsdHost.n, kind))
        r = subprocess.run([self.gen, p, kind, str(mult), str(ch), str(secs), str(f0), str(amp), str(bits)],
                           capture_output=True, text=True, check=True)
        return p, int(r.stdout)

    def decode(self, path, seek=None, count=None):
        out = path + ".raw"
        args = [self.mod, path, out] + ([str(seek), str(count)] if seek is not None else [])
        r = subprocess.run(args, capture_output=True, text=True, timeout=120, env=ENV)
        return r.returncode, r.stdout.split(), (ints(out) if r.returncode == 0 else [])

    def test_matches_reference(self):
        cases = [("dsf", 1, 2, 1), ("dsf", 1, 1, 8), ("dff", 1, 2, 8), ("dff", 2, 2, 8), ("dsf", 2, 1, 1),
                 ("dsf", 48, 2, 8), ("dff", 1, 1, 8)]
        for kind, mult, ch, bits in cases:
            with self.subTest(kind=kind, mult=mult, ch=ch, bits=bits):
                p, nbits = self.make(kind, mult, ch, 0.12, 1000.0, 0.5, bits)
                rc, head, pcm = self.decode(p)
                self.assertEqual(rc, 0, head)
                m = 1 if mult == 48 else mult
                rate, chans, _, frames, _ = map(int, head)
                self.assertEqual(rate, 96000 if mult == 48 else 88200)
                self.assertEqual(chans, ch)
                self.assertEqual(frames, (nbits // 8) // (4 * m))
                self.assertEqual(len(pcm), frames * ch)
                refp = p + ".ref"
                subprocess.run([self.ref, p + ".bits", refp, str(ch), str(m), str(frames)], check=True)
                ref = ints(refp)
                worst = max(abs(a - b) for a, b in zip(pcm, ref))
                self.assertLessEqual(worst, 64, "max |module - reference| = %d" % worst)

    def test_tone_level_and_channels(self):
        p, _ = self.make("dsf", 1, 2, 0.3, 1000.0, 0.5, 1)
        rc, head, pcm = self.decode(p)
        self.assertEqual(rc, 0)
        fs = 88200
        for c, f in ((0, 1000.0), (1, 1500.0)):
            x = [v / 2147483648.0 for v in pcm[c::2][4410:4410 + 17640]]     # 0.2 s, whole periods of both
            a = goertzel(x, f, fs)
            self.assertAlmostEqual(20 * math.log10(a / 0.5), 0.0, delta=0.05)
            other = goertzel(x, 1500.0 if c == 0 else 1000.0, fs)
            self.assertLess(20 * math.log10(max(other, 1e-12) / a), -80.0)

    def test_seek_is_exact(self):
        for kind, mult in (("dsf", 1), ("dff", 1), ("dsf", 2)):
            p, _ = self.make(kind, mult, 2, 0.15, 700.0, 0.4, 8)
            rc, head, full = self.decode(p)
            self.assertEqual(rc, 0)
            frames = int(head[3])
            for target in (0, 5, 47, 48, 1000, 2049, frames - 300, frames - 1):
                with self.subTest(kind=kind, mult=mult, target=target):
                    rc, head, part = self.decode(p, target, 256)
                    self.assertEqual(rc, 0, head)
                    self.assertEqual(int(head[4]), target)
                    want = full[target * 2:(target + 256) * 2]
                    self.assertEqual(part, want)

    def test_long_dsf(self):
        """A DSF's length is in samples of one bit: above 2^32 after 25 minutes of DSD64 (M-170)"""
        rnd = random.Random(5)
        part = bytes(rnd.choice((0x69, 0x96, 0xA5, 0x5A)) for _ in range(3 * 4096))
        short = os.path.join(self.tmp.name, "short.dsf")
        write_dsf(short, [part], 2822400)
        with open(short, "rb") as f:
            head, data = bytearray(f.read(92)), f.read()
        groups, at = 243000, 242000                 # 47 minutes, mono; the sound lies at 46:49
        head[12:20] = struct.pack("<Q", 92 + groups * 4096)
        head[64:72] = struct.pack("<Q", groups * 4096 * 8)
        head[84:92] = struct.pack("<Q", 12 + groups * 4096)
        long = os.path.join(self.tmp.name, "long.dsf")
        with open(long, "wb") as f:                 # (sparse)
            f.write(head)
            f.seek(92 + at * 4096)
            f.write(data)
            f.truncate(92 + groups * 4096)
        _, head, want = self.decode(short, 1500, 256)
        rc, got_head, got = self.decode(long, at * 1024 + 1500, 256)
        self.assertEqual(rc, 0, got_head)
        self.assertEqual(int(got_head[3]), groups * 1024)
        self.assertEqual(int(got_head[4]), at * 1024 + 1500)
        self.assertTrue(any(want))
        self.assertEqual(got, want)

    def chain(self, mode, out, *files):
        r = subprocess.run([self.mod, mode, out] + list(files), capture_output=True, text=True, timeout=120, env=ENV)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return ints(out)

    def test_gapless_chain(self):
        for mult in (1, 2):
            with self.subTest(mult=mult):
                p, nbits = self.make("dff", mult, 2, 0.1, 997.0, 0.5, 8)
                with open(p + ".bits", "rb") as f:
                    raw = f.read()
                n = len(raw) // 2
                chans = [raw[:n], raw[n:]]
                frame = 4 * mult                                   # bytes per output frame and channel
                k = (n // 2) // frame * frame + 7 * frame          # the join, on a frame boundary
                rate = 2822400 * mult
                whole, a, b = (os.path.join(self.tmp.name, "g%d_%s" % (mult, x)) for x in ("w.dff", "a.dsf", "b.dff"))
                write_dff(whole, chans, rate)
                write_dsf(a, [c[:k] for c in chans], rate, lsb=True)
                write_dff(b, [c[k:] for c in chans], rate)
                rc, head, ref = self.decode(whole)
                self.assertEqual(rc, 0, head)
                got = self.chain("--chain", whole + ".chain", a, b)
                self.assertEqual(len(got), len(ref))
                self.assertEqual(got, ref)                         # sample-exact across the join
                cut = self.chain("--cut", whole + ".cut", a, b)
                j = (k // frame) * 2                               # first sample of the second part
                self.assertEqual(cut[:j], ref[:j])
                self.assertNotEqual(cut[j:j + 40], ref[j:j + 40])  # from silence: differs right after the join

    def test_refused(self):
        p, _ = self.make("dsf", 4, 2, 0.01)
        rc, head, _ = self.decode(p)
        self.assertEqual((rc, head), (6, ["open", "-1"]))         # DSD256: COREB_DEC_EFORMAT
        p, _ = self.make("dff", 1, 2, 0.01)
        with open(p, "rb") as f:
            b = bytearray(f.read())
        i = b.find(b"CMPR")
        b[i + 12:i + 16] = b"DST "
        q = p + ".dst"
        with open(q, "wb") as f:
            f.write(b)
        rc, head, _ = self.decode(q)
        self.assertEqual((rc, head), (6, ["open", "-1"]))

    def test_damaged(self):
        rnd = random.Random(7)
        for kind in ("dsf", "dff"):
            p, _ = self.make(kind, 1, 2, 0.05)
            with open(p, "rb") as f:
                good = f.read()
            for i in range(60):
                b = bytearray(good)
                if i % 3 == 0:
                    b = b[:rnd.randrange(1, len(b))]                  # cut anywhere
                else:
                    for _ in range(1 + i % 5):
                        k = rnd.randrange(0, min(len(b), 200))       # mostly the headers
                        b[k] = rnd.randrange(256)
                q = p + ".bad%d" % i
                with open(q, "wb") as f:
                    f.write(b)
                rc, head, _ = self.decode(q)
                self.assertIn(rc, (0, 5, 6), (kind, i, head))

    def test_coefficients_up_to_date(self):
        r = subprocess.run(["python3", "-I", "tools/dsdfilt.py", "--check"], cwd=ROOT, capture_output=True,
                           text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
