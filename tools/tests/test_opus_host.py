# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The Opus module (coreb/modules/opus/opus.c) through its entry points on the host (tests/host/test_module.c plays
the executive), under ASan + UBSan.

Test files are written here: the packets of the RFC 8251 test vectors (OPUS_VECTORS; their .bit records hold raw
Opus packets) wrapped in Ogg pages per RFC 7845 (the writer of test_ogg_host.py), with a pre-skip, end trimming and an
output gain of our choice. The vectors' .dec files are the decoded PCM, so the expected output is known exactly:
the decoded samples [pre-skip, total - trim), scaled by the gain.

* CELT-only vectors 01, 07, 11 in stereo: the exact length, every sample within 1 LSB (16-bit) of the reference;
* 11 as a mono stream (the decoder mixes the two coded channels, phase flag skipped: RFC 8251 § 10) against the mean
  of testvector11m.dec;
* output gains of -6 dB and +3.5 dB against the scaled reference;
* a stream that starts with SILK (02) or hybrid (05) packets is refused in open() (unsupported format); one that
  changes from CELT to hybrid (01 then 06) plays the CELT part exactly, then decode() reports unsupported;
* random files, damaged files (bytes changed, packets changed under valid page CRCs, files cut) never trip the
  sanitizers.
Skipped without OPUS_VECTORS, except the random-file test."""
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_ogg_host import opus_head, page, write_stream  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
OPUS = "coreb/modules/opus/"
SRCS = [OPUS + f + ".c" for f in ("opus", "opus_ogg", "ogg", "opus_ec", "opus_packet", "celt_dec", "celt_alloc",
                                  "celt_bands", "celt_mdct", "celt_fixed", "celt_tables")] + \
       ["third_party/rfc6716-celt-tables/celt_rfc_tables.c", "tests/host/test_module.c"]


def vectors():
    d = os.environ.get("OPUS_VECTORS")
    return d if d and os.path.isdir(d) else None


def read_bit(path):
    """the packets of a vector's .bit file (records: length BE32, final range BE32, the packet)"""
    with open(path, "rb") as f:
        data = f.read()
    out, i = [], 0
    while i + 8 <= len(data):
        n = struct.unpack_from(">I", data, i)[0]
        out.append(data[i + 8:i + 8 + n])
        i += 8 + n
    return out


def packet_samples(p):
    """RFC 6716 § 3.1-3.2: a packet's duration at 48 kHz from its TOC and frame count"""
    cfg = p[0] >> 3
    if cfg < 12:
        fs = (480, 960, 1920, 2880)[cfg & 3]
    elif cfg < 16:
        fs = (480, 960)[cfg & 1]
    else:
        fs = (120, 240, 480, 960)[cfg & 3]
    code = p[0] & 3
    n = 1 if code == 0 else 2 if code < 3 else p[1] & 63
    return fs * n


def oggopus(packets, channels=2, preskip=312, gain=0, trim=0, seed=1):
    """an Ogg Opus file of these packets (RFC 7845): granule = samples through each packet, the last one less trim"""
    rnd = random.Random(seed)
    tags = b"OpusTags" + struct.pack("<I", 6) + b"munixt" + struct.pack("<I", 0)
    head = opus_head(channels, preskip, gain)
    grans, total = [], 0
    for p in packets:
        total += packet_samples(p)
        grans.append(total)
    grans[-1] -= trim
    pages = [page(5, 0, 2, 0, [len(head)], head)]
    pages += write_stream(rnd, [tags], 5, [0], seq0=1, bos=False, eos=False)
    pages += write_stream(rnd, packets, 5, grans, seq0=len(pages), bos=False, eos=True)
    return b"".join(pages), total


