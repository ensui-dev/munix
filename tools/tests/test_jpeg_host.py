# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The JPEG decoder (services/image/jpeg.c) on the host, against Pillow's decoder (libjpeg) as the reference.

Pictures made with Pillow (gradients, edges, noise) in many shapes: grey, colour 4:4:4 / 4:2:2 / 4:2:0, qualities
50-100, optimised Huffman tables, restart markers. Checked through tests/host/test_jpeg.c (AddressSanitizer / UBSan,
random read sizes, the work buffer exactly as large as jpeg_work_size() says):
  * full size: PSNR against Pillow's decode (both cut to RGB565) >= 40 dB for grey and 4:4:4 (luma alone gives
    42-45 dB on every kind); subsampled >= 26 dB on the noisy test picture, >= 38 dB on smooth colour from 64 pixels:
    Pillow interpolates chroma, the decoder takes the nearest sample, which costs most on per-pixel colour noise;
  * fitted into a 240 x 240 box: the size keeps the aspect, the DCT scale is the largest that still covers the box,
    and the picture matches Pillow's decode box-reduced to that scale and picked to the box (>= 26 dB);
  * progressive and CMYK are refused (JPEG_EUNSUPPORTED), other files (JPEG_EFORMAT); cut and damaged files end
    cleanly; the generated IDCT tables are current.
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
try:
    from PIL import Image, ImageDraw
except ImportError:                             # the reference is optional
    Image = None
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")


