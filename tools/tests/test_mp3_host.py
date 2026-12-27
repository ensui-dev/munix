# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The MP3 module (coreb/modules/mp3) on the host, against the standard's accuracy limits.

Synthetic signals are encoded with LAME (`lame`) under many settings and decoded by the module through
tests/host/test_module.c (AddressSanitizer / UBSan when available) and by ffmpeg's floating-point decoder as the
reference. ISO/IEC 11172-4 calls a decoder "full accuracy" when its output differs from the reference by less than
2^-15 / sqrt(12) RMS and at most 2^-14 in any sample (full scale = 1.0); both limits are checked. The gapless trim
(LAME tag: encoder delay + 529, padding) must give the same length as ffmpeg's, which applies the same tag. CBR seeks
must return the samples of a straight decode exactly; VBR seeks (Xing table of contents, 1 % accuracy) must decode
safely. A damaged file must decode without a fault. Skipped without `lame` or `ffmpeg`.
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
LAME = shutil.which("lame")
FFMPEG = shutil.which("ffmpeg")
RMS_LIMIT = 2 ** -15 / math.sqrt(12)
MAX_LIMIT = 2 ** -14


def signal(n, ch, rate, seed):
    """16-bit frames: tones, a sweep, noise bursts and clicks (they force short blocks), silence"""
    rnd = random.Random(seed)
    out = []
    for i in range(n):
        t = i / rate
        part = (i * 6) // n
        frame = []
        for c in range(ch):
            if part == 0:
                v = 0.4 * math.sin(2 * math.pi * (440 + 220 * c) * t) + 0.1 * math.sin(2 * math.pi * 3500 * t)
            elif part == 1:
                v = 0.3 * math.sin(2 * math.pi * (200 + 3000 * t) * t)
            elif part == 2:
                v = 0.25 * rnd.uniform(-1, 1) if (i // 2000) % 2 else 0.02 * rnd.uniform(-1, 1)
            elif part == 3:
                v = 0.8 if i % 3000 < 3 else 0.05 * math.sin(2 * math.pi * 1000 * t)   # clicks: transients
            elif part == 4:
                v = 0.0
            else:
                v = 0.5 * math.sin(2 * math.pi * 997 * t + c)
            frame.append(max(-32768, min(32767, int(v * 32767))))
        out.append(frame)
    return out


@unittest.skipUnless(CC and LAME and FFMPEG, "needs a host C compiler, lame and ffmpeg")
class Mp3Host(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_mp3")
        base = [CC, "-std=c11", "-fwrapv", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Icoreb/include", "-Icoreb/modules/mp3",
                "coreb/modules/mp3/mp3.c", "tests/host/test_module.c", "-o", cls.exe]
        r = subprocess.run(base[:5] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[5:],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:
            r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
        assert r.returncode == 0, r.stderr

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def encode(self, name, ch, rate, secs, opts, seed=1):
        raw = os.path.join(self.tmp.name, name + ".raw")
        out = os.path.join(self.tmp.name, name + ".mp3")
        frames = signal(int(rate * secs), ch, rate, seed)
        with open(raw, "wb") as f:
            f.write(b"".join(struct.pack("<h", s) for fr in frames for s in fr))
        cmd = [LAME, "--quiet", "-r", "-s", str(rate / 1000), "--bitwidth", "16", "--signed", "--little-endian",
               "-m", "m" if ch == 1 else "j", *opts, raw, out]
        r = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return out

    def ours(self, path, seek=None, count=None):
        out = path + (f".s{seek}" if seek is not None else "") + ".out"
        args = [self.exe, path, out] + ([str(seek), str(count)] if seek is not None else [])
        r = subprocess.run(args, capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        rate, ch, _bits, total, actual = (int(x) for x in r.stdout.split())
        with open(out, "rb") as f:
            d = f.read()
        return (rate, ch, total, actual), [x / 2147483648.0 for x in struct.unpack(f"<{len(d) // 4}i", d)]

    def reference(self, path, ch):
        r = subprocess.run([FFMPEG, "-v", "error", "-i", path, "-f", "f32le", "-ac", str(ch), "-"],
                           capture_output=True)
        self.assertEqual(r.returncode, 0)
        return struct.unpack(f"<{len(r.stdout) // 4}f", r.stdout)

    def check(self, path, ch):
        (_, och, _, _), ours = self.ours(path)
        self.assertEqual(och, ch)
        ref = self.reference(path, ch)
        self.assertEqual(len(ours), len(ref), "gapless trim: length differs from the reference")
        err = [a - b for a, b in zip(ours, ref)]
        rms = math.sqrt(sum(e * e for e in err) / len(err))
        mx = max(abs(e) for e in err)
        if os.environ.get("MP3_REPORT"):           # margins: RMS and max error as fractions of the limits
            print(f"{os.path.basename(path)}: rms {rms / RMS_LIMIT:.3f}, max {mx / MAX_LIMIT:.3f} of the limit")
        self.assertLess(rms, RMS_LIMIT, f"{os.path.basename(path)}: RMS error {rms:.3g}")
        self.assertLessEqual(mx, MAX_LIMIT, f"{os.path.basename(path)}: max error {mx:.3g}")
        return ours

    CASES = [
        # name, channels, rate, encoder options
        ("cbr128j", 2, 44100, ["-b", "128"]),
        ("cbr320j", 2, 44100, ["-b", "320"]),
        ("cbr64j", 2, 44100, ["-b", "64"]),
        ("cbr32m", 1, 32000, ["-b", "32"]),
        ("cbr192s", 2, 48000, ["-b", "192", "-m", "s"]),
        ("vbr0", 2, 44100, ["-V", "0"]),
        ("vbr5", 2, 44100, ["-V", "5"]),
        ("vbr9m", 1, 44100, ["-V", "9"]),
        ("nores", 2, 44100, ["-b", "160", "--nores"]),
        ("crc", 2, 44100, ["-b", "128", "-p"]),
        ("lsf24", 2, 24000, ["-b", "64"]),
        ("lsf22", 2, 22050, ["-V", "4"]),
        ("lsf16m", 1, 16000, ["-b", "32"]),
        ("mp25_12", 2, 12000, ["-b", "32"]),
        ("mp25_11", 1, 11025, ["-b", "16"]),
        ("mp25_8", 1, 8000, ["-b", "8"]),
    ]

    def test_accuracy(self):
        for name, ch, rate, opts in self.CASES:
            with self.subTest(name):
                self.check(self.encode(name, ch, rate, 3.0, opts, seed=sum(map(ord, name))), ch)

    def test_id3v2_in_front(self):
        path = self.encode("id3", 2, 44100, 2.0, ["-b", "128", "--id3v2-only", "--tt", "x" * 300, "--ta", "y"])
        self.check(path, 2)

    @staticmethod
    def id3_smpb(delay, pad, total, utf16):
        """An ID3v2.3 tag with iTunes' gapless comment (COMM, description "iTunSMPB")."""
        text = f" 00000000 {delay:08X} {pad:08X} {total:016X} 00000000 00000000 00000000 00000000"
        if utf16:
            body = b"\x01eng" + b"\xff\xfe" + "iTunSMPB".encode("utf-16-le") + b"\0\0" + b"\xff\xfe" + text.encode("utf-16-le")
        else:
            body = b"\x00eng" + b"iTunSMPB\0" + text.encode("ascii")
        frame = b"COMM" + struct.pack(">I", len(body)) + b"\0\0" + body
        n = len(frame)
        size = bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])
        return b"ID3\x03\x00\x00" + size + frame

    def test_itunsmpb_gapless(self):
        # the same LAME encode with its LAME tag, and without it (-t) but with iTunSMPB carrying LAME's numbers
        # (delay 576 in the encoder's domain): both must give the same samples, of the original length
        secs, rate = 2.0, 44100
        tagged = self.encode("smpb_l", 2, rate, secs, ["-b", "128"], seed=7)
        bare = self.encode("smpb_t", 2, rate, secs, ["-b", "128", "-t"], seed=7)
        (_, _, total, _), ref = self.ours(tagged)
        n = int(rate * secs)
        self.assertEqual(len(ref), 2 * n)
        with open(bare, "rb") as f:
            audio = f.read()
        frames = 0
        i = 0
        while i + 4 <= len(audio) and audio[i] == 0xFF:
            br = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320][audio[i + 2] >> 4]
            i += 144 * br * 1000 // rate + ((audio[i + 2] >> 1) & 1)
            frames += 1
        pad = frames * 1152 - 576 - n
        for utf16 in (False, True):
            with self.subTest(utf16=utf16):
                path = os.path.join(self.tmp.name, f"smpb_{int(utf16)}.mp3")
                with open(path, "wb") as f:
                    f.write(self.id3_smpb(576, pad, n, utf16) + audio)
                (_, _, total2, _), got = self.ours(path)
                self.assertEqual(total2, n)
                self.assertEqual(got, ref)

    def with_tags(self, path, name, front=b"", back=b""):
        with open(path, "rb") as f:
            audio = f.read()
        out = os.path.join(self.tmp.name, name + ".mp3")
        with open(out, "wb") as f:
            f.write(front + audio + back)
        return out

    @staticmethod
    def ape(n, header=True):
        """an APEv2 tag with one binary item of n bytes, full of false frame headers"""
        item = struct.pack("<II", n, 2) + b"Cover Art (Front)\0" + (b"\xff\xfb\x90\x00" + bytes(60)) * (n // 64 + 1)
        item = item[:8 + 18 + n]
        def end(flags):
            return b"APETAGEX" + struct.pack("<IIII", 2000, len(item) + 32, 1, flags) + bytes(8)
        return (end(0xA0000000) if header else b"") + item + end(0x80000000 if header else 0)

    def test_tags_behind_the_audio(self):
        """an APE tag, an ID3v1 and both: the samples as without them, the last frame too, with and without a LAME tag"""
        v1 = b"TAG" + bytes(125)
        for name, opts in (("tl", ["-b", "128"]), ("tt", ["-b", "128", "-t"])):
            path = self.encode(name, 2, 44100, 1.5, opts, seed=9)
            _, ref = self.ours(path)
            for i, back in enumerate((v1, self.ape(100000), self.ape(100000) + v1, self.ape(50) + v1)):
                with self.subTest(name=name, back=i):
                    _, got = self.ours(self.with_tags(path, f"{name}{i}", back=back))
                    self.assertEqual(len(got), len(ref))
                    self.assertEqual(got, ref)

    def test_two_id3v2_tags(self):
        def tag(n):                             # a frame of n bytes with false frame headers inside
            f = b"PRIV" + struct.pack(">I", n) + b"\0\0" + (b"\xff\xfb\x90\x00" + bytes(413)) * (n // 417) + bytes(n % 417)
            s = len(f)
            return b"ID3\x03\x00\x00" + bytes([(s >> 21) & 0x7F, (s >> 14) & 0x7F, (s >> 7) & 0x7F, s & 0x7F]) + f
        path = self.encode("two", 2, 44100, 1.5, ["-b", "128", "-t"], seed=11)
        _, ref = self.ours(path)
        _, got = self.ours(self.with_tags(path, "two2", front=tag(300) + tag(90000)))
        self.assertEqual(got, ref)
        # iTunes' values in the first of two tags
        smpb = self.id3_smpb(576, 1000, 60000, False)
        (_, _, total, _), got = self.ours(self.with_tags(path, "two3", front=smpb + tag(5000)))
        self.assertEqual((total, len(got)), (60000, 120000))

    def test_ffmpeg_gapless_values(self):
        """what ffmpeg wrote ("Lavc" / "Lavf" in place of "LAME"): the original length"""
        wav = os.path.join(self.tmp.name, "ffsrc.wav")
        n = 100000
        subprocess.run([FFMPEG, "-v", "error", "-y", "-f", "lavfi", "-i", f"sine=f=500:r=44100,atrim=end_sample={n}", "-ac", "2",
                        wav], check=True)
        for i, extra in enumerate(([], ["-fflags", "+bitexact", "-flags:a", "+bitexact"])):
            out = os.path.join(self.tmp.name, f"ff{i}.mp3")
            subprocess.run([FFMPEG, "-v", "error", "-y", "-i", wav, "-c:a", "libmp3lame", "-b:a", "128k", *extra, out], check=True)
            with open(out, "rb") as f:
                self.assertIn(b"Lav", f.read(4096).split(b"Info", 1)[1][:200])
            (_, _, total, _), got = self.ours(out)
            self.assertEqual((total, len(got)), (n, 2 * n))
            self.check(out, 2)

    def test_seek_cbr_exact(self):
        path = self.encode("seekc", 2, 44100, 6.0, ["-b", "128"])
        _, full = self.ours(path)
        for t in (0, 1, 1151, 1152, 5000, 44100, 100000, 200000):
            with self.subTest(target=t):
                (_, _, _, actual), part = self.ours(path, t, 3000)
                self.assertEqual(actual, t)
                self.assertEqual(part, full[2 * t:2 * (t + 3000)], f"seek to {t}")

    def test_seek_vbr_safe(self):
        path = self.encode("seekv", 2, 44100, 6.0, ["-V", "2"])
        for t in (0, 30000, 150000, 260000):
            with self.subTest(target=t):
                self.ours(path, t, 3000)

    def test_damaged_file_decodes_safely(self):
        path = self.encode("dmg", 2, 44100, 4.0, ["-b", "128"])
        with open(path, "rb") as f:
            blob = bytearray(f.read())
        rnd = random.Random(3)
        for _ in range(40):
            i = rnd.randrange(len(blob) // 4, len(blob))
            blob[i] ^= 1 << rnd.randrange(8)
        bad = path + ".bad.mp3"
        with open(bad, "wb") as f:
            f.write(blob)
        self.ours(bad)
        cut = path + ".cut.mp3"
        with open(cut, "wb") as f:
            f.write(bytes(blob[:len(blob) // 2 + 37]))
        self.ours(cut)


if __name__ == "__main__":
    unittest.main()
