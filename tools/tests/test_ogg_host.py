# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The Ogg demultiplexer (coreb/modules/opus/ogg.c) and the Opus packet parser (opus_packet.c), against second
implementations written here from the same prose (RFC 3533 § 5-6, RFC 7845 § 3, RFC 6716 § 3).

* Ogg: files written here (random packet sizes incl. multiples of 255 and empty packets, random page breaks, a second
  logical stream interleaved) must give back exactly the packets written. Damaged copies (bytes changed, pages
  dropped, junk inserted, the file cut) must give what the model reader below gives, packet by packet, with the same
  counts of bad pages and lost packets.
* The CRC (RFC 3533 names only the polynomial): pages of a real file made by ffmpeg must check with MSB-first,
  initial value 0, no final XOR, and with none of the other usual variants. Skipped without ffmpeg.
* Opus packets: random and hand-made packets (the examples of § 3.2) against the model parser; with OPUS_VECTORS set
  (the directory of the official test vectors), every packet of every vector must be well formed.
Under ASan + UBSan."""
import os
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
FRAG_MAX = 8192


# ---- CRC and an Ogg writer ------------------------------------------------------------------------------------
def crc_table(poly, reflect):
    t = []
    for i in range(256):
        if reflect:
            c = i
            for _ in range(8):
                c = (c >> 1) ^ (poly if c & 1 else 0)
        else:
            c = i << 24
            for _ in range(8):
                c = ((c << 1) ^ poly if c & 0x80000000 else c << 1) & 0xFFFFFFFF
        t.append(c)
    return t


T_MSB = crc_table(0x04C11DB7, False)
T_LSB = crc_table(0xEDB88320, True)          # the same polynomial, bit-reversed (LSB first)


def crc(data, init=0, xorout=0, reflect=False):
    c = init
    if reflect:
        for b in data:
            c = (c >> 8) ^ T_LSB[(c ^ b) & 0xFF]
    else:
        for b in data:
            c = ((c << 8) & 0xFFFFFFFF) ^ T_MSB[((c >> 24) ^ b) & 0xFF]
    return c ^ xorout


def page(serial, seq, flags, gran, laces, body):
    h = b"OggS" + bytes([0, flags]) + struct.pack("<qIII", gran, serial, seq, 0) + bytes([len(laces)]) + bytes(laces)
    p = bytearray(h + body)
    struct.pack_into("<I", p, 22, crc(p))
    return bytes(p)


def write_stream(rnd, packets, serial, granules, seq0=0, bos=True, eos=True):
    """pages for one logical stream; returns a list of pages (bytes). Packets are cut into segments; a page is
    closed after a random number of segments (1-255)."""
    segs = []                                    # (lace, bytes, packet index or None if the packet continues)
    for i, pk in enumerate(packets):
        n = len(pk)
        k = 0
        while n - k >= 255:
            segs.append((255, pk[k:k + 255], None))
            k += 255
        segs.append((n - k, pk[k:], i))
    pages = []
    seq = seq0
    cont = False
    j = 0
    while j < len(segs):
        take = min(len(segs) - j, rnd.choice([1, 2, 3, 7, 30, 120, 255]))
        part = segs[j:j + take]
        done = [s[2] for s in part if s[2] is not None]
        gran = granules[done[-1]] if done else -1
        flags = (1 if cont else 0) | (2 if bos and seq == seq0 else 0) | (4 if eos and j + take == len(segs) else 0)
        pages.append(page(serial, seq, flags, gran, [s[0] for s in part], b"".join(s[1] for s in part)))
        cont = part[-1][0] == 255
        seq += 1
        j += take
    return pages


# ---- the model reader --------------------------------------------------------------------------------------------
def model_read(data, magic=b""):
    """RFC 3533 pages + RFC 7845 § 3 continuation rules + the streaming reader's rules (ogg.h), written separately
    as a walk over the whole byte string: a page's packets come out as its body is read, its CRC is judged at its
    end; anything not a page of the followed stream is passed by searching for the next capture pattern."""
    out = []
    bad = lost = 0
    n = len(data)
    i = 0
    lost_sync = False
    serial = None
    seq_next = None
    open_, orphan, frag, ftrunc, ftotal = False, False, b"", False, 0

    def drop_open():
        nonlocal open_, orphan, frag, ftrunc, ftotal, lost
        if open_:
            lost += 1
        open_, orphan, frag, ftrunc, ftotal = False, False, b"", False, 0

    while True:
        if n - i < 27:                           # a header cut by the end (or the clean end)
            if n - i > 0 and not lost_sync:
                bad += 1
            break
        if data[i:i + 4] != b"OggS" or data[i + 4] != 0:
            if not lost_sync:
                lost_sync, bad = True, bad + 1
            k = data.find(b"OggS", i + 1)
            if k < 0:
                break
            i = k
            continue
        nseg = data[i + 26]
        if n - i < 27 + nseg:
            if not lost_sync:
                bad += 1
            break
        flags = data[i + 5]
        gran, sr, seq = struct.unpack_from("<qII", data, i + 6)
        stored = struct.unpack_from("<I", data, i + 22)[0]
        if (sr != serial) if serial is not None else not flags & 2:
            k = data.find(b"OggS", i + 1)        # another stream, or not a stream's start
            if k < 0:
                break
            i = k
            continue
        lost_sync = False
        laces = list(data[i + 27:i + 27 + nseg])
        hdr = bytearray(data[i:i + 27 + nseg])
        hdr[22:26] = b"\0\0\0\0"
        acc = bytearray(hdr)                      # the bytes the CRC covers so far
        pos = i + 27 + nseg
        gap = False
        if serial is not None:
            gap = seq_next is not None and seq != seq_next
            seq_next = (seq + 1) & 0xFFFFFFFF
        if not laces:
            if crc(acc) != stored:
                bad += 1
            i = pos
            continue
        cont_first = False
        if serial is not None:
            cont = bool(flags & 1)
            if open_ and (not cont or gap):
                drop_open()
            if cont:
                cont_first = True
                if not open_:
                    orphan = True
        seg, first, none_out = 0, True, True
        page_done = True
        ended = False
        passed = False
        while seg < nseg:
            m, s = 0, seg
            while s < nseg and laces[s] == 255:
                m, s = m + 255, s + 1
            completes = s < nseg
            if completes:
                m, s = m + laces[s], s + 1
            seg = s
            joined = first and cont_first
            first = False
            is_orphan = joined and orphan
            prefix = frag if joined and not is_orphan else b""
            ptotal = ftotal if joined and not is_orphan else 0
            trunc = joined and not is_orphan and ftrunc
            if pos + m > n:                      # the page is cut by the end of the input
                if not lost_sync:
                    bad += 1
                drop_open()
                ended = True
                break
            piece = data[pos:pos + m]
            pos += m
            acc += piece
            held = prefix if (trunc or is_orphan) else (prefix + piece)[:FRAG_MAX]
            full = ptotal + m
            cut = trunc or len(prefix) + m > FRAG_MAX
            if serial is None:                   # a BOS page: ours if its first packet starts with the magic
                if cont_first or not held.startswith(magic):
                    k = data.find(b"OggS", pos)
                    passed = True
                    if k < 0:
                        ended = True
                    else:
                        i = k
                    break
                serial = sr
                seq_next = (seq + 1) & 0xFFFFFFFF
            if not completes:
                open_ = True
                orphan = is_orphan
                frag = b"" if is_orphan else held
                ftotal = 0 if is_orphan else full
                ftrunc = (not is_orphan) and cut
                continue
            open_, frag, ftotal, ftrunc, orphan = False, b"", 0, False, False
            if is_orphan:
                lost += 1
                continue
            last = all(lv == 255 for lv in laces[s:])
            out.append((held, full, gran, last, bool(flags & 2), bool(flags & 4), cut, none_out))
            none_out = False
        if ended:
            break
        if passed:
            continue
        if crc(acc) != stored:                   # the page's last byte is read: its CRC decides
            bad += 1
            drop_open()
        i = pos
    drop_open()
    return out, bad, lost


# ---- the model Opus packet parser (RFC 6716 § 3) --------------------------------------------------------------------
def model_packet(p):
    n = len(p)
    if n < 1:
        return None
    toc = p[0]
    cfg, st, code = toc >> 3, (toc >> 2) & 1, toc & 3
    if cfg < 12:
        mode, bw, fs = 0, cfg // 4, [480, 960, 1920, 2880][cfg % 4]
    elif cfg < 16:
        mode, bw, fs = 1, 3 if cfg < 14 else 4, [480, 960][cfg % 2]
    else:
        mode, bw, fs = 2, [0, 2, 3, 4][(cfg - 16) // 4], [120, 240, 480, 960][cfg % 4]

    def length(i, end):
        if i >= end:
            return None, i
        b = p[i]
        if b < 252:
            return b, i + 1
        if i + 1 >= end:
            return None, i
        return p[i + 1] * 4 + b, i + 2
    pad = 0
    if code == 0:
        frames = [(1, n - 1)]
    elif code == 1:
        if (n - 1) % 2:
            return None
        h = (n - 1) // 2
        frames = [(1, h), (1 + h, h)]
    elif code == 2:
        l1, i = length(1, n)
        if l1 is None or l1 > n - i:
            return None
        frames = [(i, l1), (i + l1, n - i - l1)]
    else:
        if n < 2:
            return None
        v, pp, m = p[1] >> 7, (p[1] >> 6) & 1, p[1] & 63
        if m == 0 or m * fs > 5760:
            return None
        i = 2
        if pp:
            while True:
                if i >= n:
                    return None
                b = p[i]
                i += 1
                if b == 255:
                    pad += 254
                else:
                    pad += b
                    break
        if (i - 2) + pad > n - 2:                # P <= N - 2
            return None
        end = n - pad
        if not v:
            r = end - i
            if r % m:
                return None
            frames = [(i + k * (r // m), r // m) for k in range(m)]
        else:
            ls = []
            for _ in range(m - 1):
                l_, i = length(i, end)
                if l_ is None:
                    return None
                ls.append(l_)
            if sum(ls) > end - i:
                return None
            ls.append(end - i - sum(ls))
            frames = []
            for l_ in ls:
                frames.append((i, l_))
                i += l_
    if any(l_ > 1275 for _, l_ in frames):
        return None
    return (len(frames), pad, fs, mode, bw, st, frames)


def opus_packet(rnd):
    """a random well-formed Opus packet (RFC 6716 § 3), any config and packing"""
    cfg = rnd.randrange(32)
    fs = model_packet(bytes([cfg << 3]))[2]
    st = rnd.getrandbits(1)
    code = rnd.randrange(4)
    def fr():
        return bytes(rnd.getrandbits(8) for _ in range(rnd.choice([0, 1, rnd.randint(2, 60), rnd.randint(60, 400)])))
    toc = bytes([cfg << 3 | st << 2 | code])
    if code == 0:
        return toc + fr()
    if code == 1:
        f = fr()
        return toc + f + bytes(len(f))
    def ln(n):
        return bytes([n]) if n < 252 else bytes([252 + (n - 252) % 4, (n - 252) // 4])   # n = 4 * b2 + b1
    if code == 2:
        a, b = fr(), fr()
        return toc + ln(len(a)) + a + b
    m = rnd.randint(1, 5760 // fs)
    m = min(m, rnd.choice([1, 2, 3, m]))
    frames = [fr() for _ in range(m)]
    vbr = rnd.getrandbits(1)
    pad = rnd.choice([0, 0, rnd.randint(0, 600)])
    head = bytes([vbr << 7 | (1 if pad else 0) << 6 | m])
    if pad:
        k = pad
        while k >= 255:
            head += b"\xff"
            k -= 254
        head += bytes([k])
    if not vbr:
        frames = [frames[0]] * m
        return toc + head + b"".join(frames) + bytes(pad)
    return toc + head + b"".join(ln(len(f)) for f in frames[:-1]) + b"".join(frames) + bytes(pad)


def opus_head(channels=2, preskip=312, gain=0):
    return b"OpusHead" + struct.pack("<BBHIhB", 1, channels, preskip, 48000, gain, 0)


def oggopus_file(rnd, packets, granules, preskip=312, serial=77):
    tags = b"OpusTags" + struct.pack("<I", 4) + b"test" + struct.pack("<I", 0)
    pages = [page(serial, 0, 2, 0, [len(opus_head(2, preskip))], opus_head(2, preskip))]
    pages += write_stream(rnd, [tags], serial, [0], seq0=1, bos=False, eos=False)
    pages += write_stream(rnd, packets, serial, granules, seq0=len(pages), bos=False, eos=True)
    return b"".join(pages)


def model_timing(data, preskip):
    """RFC 7845 § 4.2-4.5 for the whole stream at once: the decoded samples [preskip, end) are played, where end
    = the samples decoded before the final page + min(its granule - the granule before it, its samples)"""
    out, _, _ = model_read(data, b"OpusHead")
    audio = out[2:]
    durs = []
    for d, full, g, last, bos, eos, trunc, first in audio:
        m = model_packet(d) if d and not trunc else None
        durs.append(m[0] * m[2] if m else 0)
    # pages with completed packets: their granules, in order; the final page's packets
    page_grans = [g for (d, full, g, last, *_r) in audio if last]
    final = [i for i, a in enumerate(audio) if a[5]]
    first_last = next(i for i, a in enumerate(audio) if a[3])
    first_sum = sum(durs[:first_last + 1])
    if not audio[first_last][5] and page_grans[0] < first_sum:
        return "invalid"
    before = sum(durs[:final[0]]) if final else sum(durs)
    final_s = sum(durs[i] for i in final)
    if final:
        g_final = audio[final[-1]][2]
        prev = page_grans[-2] if len(page_grans) > 1 else None
        if prev is None and g_final < preskip:
            return "invalid"
        keep = g_final - (prev if prev is not None else 0)
        end = before + max(0, min(keep, final_s))
    else:
        end = before + final_s
    rows, pos = [], 0
    for n in durs:
        if n == 0:
            continue
        played = min(pos + n, end)               # the packet's samples [pos, played) are inside the stream's end
        skip = min(max(0, preskip - pos), max(0, played - pos))
        rows.append((n, skip, max(0, played - max(pos, preskip))))
        pos += n
    return rows


class OggHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CC:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_ogg")
        subprocess.run([CC, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Icoreb/modules/opus", "coreb/modules/opus/ogg.c",
                        "coreb/modules/opus/opus_packet.c", "coreb/modules/opus/opus_ogg.c", "tests/host/test_ogg.c", "-o", cls.exe],
                       cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_ogg(self, data, magic=""):
        fp = os.path.join(self.tmp.name, "s.ogg")
        with open(fp, "wb") as f:
            f.write(data)
        r = subprocess.run([self.exe, "ogg", fp] + ([magic] if magic else []), capture_output=True, text=True,
                           timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        pk, end = [], None
        for ln in r.stdout.split("\n"):
            f = ln.split()
            if f and f[0] == "P":
                pk.append(tuple(int(x) for x in f[1:11]))
            elif f and f[0] == "E":
                end = (int(f[1]), int(f[2]))
        return pk, end

    @staticmethod
    def fnv(b):
        h = 2166136261
        for x in b:
            h = ((h ^ x) * 16777619) & 0xFFFFFFFF
        return h

    def expect(self, model):
        out, bad, lost = model
        rows = [(len(d), full, (g >> 32) & 0xFFFFFFFF, g & 0xFFFFFFFF, int(la), int(b), int(e), int(t), int(fi),
                 self.fnv(d)) for (d, full, g, la, b, e, t, fi) in out]
        return rows, (bad, lost)

    def random_packets(self, rnd, count):
        sizes = []
        for _ in range(count):
            sizes.append(rnd.choice([0, 1, 2, rnd.randint(3, 300), 255, 510, 765, rnd.randint(300, 3000),
                                     rnd.randint(3000, 9000), rnd.randint(8000, 20000)]))
        return [bytes(rnd.getrandbits(8) for _ in range(s)) for s in sizes]

    def make_file(self, rnd, count, other=False):
        pk = self.random_packets(rnd, count)
        gr = [960 * (i + 1) for i in range(count)]
        pages = write_stream(rnd, pk, 0x1234, gr)
        if other:                                # a second logical stream, its pages interleaved
            o = write_stream(rnd, self.random_packets(rnd, count // 2 + 1), 0x9999, gr)
            merged = [pages.pop(0)]              # ours starts first
            while pages or o:
                src = pages if (pages and (not o or rnd.random() < 0.6)) else o
                merged.append(src.pop(0))
            return pk, merged
        return pk, pages

    def test_clean_files_give_back_every_packet(self):
        rnd = random.Random(3533)
        for case in range(60):
            pk, pages = self.make_file(rnd, rnd.randint(1, 40), other=case % 3 == 0)
            rows, end = self.run_ogg(b"".join(pages))
            self.assertEqual(end, (0, 0), case)
            self.assertEqual(len(rows), len(pk), case)
            # a packet comes back whole unless it is longer than FRAG_MAX (on one page or several)
            for want, got in zip(pk, rows):
                self.assertEqual(got[1], len(want), case)                     # the real length, always
                if got[7]:
                    self.assertGreater(len(want), FRAG_MAX)
                    self.assertEqual(got[0], FRAG_MAX)
                    self.assertEqual(got[9], self.fnv(want[:FRAG_MAX]))
                else:
                    self.assertEqual((got[0], got[9]), (len(want), self.fnv(want)), case)
            self.assertEqual(rows, self.expect(model_read(b"".join(pages)))[0], case)

    def test_the_stream_is_chosen_by_its_magic(self):
        """a foreign stream starting first is skipped; ours (first packet "OpusHead...") is followed"""
        rnd = random.Random(1)
        ours = [b"OpusHead" + bytes(11)] + self.random_packets(rnd, 20)
        other = [b"fishead\0" + bytes(40)] + self.random_packets(rnd, 20)
        gr = [960 * (i + 1) for i in range(21)]
        a, b = write_stream(rnd, ours, 7, gr), write_stream(rnd, other, 8, gr)
        merged = [b.pop(0), a.pop(0)]
        while a or b:
            merged.append((a if a and (not b or rnd.random() < 0.5) else b).pop(0))
        data = b"".join(merged)
        rows, end = self.run_ogg(data, "OpusHead")
        self.assertEqual(end, (0, 0))
        self.assertEqual(rows, self.expect(model_read(data, b"OpusHead"))[0])
        self.assertEqual(rows[0][9], self.fnv(ours[0]))
        rows, _ = self.run_ogg(data)                     # no magic: the first stream that starts
        self.assertEqual(rows[0][9], self.fnv(other[0]))

    def test_damaged_files_match_the_model(self):
        rnd = random.Random(7845)
        for case in range(200):
            _, pages = self.make_file(rnd, rnd.randint(1, 30), other=case % 4 == 0)
            kind = case % 5
            if kind == 0 and len(pages) > 1:     # a page lost
                del pages[rnd.randrange(len(pages))]
            data = bytearray(b"".join(pages))
            if kind == 1:                        # bytes changed
                for _ in range(rnd.randint(1, 4)):
                    data[rnd.randrange(len(data))] ^= 1 << rnd.randrange(8)
            elif kind == 2:                      # junk inserted (with a false capture pattern sometimes)
                at = rnd.randrange(len(data) + 1)
                junk = bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 5000)))
                if rnd.random() < 0.5:
                    junk = junk[:len(junk) // 2] + b"OggS" + junk[len(junk) // 2:]
                data[at:at] = junk
            elif kind == 3:                      # the file cut
                data = data[:rnd.randrange(len(data) + 1)]
            elif kind == 4:                      # junk in front
                data[0:0] = bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 300)))
            rows, end = self.run_ogg(bytes(data))
            want_rows, want_end = self.expect(model_read(bytes(data)))
            self.assertEqual(rows, want_rows, case)
            self.assertEqual(end, want_end, case)

    def test_crc_parameters_on_a_real_file(self):
        """RFC 3533 names only the polynomial: settle the rest on pages ffmpeg wrote"""
        ff = shutil.which("ffmpeg")
        if not ff:
            self.skipTest("no ffmpeg")
        fp = os.path.join(self.tmp.name, "real.opus")
        r = subprocess.run([ff, "-v", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=440:duration=7",
                            "-ac", "2", "-c:a", "libopus", "-b:a", "96k", fp], capture_output=True)
        if r.returncode:
            self.skipTest("ffmpeg cannot write Opus here")
        with open(fp, "rb") as f:
            data = f.read()
        i = 0
        pages = 0
        while i < len(data):
            self.assertEqual(data[i:i + 4], b"OggS")
            nseg = data[i + 26]
            size = 27 + nseg + sum(data[i + 27:i + 27 + nseg])
            p = bytearray(data[i:i + size])
            stored = struct.unpack_from("<I", p, 22)[0]
            p[22:26] = b"\0\0\0\0"
            self.assertEqual(crc(p), stored)                                    # MSB first, init 0, no XOR
            for variant in [dict(init=0xFFFFFFFF), dict(xorout=0xFFFFFFFF), dict(init=0xFFFFFFFF, xorout=0xFFFFFFFF),
                            dict(reflect=True), dict(reflect=True, init=0xFFFFFFFF, xorout=0xFFFFFFFF)]:
                self.assertNotEqual(crc(p, **variant), stored, variant)
            pages += 1
            i += size
        self.assertGreater(pages, 3)
        rows, end = self.run_ogg(data)
        self.assertEqual(end, (0, 0))
        self.assertTrue(bytes(data[28:36]).startswith(b"OpusHead"))
        r = subprocess.run([self.exe, "ogg", fp], capture_output=True, text=True, timeout=120)
        samples = [int(ln.split()[11]) for ln in r.stdout.split("\n") if ln.startswith("P ")]
        audio = [row + (n,) for row, n in zip(rows, samples)][2:]
        self.assertTrue(audio and all(r[10] for r in audio))                       # every audio packet well formed
        # RFC 7845 § 4: each page's granule = the one before + the samples of the packets completed on it
        prev, acc = None, 0
        for r in audio:
            acc += r[10]
            if r[4]:
                g = r[2] << 32 | r[3]
                if prev is not None and not r[6]:
                    self.assertEqual(g, prev + acc)
                prev, acc = g, 0

    # ---- Opus in Ogg ----
    def run_oo(self, data):
        fp = os.path.join(self.tmp.name, "o.opus")
        with open(fp, "wb") as f:
            f.write(data)
        r = subprocess.run([self.exe, "oo", fp], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        lines = r.stdout.split("\n")
        head = lines[0].split()[1:]
        rows = [tuple(int(x) for x in ln.split()[1:4]) for ln in lines if ln.startswith("A ")]
        end = [ln.split()[1:] for ln in lines if ln.startswith("E ")]
        return head, rows, (tuple(int(x) for x in end[0]) if end else None)

    def test_opus_timing_against_the_model(self):
        rnd = random.Random(48000)
        invalid = 0
        for case in range(250):
            n = rnd.randint(1, 40)
            pk = [opus_packet(rnd) for _ in range(n)]
            self.assertTrue(all(model_packet(p) for p in pk))                # the generator makes valid ones
            durs = [model_packet(p)[0] * model_packet(p)[2] for p in pk]
            start = rnd.choice([0, 0, 0, rnd.randint(1, 5000)])       # a cropped start (§ 4.5)
            if case % 25 == 0:
                start = -rnd.randint(1, 3000)                           # invalid: below what completes
            gr, acc = [], start
            for dur in durs:
                acc += dur
                gr.append(acc)
            gr[-1] -= rnd.choice([0, 0, rnd.randint(0, durs[-1])])     # end trimming (§ 4.4)
            gr = [max(g, 0) for g in gr]
            preskip = rnd.choice([0, 312, 3840, rnd.randint(0, 20000)])
            data = oggopus_file(rnd, pk, gr, preskip)
            head, rows, end = self.run_oo(data)
            self.assertEqual(head, ["2", str(preskip), "0", "0"], case)
            want = model_timing(data, preskip)
            if want == "invalid":
                invalid += 1
                self.assertEqual(end[1], -2, case)
                continue
            self.assertEqual(end, (0, 0), case)
            self.assertEqual(rows, want, case)
            self.assertEqual(sum(r[0] for r in rows), sum(durs), case)
        self.assertGreater(invalid, 3)

    def test_opus_real_files_play_their_exact_length(self):
        """files ffmpeg wrote: the samples kept are the source's length to the sample (RFC 7845 § 4.2-4.4)"""
        ff = shutil.which("ffmpeg")
        if not ff:
            self.skipTest("no ffmpeg")
        for dur, ch, br in [("7", 2, "96k"), ("1.2345", 1, "32k"), ("0.01", 2, "128k"), ("3.3", 2, "256k")]:
            fp = os.path.join(self.tmp.name, "real.opus")
            r = subprocess.run([ff, "-v", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=1000:duration=" + dur,
                                "-ac", str(ch), "-c:a", "libopus", "-b:a", br, fp], capture_output=True)
            if r.returncode:
                self.skipTest("ffmpeg cannot write Opus here")
            with open(fp, "rb") as f:
                head, rows, end = self.run_oo(f.read())
            self.assertEqual(head[0], str(ch))
            self.assertEqual(end, (0, 0))
            self.assertEqual(sum(r[2] for r in rows), round(float(dur) * 48000), (dur, ch, br))

    # ---- Opus packets ----
    def run_pkt(self, packets):
        fp = os.path.join(self.tmp.name, "p.bin")
        with open(fp, "wb") as f:
            for p in packets:
                f.write(struct.pack(">H", len(p)) + p)
        r = subprocess.run([self.exe, "pkt", fp], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        return r.stdout.split("\n")[:len(packets)]

    @staticmethod
    def fmt(m):
        if m is None:
            return "-1"
        nf, pad, fs, mode, bw, st, frames = m
        return " ".join(map(str, [nf, pad, fs, mode, bw, st])) + "".join(" %d:%d" % f for f in frames)

    def test_packets_against_the_model(self):
        rnd = random.Random(6716)
        pk = [b"", bytes([0x08]), bytes([0x0A]), bytes([0x0A, 0, 0]) , bytes([0x0A, 5]), bytes([0x0A, 252]),
              bytes([0x09]), bytes([0x09, 1]), bytes([0x09, 1, 2])]
        # § 3.2.5's examples: 255 and 256 bytes of padding
        pk.append(bytes([0x0B, 0x41, 254]) + bytes(10) + bytes(254))
        pk.append(bytes([0x0B, 0x41, 255, 0]) + bytes(10) + bytes(254))
        for _ in range(6000):
            code = rnd.randrange(4)
            cfg = rnd.randrange(32)
            body = bytes(rnd.getrandbits(8) for _ in range(rnd.choice([0, 1, 2, 3, rnd.randint(4, 40),
                                                                        rnd.randint(40, 3000)])))
            if code == 3 and body and rnd.random() < 0.8:
                body = bytes([rnd.getrandbits(8) & 0xC0 | rnd.randint(1, 8)]) + body[1:]
            pk.append(bytes([cfg << 3 | rnd.getrandbits(1) << 2 | code]) + body)
        got = self.run_pkt(pk)
        for p, g in zip(pk, got):
            self.assertEqual(g, self.fmt(model_packet(p)), p[:8].hex())
        self.assertTrue(sum(1 for g in got if g != "-1") > 1000)       # the random cases reach both outcomes
        self.assertTrue(sum(1 for g in got if g == "-1") > 300)

    def test_the_official_vectors_are_well_formed(self):
        d = os.environ.get("OPUS_VECTORS")
        if not d or not os.path.isdir(d):
            self.skipTest("OPUS_VECTORS not set")
        for k in range(1, 13):
            with open(os.path.join(d, "testvector%02d.bit" % k), "rb") as f:
                data = f.read()
            i, pk = 0, []
            while i + 8 <= len(data):
                n = struct.unpack_from(">I", data, i)[0]
                pk.append(data[i + 8:i + 8 + n])
                i += 8 + n
            got = self.run_pkt(pk)
            for p, g in zip(pk, got):
                if p:                            # an empty record is a lost packet, not an Opus packet
                    self.assertNotEqual(g, "-1", (k, p[:4].hex()))
                self.assertEqual(g, self.fmt(model_packet(p)))


if __name__ == "__main__":
    unittest.main()