def picture(w, h, seed):
    rnd = random.Random(seed)
    r = Image.linear_gradient("L").resize((w, h))
    g = Image.radial_gradient("L").resize((w, h))
    b = Image.effect_noise((w, h), 40).point(lambda v: max(0, min(255, v)))
    im = Image.merge("RGB", (r, g, b))
    d = ImageDraw.Draw(im)
    for _ in range(6):
        x0, y0 = rnd.randrange(w), rnd.randrange(h)
        d.rectangle([x0, y0, x0 + rnd.randrange(1, w // 2 + 2), y0 + rnd.randrange(1, h // 2 + 2)],
                    fill=(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256)))
    d.text((w // 8, h // 3), "MUNIX", fill=(255, 255, 255))
    return im


def q565(raw):
    """8-bit RGB triplets -> the same values cut to RGB565 and widened again"""
    out = bytearray(len(raw))
    for i in range(0, len(raw), 3):
        r, g, b = raw[i] & 0xF8, raw[i + 1] & 0xFC, raw[i + 2] & 0xF8
        out[i], out[i + 1], out[i + 2] = r | r >> 5, g | g >> 6, b | b >> 5
    return out


def widen(raw565):
    vals = struct.unpack("<%dH" % (len(raw565) // 2), raw565)
    out = bytearray()
    for v in vals:
        r, g, b = v >> 11, (v >> 5) & 63, v & 31
        out += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
    return out


def psnr(a, b):
    mse = sum((x - y) ** 2 for x, y in zip(a, b)) / len(a)
    return 99.0 if mse == 0 else 10 * math.log10(255 * 255 / mse)


@unittest.skipUnless(CC and Image, "needs a host C compiler and Pillow")
class JpegHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_jpeg")
        base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/image/include",
                "-Iservices/image", "services/image/jpeg.c", "tests/host/test_jpeg.c", "-o", cls.exe]
        r = subprocess.run(base[:1] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[1:],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            subprocess.run(base, cwd=ROOT, check=True)
        cls.n = 0

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def path(self, ext="jpg"):
        JpegHost.n += 1
        return os.path.join(self.tmp.name, "p%d.%s" % (JpegHost.n, ext))

    def decode(self, p, box=240, seed=1):
        out = p + ".raw"
        r = subprocess.run([self.exe, p, str(box), str(box), out, str(seed)], capture_output=True, text=True,
                           timeout=60, env=ENV)
        self.assertNotIn("Sanitizer", r.stderr, r.stderr[-2000:])
        self.assertIn(r.returncode, (0, 1, 2, 3, 4, 5), r.stderr[-2000:])
        head = list(map(int, r.stdout.split())) if r.stdout.strip() else []
        raw = open(out, "rb").read() if r.returncode == 0 else b""
        return r.returncode, head, raw

    def test_full_size(self):
        cases = []
        for w, h in ((1, 1), (7, 5), (16, 16), (33, 17), (64, 48), (120, 239), (240, 240), (17, 200)):
            for mode, ss in (("L", None), ("RGB", 0), ("RGB", 1), ("RGB", 2)):
                cases.append((w, h, mode, ss))
        for i, (w, h, mode, ss) in enumerate(cases):
            with self.subTest(w=w, h=h, mode=mode, ss=ss):
                im = picture(w, h, i)
                if mode == "L":
                    im = im.convert("L")
                kw = {"quality": (50, 75, 90, 100)[i % 4], "optimize": bool(i & 1)}
                if ss is not None:
                    kw["subsampling"] = ss
                if i % 3 == 0:
                    kw["restart_marker_blocks"] = 1 + i % 5
                p = self.path()
                im.save(p, **kw)
                rc, head, raw = self.decode(p, seed=i + 1)
                self.assertEqual(rc, 0, head)
                self.assertEqual(head[:5], [w, h, w, h, 1 if mode == "L" else 3])
                ref = q565(Image.open(p).convert("RGB").tobytes())
                got = widen(raw)
                need = 40.0 if (mode == "L" or ss == 0) else 26.0
                if w * h < 64:
                    need -= 6                   # a handful of pixels: one rounding step weighs a lot
                self.assertGreaterEqual(psnr(got, ref), need)

    def test_smooth_chroma(self):
        """subsampled colour without per-pixel colour noise: close to the reference (a chroma bug shows here)"""
        for w, h, ss in ((64, 48, 2), (240, 240, 2), (200, 120, 1), (96, 96, 2)):
            with self.subTest(w=w, h=h, ss=ss):
                r = Image.linear_gradient("L").resize((w, h))
                g = Image.radial_gradient("L").resize((w, h))
                b = Image.linear_gradient("L").rotate(90).resize((w, h))
                p = self.path()
                Image.merge("RGB", (r, g, b)).save(p, quality=95, subsampling=ss)
                rc, head, raw = self.decode(p)
                self.assertEqual(rc, 0, head)
                ref = q565(Image.open(p).convert("RGB").tobytes())
                self.assertGreaterEqual(psnr(widen(raw), ref), 38.0)

    def test_fitted(self):
        for i, (w, h, ss) in enumerate(((1000, 1000, 2), (1500, 900, 2), (300, 2000, 0), (500, 500, 1),
                                        (241, 100, 2), (4000, 3000, 2), (480, 480, 0))):
            with self.subTest(w=w, h=h):
                p = self.path()
                picture(w, h, 50 + i).save(p, quality=85, subsampling=ss)
                rc, head, raw = self.decode(p, 240, seed=7 + i)
                self.assertEqual(rc, 0, head)
                _, _, ow, oh, _, scale, _ = head
                self.assertTrue(ow <= 240 and oh <= 240 and max(ow, oh) == 240, head)
                self.assertLessEqual(abs(ow / oh - w / h), 2.0 / min(ow, oh) * (w / h) + 0.02)
                ws, hs = -(-w // scale), -(-h // scale)
                self.assertGreaterEqual(min(ws - ow, hs - oh), 0)
                if scale < 8:
                    self.assertTrue(-(-w // (scale * 2)) < ow or -(-h // (scale * 2)) < oh)   # the largest scale
                full = Image.open(p).convert("RGB")
                red = full.resize((ws, hs), Image.Resampling.BOX).tobytes()
                pick = bytearray()
                for oy in range(oh):
                    sy = ((2 * oy + 1) * hs) // (2 * oh)
                    for ox in range(ow):
                        sx = ((2 * ox + 1) * ws) // (2 * ow)
                        k = (sy * ws + sx) * 3
                        pick += red[k:k + 3]
                self.assertGreaterEqual(psnr(widen(raw), q565(bytes(pick))), 26.0)

    def test_slices(self):
        """rows of MCUs longer than a slice, with restart markers that end inside one: the harness checks every picture
        in slices against the whole decode, and their number"""
        for i, (w, h, ss) in enumerate(((3000, 90, 2), (3100, 40, 0), (1024, 50, 2), (1025, 50, 2), (6200, 33, None))):
            with self.subTest(w=w, h=h, ss=ss):
                p = self.path()
                im = picture(w, h, 90 + i)
                if ss is None:
                    im.convert("L").save(p, quality=80, restart_marker_blocks=37)
                else:
                    im.save(p, quality=80, subsampling=ss, restart_marker_blocks=37)
                self.assertEqual(self.decode(p, seed=i + 1)[0], 0)

    def test_refused(self):
        p = self.path()
        picture(64, 64, 3).save(p, quality=80, progressive=True)
        rc, head, _ = self.decode(p)
        self.assertEqual(rc, 3)
        self.assertEqual(head[:2], [64, 64])
        p = self.path()
        picture(32, 32, 4).convert("CMYK").save(p, quality=80)
        self.assertEqual(self.decode(p)[0], 3)
        p = self.path("bin")
        with open(p, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + bytes(100))
        self.assertEqual(self.decode(p)[0], 2)

    def test_table_slots(self):
        """three Huffman tables kept per class (munix/jpeg.h): a fourth table id takes the slot of the oldest
        definition, and a scan that names the id left without a table is refused, never decoded with another id's
        table; an unused third id or a table defined again decodes as before"""
        p = self.path()
        picture(64, 48, 21).save(p, quality=80, subsampling=2)
        good = open(p, "rb").read()
        rc, head, want = self.decode(p)
        self.assertEqual(rc, 0)

        def segments(b):
            """(marker, offset, end) of each segment up to the SOS"""
            out, i = [], 2
            while i < len(b) and b[i] == 0xFF:
                m = b[i + 1]
                n = struct.unpack(">H", b[i + 2:i + 4])[0]
                out.append((m, i, i + 2 + n))
                if m == 0xDA:
                    break
                i += 2 + n
            return out

        segs = segments(good)
        sos = next(o for m, o, e in segs if m == 0xDA)

        def dc_table(b, tid):
            """the bits and values of DC table tid in b, from its DHT segment"""
            for m, o, e in segments(b):
                if m != 0xC4:
                    continue
                j = o + 4
                while j < e:
                    tc = b[j]
                    bits = b[j + 1:j + 17]
                    n = sum(bits)
                    if tc == tid:
                        return bits, b[j + 17:j + 17 + n]
                    j += 17 + n
            raise AssertionError("no DC table %d" % tid)

        bits, vals = dc_table(good, 0)

        def with_dht(ids):
            body = b"".join(bytes([i]) + bits + vals for i in ids)
            seg = b"\xff\xc4" + struct.pack(">H", 2 + len(body)) + body
            return good[:sos] + seg + good[sos:]

        for ids, ok in (([2], True), ([0], True), ([2, 3], False), ([3, 2], False)):
            q = self.path()
            with open(q, "wb") as f:
                f.write(with_dht(ids))
            rc, _, raw = self.decode(q)
            if ok:                              # an unused third id; table 0 defined again (the same): as before
                self.assertEqual((rc, raw), (0, want), ids)
            else:                               # ids 0-3 all defined: 0's slot was taken, and the scan uses it
                self.assertEqual(rc, 2, ids)
                self.assertEqual(raw, b"", ids)

    def test_damaged(self):
        rnd = random.Random(11)
        p = self.path()
        picture(96, 80, 9).save(p, quality=80, subsampling=2, restart_marker_blocks=3)
        good = open(p, "rb").read()
        for i in range(150):
            b = bytearray(good)
            if i % 3 == 0:
                b = b[:rnd.randrange(2, len(b))]
            else:
                for _ in range(1 + i % 6):
                    b[rnd.randrange(len(b))] = rnd.randrange(256)
            q = self.path()
            with open(q, "wb") as f:
                f.write(b)
            self.decode(q, rnd.choice((240, 32, 7)), seed=i)

    def test_fast_idct_is_exact(self):
        """the even/odd 8-, 4- and 2-point transforms (and the n x n coefficients kept at the reduced scales) give
        the direct sums' result to the bit, at every scale"""
        exe = os.path.join(self.tmp.name, "test_jpeg_direct")
        subprocess.run([CC, "-std=c11", "-O1", "-DJPEG_DIRECT_IDCT", "-Iservices/image/include", "-Iservices/image",
                        "services/image/jpeg.c", "tests/host/test_jpeg.c", "-o", exe], cwd=ROOT, check=True)
        for i, (w, h, ss, q) in enumerate(((64, 48, 0, 95), (200, 150, 2, 75), (33, 17, 1, 100), (96, 96, None, 60))):
            p = self.path()
            im = picture(w, h, 70 + i)
            if ss is None:
                im.convert("L").save(p, quality=q)
            else:
                im.save(p, quality=q, subsampling=ss)
            for box in (4000, max(w, h) // 2, max(w, h) // 4, max(w, h) // 8):   # scales 1, 2, 4, 8
                if box < 1:
                    continue
                a = subprocess.run([self.exe, p, str(box), str(box), p + ".f"], capture_output=True, env=ENV)
                b = subprocess.run([exe, p, str(box), str(box), p + ".d"], capture_output=True)
                self.assertEqual((a.returncode, b.returncode), (0, 0), box)
                self.assertEqual(open(p + ".f", "rb").read(), open(p + ".d", "rb").read(), box)

    def test_tables_up_to_date(self):
        r = subprocess.run(["python3", "-I", "tools/jpegtab.py", "--check"], cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
