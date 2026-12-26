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

The length and seeking (RFC 7845 § 4.4-4.6), through tests/host/test_opus_seek.c, which counts the read_at calls:
* open() gives the exact length, also for a cropped stream (an initial granule position above 0, § 4.5) and with
  other logical streams interleaved; with a second stream chained after the first (pages of another serial up to
  the end) the length is unknown (0): the tail search ends within its reads;
* every seek lands on the frame asked for, plays to the exact end, and matches the decode of the whole stream to
  70 dB or better over its first 20 ms (the 400 ms pre-roll), bit for bit for a target in the first 400 ms (§ 4.6:
  decoded from the start then);
* with every read_at failing, the length is unknown and seeks still land exactly (from the first audio page), as
  they do for a stream whose comment header does not finish its page (from the first byte, the headers again);
* damaged and crafted streams (granule positions random, falling or missing, pages lost, junk and fake page headers
  of the stream's serial, files cut) never trip the sanitizers, and open() and every seek stay within their read
  budgets (12 and 32);
* with ffmpeg present, the same on a 60 s file from libopus.
Skipped without OPUS_VECTORS, except the random-file test and the ffmpeg one."""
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
from test_ogg_host import crc as ogg_crc, opus_head, page, write_stream  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
OPUS = "coreb/modules/opus/"
MOD_SRCS = [OPUS + f + ".c" for f in ("opus", "opus_ogg", "ogg", "opus_ec", "opus_packet", "celt_dec", "celt_alloc",
                                      "celt_bands", "celt_mdct", "celt_fixed", "celt_tables")] + \
           ["third_party/rfc6716-celt-tables/celt_rfc_tables.c"]
SRCS = MOD_SRCS + ["tests/host/test_module.c"]
CFLAGS = ["-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
          "-fno-sanitize-recover=all", "-Icoreb/include", "-Icoreb/modules/opus", "-Ithird_party/rfc6716-celt-tables"]
OPEN_READS, SEEK_READS = 12, 32                  # opus.c's budgets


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
        subprocess.run([CC, *CFLAGS, *SRCS, "-o", cls.exe], cwd=ROOT, check=True)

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



def oggopus_pages(packets, channels=2, preskip=312, trim=0, init=0, seed=1, comment_shares_page=False):
    """the pages of an Ogg Opus stream (serial 5): granule = init + samples through each packet (the last less trim);
    comment_shares_page: the first audio packet starts on the comment header's page (against RFC 7845 § 3)"""
    rnd = random.Random(seed)
    tags = b"OpusTags" + struct.pack("<I", 6) + b"munixt" + struct.pack("<I", 0)
    head = opus_head(channels, preskip, 0)
    grans, total = [], init
    for p in packets:
        total += packet_samples(p)
        grans.append(total)
    grans[-1] -= trim
    pages = [page(5, 0, 2, 0, [len(head)], head)]
    if comment_shares_page:
        first = packets[0]
        laces = [len(tags)] + [255] * (len(first) // 255) + [len(first) % 255]
        pages.append(page(5, 1, 0, grans[0], laces, tags + first))
        pages += write_stream(rnd, packets[1:], 5, grans[1:], seq0=2, bos=False, eos=True)
    else:
        pages += write_stream(rnd, [tags], 5, [0], seq0=1, bos=False, eos=False)
        pages += write_stream(rnd, packets, 5, grans, seq0=len(pages), bos=False, eos=True)
    return pages, total - init


def page_fields(p):
    """(flags, granule, serial, seq) of a page"""
    return p[5], struct.unpack_from("<q", p, 6)[0], struct.unpack_from("<I", p, 14)[0], struct.unpack_from("<I", p, 18)[0]


def repage(p, gran=None, flags=None):
    """the page with another granule position or flags, its CRC made right"""
    b = bytearray(p)
    if gran is not None:
        struct.pack_into("<q", b, 6, gran)
    if flags is not None:
        b[5] = flags
    struct.pack_into("<I", b, 22, 0)
    struct.pack_into("<I", b, 22, ogg_crc(bytes(b)))
    return bytes(b)


class OpusSeekHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CC:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_opus_seek")
        subprocess.run([CC, *CFLAGS, *MOD_SRCS, "tests/host/test_opus_seek.c", "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_seeks(self, data, targets, n=None, fail=False):
        """open, then each seek: ((frames, reads), [(byte_pos, actual, reads, frames out, samples)]); checks the
        sanitizers, the exit and the read budgets"""
        fi, fo = os.path.join(self.tmp.name, "s.opus"), os.path.join(self.tmp.name, "s.out")
        with open(fi, "wb") as f:
            f.write(data)
        args = [self.exe] + (["-f"] if fail else []) + (["-n", str(n)] if n is not None else [])
        r = subprocess.run(args + [fi, fo] + [str(t) for t in targets], capture_output=True, text=True, timeout=600)
        self.assertNotIn("runtime error", r.stderr)
        self.assertNotIn("AddressSanitizer", r.stderr)
        self.assertNotIn("breaks the rules", r.stderr)
        lines = r.stdout.split("\n")
        if r.returncode == 6:
            return None, []
        self.assertEqual(r.returncode, 0, (r.stdout, r.stderr[-2000:]))
        o = lines[0].split()
        opened = (int(o[3]), int(o[4]))
        self.assertLessEqual(opened[1], OPEN_READS)
        out = []
        for i in range(len(targets)):
            bp, actual, reads, frames = map(int, lines[1 + i].split()[1:])
            self.assertLessEqual(reads, SEEK_READS)
            with open("%s.%d" % (fo, i), "rb") as f:
                raw = f.read()
            out.append((bp, actual, reads, frames, struct.unpack("<%di" % (len(raw) // 4), raw)))
        return opened, out

    def close_to(self, got, want, what):
        """a seek's output against the whole decode from the same frame: the same length; the first 20 ms to 70 dB
        or better (the decoder converging from its reset state over the pre-roll), bit for bit when the target lies
        within the pre-roll of the start; returns the SNR"""
        self.assertEqual(len(got), len(want), what)
        seg = 2 * 960
        sig = sum(float(x) * x for x in want[:seg])
        err = sum(float(x - y) ** 2 for x, y in zip(got[:seg], want[:seg]))
        snr = 10 * math.log10(sig / err) if err and sig else 200.0
        self.assertGreaterEqual(snr, 70.0, what)
        return snr

    def check_exact_near_start(self, data, whole, targets):
        _, res = self.run_seeks(data, targets, n=4800)
        for t, r in zip(targets, res):
            self.assertEqual(r[4], whole[2 * t:2 * t + 9600], t)

    def vector_packets(self):
        d = vectors()
        if not d:
            self.skipTest("OPUS_VECTORS not set")
        pk = []
        for k in ("01", "07", "11"):
            pk += read_bit(os.path.join(d, "testvector%s.bit" % k))
        return pk

    def check_against_whole(self, data, frames, targets, n=4800, label="", known=True):
        """each seek against the whole decode: the frame asked for, the samples (close_to: 70 dB over the first
        20 ms), and the exact end"""
        (whole_n, _), [(_, _, _, _, whole)] = self.run_seeks(data, [0])
        self.assertEqual(len(whole), 2 * frames)
        self.check_exact_near_start(data, whole, [t for t in targets if t < PRE])   # decoded from the start
        _, res = self.run_seeks(data, targets, n=n)
        worst, reads = 200.0, []
        for t, (bp, actual, rd, fr, got) in zip(targets, res):
            tt = min(t, frames)
            self.assertEqual(actual, tt, (label, t))
            want = whole[2 * tt:2 * tt + 2 * n]
            self.assertEqual(len(got), len(want), (label, t))
            snr = self.close_to(got, want, (label, t, bp))
            worst = min(worst, snr)
            reads.append(rd)
        _, tail = self.run_seeks(data, [frames - 1000, frames + 5])
        self.assertEqual([x[3] for x in tail], [1000, 0])
        if not known:                            # no length: a target past the end is not clamped
            self.assertEqual(tail[1][1], frames + 5)
        print("%s: %d seeks, the worst first 20 ms %.1f dB, reads at most %d (mean %.1f)" % (
            label, len(targets), worst, max(reads), sum(reads) / len(reads)))
        return res

    def test_length_and_seeks_on_vector_streams(self):
        pk = self.vector_packets()
        rnd = random.Random(3)
        for seed, preskip, trim in ((1, 312, 0), (2, 3840, 517), (3, 0, 959)):
            pages, total = oggopus_pages(pk, 2, preskip, trim, seed=seed)
            data = b"".join(pages)
            frames = total - trim - preskip
            (n, reads), _ = self.run_seeks(data, [])
            self.assertEqual(n, frames)
            targets = [0, 1, PRE - 1, PRE, PRE + 1, 47999, 48000, 60000, frames // 2, frames - 4800] + \
                [rnd.randrange(frames) for _ in range(14)]
            self.check_against_whole(data, frames, targets, label="vectors, seed %d (open: %d reads)" % (seed, reads))

    def test_a_cropped_stream(self):
        """§ 4.5: an initial granule position above 0 (a stream joined late) moves neither the length nor a seek"""
        pk = self.vector_packets()[:3000]
        for init in (48000 * 7 + 120, 1 << 33):
            pages, total = oggopus_pages(pk, 2, 312, 0, init=init, seed=5)
            data = b"".join(pages)
            (n, _), _ = self.run_seeks(data, [])
            self.assertEqual(n, total - 312)
            self.check_against_whole(data, total - 312, [0, 50000, 100000, total // 2, total - 5000],
                                     label="cropped, initial granule %d" % init)

    def test_other_streams_interleaved_and_chained(self):
        pk = self.vector_packets()[:3000]
        rnd = random.Random(8)
        pages, total = oggopus_pages(pk, 2, 312, 0, seed=6)
        other = write_stream(rnd, [bytes(rnd.randrange(256) for _ in range(rnd.randrange(1, 3000)))
                                   for _ in range(400)], 99, list(range(1000, 401000, 1000)), bos=True, eos=True)
        mixed = pages[:2]
        rest, oth = pages[2:], list(other)
        while rest or oth:                       # the other stream's pages in between ours, in order
            if oth and (not rest or rnd.random() < 0.4):
                mixed.append(oth.pop(0))
            else:
                mixed.append(rest.pop(0))
        second, _ = oggopus_pages(pk[:500], 2, 312, 0, seed=7)
        second = [p[:14] + struct.pack("<I", 6) + p[18:] for p in second]   # serial 6 ...
        second = [repage(p) for p in second]                                # ... with right CRCs
        for label, data in (("interleaved", b"".join(mixed)), ("chained", b"".join(pages + second))):
            (n, _), _ = self.run_seeks(data, [])
            self.assertEqual(n, total - 312 if label == "interleaved" else 0, label)
            self.check_against_whole(data, total - 312, [0, 70000, total // 3, total - 9000], label=label,
                                     known=label == "interleaved")

    def test_seeks_without_read_at(self):
        pk = self.vector_packets()[:2000]
        pages, total = oggopus_pages(pk, 2, 312, 0, seed=9)
        data = b"".join(pages)
        (n, _), whole = self.run_seeks(data, [0])
        (n, reads), res = self.run_seeks(data, [0, 30000, total // 2, total], fail=True)
        self.assertEqual(n, 0)                   # the length is unknown
        audio_off = sum(len(p) for p in pages[:2])
        frames = total - 312
        for t, (bp, actual, _, fr, got) in zip([0, 30000, total // 2, total], res):
            self.assertEqual((bp, actual, fr), (audio_off, t, max(0, frames - t)))   # no length: no clamping
            if t <= PRE:
                self.assertEqual(got, whole[0][4][2 * t:])   # nothing passed undecoded: bit for bit
            else:
                self.close_to(got, whole[0][4][2 * t:], t)

    def test_a_comment_header_that_does_not_finish_its_page(self):
        pk = self.vector_packets()[:1500]
        pages, total = oggopus_pages(pk, 2, 312, 0, seed=10, comment_shares_page=True)
        data = b"".join(pages)
        (n, _), whole = self.run_seeks(data, [0])
        self.assertEqual(n, 0)                   # no survey: the audio does not start on a page of its own
        _, res = self.run_seeks(data, [0, 50000, total // 2])
        for t, (bp, actual, _, fr, got) in zip([0, 50000, total // 2], res):
            self.assertEqual((bp, actual), (0, t))   # from the first byte, the headers again
            if t <= PRE:
                self.assertEqual(got, whole[0][4][2 * t:])
            else:
                self.close_to(got, whole[0][4][2 * t:], t)

    def test_damaged_and_crafted_streams(self):
        pk = self.vector_packets()[:2500]
        rnd = random.Random(12)
        for t in range(40):
            pages, total = oggopus_pages(pk, 2, 312, 0, seed=100 + t)
            kind = t % 8
            if kind == 0:                        # random granule positions, CRCs right
                pages = pages[:2] + [repage(p, gran=rnd.choice([-1, 0, rnd.randrange(1 << 40),
                                                                 rnd.randrange(1 << 63)])) if rnd.random() < 0.3
                                     else p for p in pages[2:]]
            elif kind == 1:                      # granule positions falling
                pages = pages[:2] + [repage(p, gran=max(0, 10 ** 7 - 1000 * i)) for i, p in enumerate(pages[2:])]
            elif kind == 2:                      # pages lost
                pages = pages[:2] + [p for p in pages[2:] if rnd.random() < 0.8]
            elif kind == 3:                      # junk between pages
                out = []
                for p in pages:
                    out.append(p)
                    if rnd.random() < 0.2:
                        out.append(bytes(rnd.randrange(256) for _ in range(rnd.randrange(1, 20000))))
                pages = out
            elif kind == 4:                      # fake headers of our serial (bad CRCs, huge bodies) everywhere
                fake = b"OggS\x00\x00" + struct.pack("<qII", 5 * 10 ** 6, 5, 7) + b"\0\0\0\0\xff" + b"\xff" * 255
                out = []
                for p in pages:
                    out.append(p)
                    out.append(fake * rnd.randrange(0, 40))
                pages = out
            elif kind == 5:                      # no granule position anywhere after the headers
                pages = pages[:2] + [repage(p, gran=-1) for p in pages[2:]]
            elif kind == 6:                      # the last pages gone, or a page cut
                pages = pages[:rnd.randrange(3, len(pages))]
                pages[-1] = pages[-1][:rnd.randrange(1, len(pages[-1]) + 1)]
            else:                                # bytes changed anywhere
                b = bytearray(b"".join(pages))
                for _ in range(rnd.choice([1, 30, 500])):
                    b[rnd.randrange(len(b))] ^= 1 << rnd.randrange(8)
                pages = [bytes(b)]
            data = b"".join(pages)
            targets = [rnd.randrange(2 * total) for _ in range(6)] + [0, 0xFFFFFFFF]
            self.run_seeks(data, targets, n=2000)

    def test_a_libopus_file(self):
        ff = shutil.which("ffmpeg")
        if not ff:
            self.skipTest("no ffmpeg")
        path = os.path.join(self.tmp.name, "lib.opus")
        r = subprocess.run([ff, "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i",
                            "anoisesrc=d=60:c=pink:r=48000:a=0.3:seed=4", "-f", "lavfi", "-i", "sine=f=440:d=60:r=48000",
                            "-filter_complex", "[0][1]amerge=inputs=2[a]", "-map", "[a]", "-ac", "2", "-c:a", "libopus",
                            "-b:a", "128k", path], capture_output=True)
        if r.returncode:
            self.skipTest("ffmpeg without libopus")
        with open(path, "rb") as f:
            data = f.read()
        (n, _), _ = self.run_seeks(data, [])
        self.assertEqual(n, 60 * 48000)
        rnd = random.Random(4)
        self.check_against_whole(data, n, [0, 48000, 50000] + [rnd.randrange(n) for _ in range(12)], label="libopus")


PRE = 19200                                      # opus.c's pre-roll (400 ms)


if __name__ == "__main__":
    unittest.main()