def pcm16(path):
    with open(path, "rb") as f:
        d = f.read()
    return struct.unpack("<%dh" % (len(d) // 2), d)


class OpusModuleHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CC:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_module")
        subprocess.run([CC, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Icoreb/include", "-Icoreb/modules/opus",
                        "-Ithird_party/rfc6716-celt-tables", *SRCS, "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def decode(self, data, ok=(0,)):
        """the module's output (int32 samples) and its stdout; asserts no sanitizer report and an exit in `ok`"""
        fi, fo = os.path.join(self.tmp.name, "in.opus"), os.path.join(self.tmp.name, "out.raw")
        with open(fi, "wb") as f:
            f.write(data)
        if os.path.exists(fo):
            os.remove(fo)
        r = subprocess.run([self.exe, fi, fo], capture_output=True, text=True, timeout=300)
        self.assertNotIn("runtime error", r.stderr)
        self.assertNotIn("AddressSanitizer", r.stderr)
        self.assertIn(r.returncode, ok, (r.stdout, r.stderr[-2000:]))
        raw = b""
        if os.path.exists(fo):
            with open(fo, "rb") as f:
                raw = f.read()
        return struct.unpack("<%di" % (len(raw) // 4), raw), r.stdout, r.stderr

    def compare(self, got, want, factor=1.0):
        """got: int32 MSB-aligned; want: 16-bit reference samples; returns (max difference in LSB, SNR dB)"""
        self.assertEqual(len(got), len(want))
        sig = err = 0.0
        worst = 0.0
        for g, w in zip(got, want):
            e = g / 65536.0 - w * factor
            worst = max(worst, abs(e))
            sig += (w * factor) ** 2
            err += e * e
        return worst, (10 * math.log10(sig / err) if err else 200.0)

    def need_vectors(self):
        d = vectors()
        if not d:
            self.skipTest("OPUS_VECTORS not set")
        return d

    def test_celt_vectors_with_preskip_and_trimming(self):
        d = self.need_vectors()
        for k, preskip, trim in (("01", 312, 0), ("07", 3840, 517), ("11", 0, 959)):
            pk = read_bit(os.path.join(d, "testvector%s.bit" % k))
            data, total = oggopus(pk, 2, preskip, 0, trim, seed=int(k))
            got, out, _ = self.decode(data)
            self.assertTrue(out.startswith("48000 2 16"), out)
            ref = pcm16(os.path.join(d, "testvector%s.dec" % k))
            self.assertEqual(len(ref), 2 * total)
            worst, snr = self.compare(got, ref[2 * preskip:2 * (total - trim)])
            print("vector %s in Ogg (pre-skip %d, trim %d): max diff %.2f LSB, SNR %.1f dB" % (k, preskip, trim,
                                                                                               worst, snr))
            self.assertLessEqual(worst, 1.0)

    def test_mono_stream(self):
        d = self.need_vectors()
        pk = read_bit(os.path.join(d, "testvector11.bit"))
        data, total = oggopus(pk, 1, 312, 0, 0)
        got, out, _ = self.decode(data)
        self.assertTrue(out.startswith("48000 1 16"), out)
        ref = pcm16(os.path.join(d, "testvector11m.dec"))
        mean = [(ref[2 * i] + ref[2 * i + 1]) / 2.0 for i in range(312, total)]
        worst, snr = self.compare(got, mean)
        print("vector 11 as mono: max diff %.2f LSB, SNR %.1f dB" % (worst, snr))
        self.assertGreaterEqual(snr, 48.0)

    def test_output_gain(self):
        d = self.need_vectors()
        pk = read_bit(os.path.join(d, "testvector01.bit"))[:600]
        ref = pcm16(os.path.join(d, "testvector01.dec"))
        for q8 in (-1541, 896):                  # about -6.02 dB and +3.5 dB (Q7.8)
            data, total = oggopus(pk, 2, 0, q8, 0)
            got, _, _ = self.decode(data)
            factor = 10 ** (q8 / 5120.0)
            want = ref[:2 * total]
            # the reference is 16-bit: its rounding, scaled, bounds the difference; full scale saturates
            worst, snr = self.compare([g for g, w in zip(got, want) if abs(w * factor) < 32000],
                                      [w for w in want if abs(w * factor) < 32000], factor)
            print("gain %d/256 dB: max diff %.2f LSB, SNR %.1f dB" % (q8, worst, snr))
            self.assertLessEqual(worst, 1.0 * max(1.0, factor) + 0.01)

    def test_streams_that_start_with_silk_or_hybrid_are_refused(self):
        d = self.need_vectors()
        for k in ("02", "05"):
            pk = read_bit(os.path.join(d, "testvector%s.bit" % k))[:50]
            got, out, err = self.decode(oggopus(pk)[0], ok=(6,))
            self.assertEqual(out.strip(), "open -1")     # COREB_DEC_EFORMAT
            self.assertEqual(got, ())

    def test_a_change_to_hybrid_ends_with_unsupported(self):
        d = self.need_vectors()
        celt = read_bit(os.path.join(d, "testvector01.bit"))[:300]
        hyb = read_bit(os.path.join(d, "testvector06.bit"))[:20]
        data, _ = oggopus(celt + hyb, 2, 312, 0, 0)
        got, out, err = self.decode(data, ok=(8,))
        self.assertEqual(out.strip(), "decode -1")       # COREB_DEC_EFORMAT, after the CELT part
        self.assertEqual(err.count("SILK or hybrid"), 1)
        n = sum(packet_samples(p) for p in celt)
        ref = pcm16(os.path.join(d, "testvector01.dec"))
        worst, _ = self.compare(got, ref[2 * 312:2 * n])
        self.assertLessEqual(worst, 1.0)

    def test_random_files(self):
        rnd = random.Random(7)
        for t in range(40):
            n = rnd.choice([0, 1, 27, 100, 4000])
            junk = bytes(rnd.getrandbits(8) for _ in range(n))
            if t % 2:
                junk = b"OggS" + junk                     # probes as Ogg, then fails somewhere
            self.decode(junk, ok=(0, 5, 6, 8))

    def test_damaged_files(self):
        d = self.need_vectors()
        rnd = random.Random(11)
        pk = read_bit(os.path.join(d, "testvector01.bit"))[:400] + read_bit(os.path.join(d, "testvector07.bit"))[:400]
        clean, _ = oggopus(pk, 2, 312, 0, 0)
        for t in range(12):
            if t % 3 == 0:                               # bytes changed anywhere (most pages then fail their CRC)
                b = bytearray(clean)
                for _ in range(rnd.choice([1, 10, 200])):
                    b[rnd.randrange(len(b))] ^= 1 << rnd.randrange(8)
                data = bytes(b)
            elif t % 3 == 1:                             # packets changed under valid CRCs: the decoder sees them
                bad = []
                for p in pk:
                    q = bytearray(p)
                    for _ in range(rnd.choice([0, 0, 1, 4])):
                        if len(q) > 1:
                            q[1 + rnd.randrange(len(q) - 1)] ^= 1 << rnd.randrange(8)
                    bad.append(bytes(q))
                data, _ = oggopus(bad, 2, rnd.choice([0, 312, 70000 % 65536]), 0, 0, seed=t)
            else:                                        # cut anywhere
                data = clean[:rnd.randrange(len(clean))]
            self.decode(data, ok=(0, 5, 6, 8))


if __name__ == "__main__":
    unittest.main()
