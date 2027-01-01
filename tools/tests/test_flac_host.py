# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The FLAC module (coreb/modules/flac) on the host: bit-exact against the reference encoder.

Synthetic signals (tones, noise, silence, full-scale noise, steps) are written as raw PCM and encoded with the
reference encoder `flac` (and, when present, ffmpeg's independent FLAC encoder) under many settings; the module
decodes them through tests/host/test_module.c, and the MD5 of the decoded audio must equal the MD5 the encoder stored
in STREAMINFO (RFC 9639: signed little-endian samples, ceil(bits / 8) bytes each, interleaved). Seeking (with and
without a SEEKTABLE) must land on the requested frame and give the same samples as a straight decode. A damaged
file must decode without a crash (AddressSanitizer / UBSan when available). Skipped when `flac` is not installed.
"""
import hashlib
import math
import os
import random
import shutil
import struct
import subprocess
import tempfile
import unittest
import unittest.mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
FLAC = shutil.which("flac")
FFMPEG = shutil.which("ffmpeg")


def signal(n, ch, bps, rate, seed, wasted=0):
    """n frames of a test signal: a tone, a sweep, noise, silence, full-scale noise and a square wave in turn"""
    rnd = random.Random(seed)
    top = (1 << (bps - 1 - wasted)) - 1
    out = []
    seg = max(1, n // 6)
    for i in range(n):
        part = min(i // seg, 5)
        frame = []
        for c in range(ch):
            t = i / rate
            if part == 0:
                v = 0.5 * math.sin(2 * math.pi * (440 + 110 * c) * t)
            elif part == 1:
                v = 0.4 * math.sin(2 * math.pi * (100 + 4000 * t) * t) + 0.01 * rnd.uniform(-1, 1)
            elif part == 2:
                v = 0.2 * rnd.uniform(-1, 1)
            elif part == 3:
                v = 0.0
            elif part == 4:
                v = rnd.uniform(-1, 1)
            else:
                v = 0.6 if (i // (40 + 7 * c)) % 2 else -0.6
            s = max(-top - 1, min(top, int(round(v * top))))
            frame.append(s << wasted)
        out.append(frame)
    return out


def raw_bytes(frames, bps):
    w = (bps + 7) // 8
    return b"".join(s.to_bytes(w, "little", signed=True) for f in frames for s in f)


def streaminfo_md5(path):
    with open(path, "rb") as f:
        b = f.read(64)
    off = 4 if b[:4] == b"fLaC" else None
    if off is None:
        raise AssertionError("no fLaC marker")
    assert b[off] & 0x7F == 0                   # STREAMINFO first
    return b[off + 4 + 18:off + 4 + 34]


@unittest.skipUnless(CC and FLAC, "needs a host C compiler and the reference flac encoder")
class FlacHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_flac")
        base = [CC, "-std=c11", "-fwrapv", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Icoreb/include",
                "coreb/modules/flac/flac.c", "tests/host/test_module.c", "-o", cls.exe]
        r = subprocess.run(base[:5] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[5:],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:                   # no sanitizer runtime: plain build
            r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
        assert r.returncode == 0, r.stderr

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def encode(self, name, ch, bps, rate, n, opts, wasted=0, seed=1, ffmpeg=None):
        raw = os.path.join(self.tmp.name, name + ".raw")
        out = os.path.join(self.tmp.name, name + ".flac")
        frames = signal(n, ch, bps, rate, seed, wasted)
        with open(raw, "wb") as f:
            f.write(raw_bytes(frames, bps))
        if ffmpeg:
            fmt = {16: "s16le", 24: "s24le"}[bps]
            cmd = [FFMPEG, "-v", "error", "-y", "-f", fmt, "-ar", str(rate), "-ac", str(ch), "-i", raw,
                   "-c:a", "flac", *ffmpeg, out]
        else:
            cmd = [FLAC, "-s", "-f", "--force-raw-format", "--endian=little", "--sign=signed", f"--channels={ch}",
                   f"--bps={bps}", f"--sample-rate={rate}", *opts, "-o", out, raw]
        r = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return out, frames

    def decode(self, path, seek=None, count=None):
        out = path + (f".s{seek}" if seek is not None else "") + ".out"
        args = [self.exe, path, out] + ([str(seek), str(count)] if seek is not None else [])
        r = subprocess.run(args, capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        rate, ch, bits, frames, actual = (int(x) for x in r.stdout.split())
        with open(out, "rb") as f:
            data = f.read()
        words = struct.unpack(f"<{len(data) // 4}i", data)
        return (rate, ch, bits, frames, actual), words

    def check_exact(self, path, frames_src, ch, bps):
        (rate, och, bits, total, _), words = self.decode(path)
        self.assertEqual((och, bits), (ch, bps))
        samples = [w >> (32 - bps) for w in words]
        width = (bps + 7) // 8
        md5 = hashlib.md5(b"".join(s.to_bytes(width, "little", signed=True) for s in samples)).digest()
        self.assertEqual(md5, streaminfo_md5(path), f"{os.path.basename(path)}: decoded audio differs")
        self.assertEqual(len(samples), len(frames_src) * ch)
        if total:
            self.assertEqual(total, len(frames_src))
        return words

    # ---- bit-exact decoding across encoder settings ----------------------------------------------------
    CASES = [
        # name, channels, bits, rate, frames, encoder options
        ("s16_l0", 2, 16, 44100, 30000, ["-0"]),
        ("s16_l3", 2, 16, 44100, 30000, ["-3"]),
        ("s16_l5", 2, 16, 44100, 30000, ["-5"]),
        ("s16_l8ep", 2, 16, 44100, 20000, ["-8", "-e", "-p"]),
        ("s16_indep", 2, 16, 48000, 20000, ["-5", "--no-mid-side"]),
        ("s16_adapt", 2, 16, 44100, 20000, ["-5", "-M"]),
        ("s16_b192", 2, 16, 48000, 20000, ["-5", "-b", "192"]),
        ("s16_b4608", 2, 16, 44100, 30000, ["-8", "-b", "4608"]),
        ("s16_lax32", 2, 16, 44100, 20000, ["-8", "--lax", "-l", "32", "-b", "4608"]),
        ("s16_q15", 2, 16, 44100, 20000, ["-8", "-q", "15"]),
        ("s16_rice", 2, 16, 44100, 20000, ["-8", "-r", "8"]),
        ("s24_l8", 2, 24, 96000, 30000, ["-8"]),
        ("s24_l0", 2, 24, 96000, 20000, ["-0"]),
        ("s24_lax", 2, 24, 96000, 20000, ["-8", "--lax", "-l", "32", "-q", "15", "-b", "4608"]),
        ("s24_192k", 2, 24, 192000, 30000, ["-5"]),
        ("s24_b8192", 2, 24, 96000, 40000, ["-8", "-b", "8192"]),        # what ffmpeg writes at 88.2 and 96 kHz
        ("s24_b8192i", 2, 24, 96000, 30000, ["-5", "-b", "8192", "--no-mid-side"]),
        ("m24_b8192", 1, 24, 96000, 30000, ["-5", "-b", "8192"]),
        ("m24", 1, 24, 48000, 20000, ["-5"]),
        ("m16", 1, 16, 44100, 20000, ["-8"]),
        ("m8", 1, 8, 22050, 15000, ["-5"]),
        ("s8", 2, 8, 44100, 15000, ["-5"]),
    ]

    def test_bit_exact(self):
        for name, ch, bps, rate, n, opts in self.CASES:
            with self.subTest(name):
                path, frames = self.encode(name, ch, bps, rate, n, opts, seed=hash(name) & 0xFFFF)
                self.check_exact(path, frames, ch, bps)

    def test_accelerator(self):
        """HIFIACC (played by the harness): done, refused, lost in the middle of a song, and an executive before ABI 1.6"""
        for name, bps, opts in (("hw16", 16, ["-8", "-b", "1024"]),
                                ("hw24", 24, ["-8", "--lax", "-l", "32", "-e", "-b", "1024"])):
            path, frames = self.encode(name, 2, bps, 44100, 20480, opts)
            cpu = self.check_exact(path, frames, 2, bps)
            def run(how):
                with unittest.mock.patch.dict(os.environ, HIFI=how):
                    return self.decode(path)[1]
            self.assertEqual(run("fine"), cpu)
            self.assertEqual(run("refused"), cpu)
            for how in ("lost 9", "old 9"):     # one block is missing or silent; the CPU decodes all after it
                with self.subTest(name + " " + how):
                    got = run(how)
                    same = next(i for i, (a, b) in enumerate(zip(got, cpu)) if a != b)
                    self.assertEqual(same % 2048 // 2, 0)
                    self.assertGreater(same, 0)
                    self.assertEqual(got[-4096:], cpu[-4096:])
                    self.assertLessEqual(len(cpu) - len(got), 2048)
                    tail = len(cpu) - same - 2048
                    self.assertEqual(got[-tail:], cpu[-tail:])

    def test_wasted_bits(self):
        # 24-bit file whose low 8 bits are always zero: the encoder marks them as wasted bits
        path, frames = self.encode("wasted", 2, 24, 48000, 20000, ["-5"], wasted=8)
        self.check_exact(path, frames, 2, 24)

    def test_short_streams(self):
        for n in (1, 7, 191, 4097):
            with self.subTest(n):
                path, frames = self.encode(f"short{n}", 2, 16, 44100, n, ["-5"])
                self.check_exact(path, frames, 2, 16)

    @unittest.skipUnless(FFMPEG, "ffmpeg not installed")
    def test_other_encoder(self):
        for name, bps, opts in (("ff16", 16, ["-compression_level", "12"]),
                                ("ff24", 24, ["-compression_level", "8", "-lpc_type", "cholesky"]),
                                ("ff16ms", 16, ["-ch_mode", "mid_side", "-exact_rice_parameters", "1"])):
            with self.subTest(name):
                path, frames = self.encode(name, 2, bps, 44100, 20000, [], ffmpeg=opts + (["-sample_fmt", "s32"] if bps == 24 else []))
                self.check_exact(path, frames, 2, bps)

    def test_refuses_larger_blocks(self):
        path, _ = self.encode("b16384", 2, 24, 192000, 40000, ["-5", "-b", "16384"])     # ffmpeg at 176.4 and 192 kHz
        r = subprocess.run([self.exe, path, path + ".out"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 6, r.stdout + r.stderr)

    def test_refuses_32_bit(self):
        path, _ = self.encode("s32", 2, 32, 44100, 1000, ["-5"])
        r = subprocess.run([self.exe, path, path + ".out"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 6, r.stdout + r.stderr)
        self.assertIn(f"open {-1}", r.stdout)   # COREB_DEC_EFORMAT

    # ---- seeking -----------------------------------------------------------------------------------------
    def check_seeks(self, path, ch, targets):
        _, full = self.decode(path)
        nframes = len(full) // ch
        for t in targets:
            with self.subTest(target=t):
                count = 3000
                (_, _, _, _, actual), part = self.decode(path, t, count)
                self.assertEqual(actual, min(t, nframes))
                want = full[actual * ch:(actual + count) * ch]
                self.assertEqual(part, want, f"seek to {t}: samples differ")

    def test_data_behind_the_audio(self):
        """zeros, noise, an ID3v1 and false sync codes behind the last frame: the samples as without them"""
        path, frames = self.encode("tail", 2, 16, 44100, 30000, ["-5"])
        ref = self.check_exact(path, frames, 2, 16)
        with open(path, "rb") as f:
            blob = f.read()
        rnd = random.Random(4)
        for i, tail in enumerate((bytes(200000), rnd.randbytes(200000), b"TAG" + bytes(125), b"\xff\xf8\xc9\x18" * 5000)):
            p = os.path.join(self.tmp.name, f"tail{i}.flac")
            with open(p, "wb") as f:
                f.write(blob + tail)
            with self.subTest(i):
                self.assertEqual(self.decode(p)[1], ref)
                for t in (1, 4096, 20000, 29000, 29999):
                    self.assertEqual(self.decode(p, t, 30000)[1], ref[2 * t:], f"seek to {t}")
        tag = b"ID3\x03\x00\x00" + bytes([0, 0, 40, 0]) + bytes(5120)
        p = os.path.join(self.tmp.name, "two.flac")
        with open(p, "wb") as f:
            f.write(tag + tag + blob)
        self.assertEqual(self.decode(p)[1], ref)

    def test_seek_with_table(self):
        path, _ = self.encode("seek_t", 2, 16, 44100, 60000, ["-5", "-S", "1s"])
        self.check_seeks(path, 2, [0, 1, 4095, 4096, 4097, 22050, 44100, 51234, 59000])

    def test_seek_without_table(self):
        path, _ = self.encode("seek_n", 2, 24, 48000, 60000, ["-5", "--no-seektable"])
        self.check_seeks(path, 2, [0, 5000, 23456, 48000, 59999])

    def test_seek_large_blocks(self):
        path, _ = self.encode("seek_b", 2, 24, 96000, 60000, ["-5", "-b", "8192", "--no-seektable"])
        self.check_seeks(path, 2, [0, 8191, 8192, 8193, 30000, 57343, 59999])

    def test_seek_uneven_rate(self):
        """silence, then noise: the position is no measure of the time; also with much foreign data behind it"""
        n = 400000
        raw, path = (os.path.join(self.tmp.name, "uneven" + e) for e in (".raw", ".flac"))
        rnd = random.Random(6)
        for name, quiet in (("quiet first", True), ("loud first", False)):
            a, b = bytes(4 * (n - 60000)), rnd.randbytes(4 * 60000)
            with open(raw, "wb") as f:
                f.write(a + b if quiet else b + a)
            subprocess.run([FLAC, "-s", "-f", "--no-seektable", "--force-raw-format", "--endian=little", "--sign=signed",
                            "--channels=2", "--bps=16", "--sample-rate=44100", "-o", path, raw], check=True)
            for tail in (b"", rnd.randbytes(1000000)):
                with open(path, "ab") as f:
                    f.write(tail)
                with self.subTest(name, tail=len(tail)):
                    self.check_seeks(path, 2, [1, 59000, 61000, 200000, 339000, 345000, 399999])

    # ---- damage -----------------------------------------------------------------------------------------
    def test_damaged_file_decodes_safely(self):
        path, frames = self.encode("dmg", 2, 16, 44100, 30000, ["-5"])
        with open(path, "rb") as f:
            blob = bytearray(f.read())
        rnd = random.Random(7)
        for k in range(12):                     # flip bytes in the frame area
            i = rnd.randrange(len(blob) // 3, len(blob))
            blob[i] ^= 1 << rnd.randrange(8)
        bad = path + ".bad.flac"
        with open(bad, "wb") as f:
            f.write(blob)
        (_, _, _, _, _), words = self.decode(bad)
        # damaged frames play as silence or are skipped: never more audio than the stream holds
        self.assertLessEqual(len(words) // 2, len(frames) + 4608)
        # truncated in the middle of a frame
        cut = path + ".cut.flac"
        with open(cut, "wb") as f:
            f.write(bytes(blob[:len(blob) * 2 // 3]))
        self.decode(cut)


if __name__ == "__main__":
    unittest.main()
