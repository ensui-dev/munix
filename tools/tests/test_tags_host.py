# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The tag readers (services/library/tags.c, M12a part 2) on the host, under ASan + UBSan: hand-built ID3v2.2 / 2.3
/ 2.4 tags (every text encoding, unsynchronisation, an extended header, a data length indicator, a large picture
frame that must be skipped unread), ID3v1, FLAC Vorbis comments (also behind an ID3v2 tag), WAV RIFF INFO and an
"id3 " chunk; tags written by lame, flac and ffmpeg when they are installed; then truncated and mutated files, which
must never upset the sanitizers."""
import os
import random
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


def syncsafe(n):
    return bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])


def frame(ver, fid, data, flags=0):
    if ver == 2:
        return fid.encode() + struct.pack(">I", len(data))[1:] + data
    size = syncsafe(len(data)) if ver == 4 else struct.pack(">I", len(data))
    return fid.encode() + size + struct.pack(">H", flags) + data


def syncsafe_of(n):                             # the synchsafe reading of a plain size
    return (((n >> 24) & 127) << 21 | ((n >> 16) & 127) << 14 | ((n >> 8) & 127) << 7 | (n & 127)).to_bytes(4, "big")


def id3(ver, frames, flags=0, pad=64, ext=b""):
    body = ext + b"".join(frames) + b"\0" * pad
    return b"ID3" + bytes([ver, 0, flags]) + syncsafe(len(body)) + body


def text(enc, s):
    if enc == 0:
        return b"\0" + s.encode("latin-1")
    if enc == 1:
        return b"\1" + b"\xff\xfe" + s.encode("utf-16-le")
    if enc == 2:
        return b"\2" + s.encode("utf-16-be")
    return b"\3" + s.encode("utf-8")


def atom(kind, *body, wide=False):
    b = b"".join(body)
    k = kind.encode("latin-1")
    return struct.pack(">I", 1) + k + struct.pack(">Q", 16 + len(b)) + b if wide else struct.pack(">I", 8 + len(b)) + k + b


def item(kind, data, typ=1):
    return atom(kind, atom("data", struct.pack(">II", typ, 0), data))


def mvhd(rate, n, v=0):
    t = struct.pack(">QQIQ", 0, 0, rate, n) if v else struct.pack(">IIII", 0, 0, rate, n)
    return atom("mvhd", bytes([v, 0, 0, 0]), t, bytes(80))


def m4a(items, head=mvhd(44100, 44100 * 200), qt=False, last=False, wide=False):
    ver = b"" if qt else bytes(4)
    moov = atom("moov", head, atom("trak", bytes(90)),
                atom("udta", atom("name", b"x"), atom("meta", ver, atom("hdlr", bytes(25)), atom("ilst", *items))))
    mdat = atom("mdat", b"\x21" * 3000, wide=wide)
    return atom("ftyp", b"M4A \0\0\0\0") + (mdat + moov if last else moov + mdat)


def id3v1(title, artist, album, year, track):
    def f(s, n):
        return s.encode("latin-1")[:n].ljust(n, b" ")
    return b"TAG" + f(title, 30) + f(artist, 30) + f(album, 30) + f(year, 4) + b"\0" * 28 + b"\0" + bytes([track]) + b"\0"


def vorbis_block(comments, last=True):
    vendor = b"munix test"
    body = struct.pack("<I", len(vendor)) + vendor + struct.pack("<I", len(comments))
    for c in comments:
        b = c if isinstance(c, bytes) else c.encode("utf-8")    # (bytes: raw, possibly invalid UTF-8)
        body += struct.pack("<I", len(b)) + b
    return bytes([0x84 if last else 0x04]) + struct.pack(">I", len(body))[1:] + body


def flac(comments, prefix=b""):
    streaminfo = bytes([0x00]) + struct.pack(">I", 34)[1:] + b"\0" * 34
    return prefix + b"fLaC" + streaminfo + vorbis_block(comments) + b"\xff\xf8" + b"\0" * 64


def riff(info=None, id3chunk=None):
    chunks = b"fmt " + struct.pack("<I", 16) + struct.pack("<HHIIHH", 1, 2, 44100, 176400, 4, 16)
    if info:
        sub = b""
        for k, v in info:
            d = v.encode("latin-1") + b"\0"
            sub += k.encode() + struct.pack("<I", len(d)) + d + (b"\0" if len(d) & 1 else b"")
        chunks += b"LIST" + struct.pack("<I", 4 + len(sub)) + b"INFO" + sub
    chunks += b"data" + struct.pack("<I", 8) + b"\0" * 8
    if id3chunk:
        chunks += b"id3 " + struct.pack("<I", len(id3chunk)) + id3chunk + (b"\0" if len(id3chunk) & 1 else b"")
    return b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks


MP3_BODY = b"\xff\xfb\x90\x00" + b"\0" * 400


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class TagsHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="munix-tags-")
        cls.exe = os.path.join(cls.tmp, "test_tags")
        subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Iservices/library/include", "-Iservices/library/index/include", "services/library/tags.c", "services/library/index/tagslib.c",
                        "tests/host/test_tags.c", "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def read(self, *blobs):
        paths = []
        for i, b in enumerate(blobs):
            p = os.path.join(self.tmp, f"f{i}.bin")
            with open(p, "wb") as f:
                f.write(b)
            paths.append(p)
        r = subprocess.run([self.exe, *paths], capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        out = []
        for line in r.stdout.decode("utf-8", errors="replace").split("\n")[:-1]:
            f = line.split("|")
            out.append((int(f[0]), f[1], f[2], f[3], int(f[4]), int(f[5])))
        return out

    def test_id3v2_versions_and_encodings(self):
        pic = frame(3, "APIC", b"\0image/jpeg\0\3\0" + os.urandom(200000))     # skipped unread
        cases = [
            (id3(3, [frame(3, "TIT2", text(1, "Śpiew ♪")), frame(3, "TPE1", text(0, "Café")), pic,
                     frame(3, "TALB", text(1, "Album")), frame(3, "TRCK", text(0, "7/12")), frame(3, "TYER", text(0, "1999"))]),
             (1, "Śpiew ♪", "Café", "Album", 7, 1999)),
            (id3(4, [frame(4, "TIT2", text(3, "日本語のタイトル")), frame(4, "TPE1", text(2, "Ärtist")),
                     frame(4, "TALB", text(3, "Ålbum")), frame(4, "TDRC", text(3, "2021-05-01")), frame(4, "TRCK", text(3, "3"))]),
             (1, "日本語のタイトル", "Ärtist", "Ålbum", 3, 2021)),
            (id3(2, [frame(2, "TT2", text(0, "Two")), frame(2, "TP1", text(0, "Old")), frame(2, "TAL", text(0, "V22")),
                     frame(2, "TRK", text(0, "9"))]),
             (1, "Two", "Old", "V22", 9, 0)),
            # extended header (v2.3: size excludes itself) and a v2.4 frame with a data length indicator
            (id3(3, [frame(3, "TIT2", text(0, "Ext"))], flags=0x40, ext=struct.pack(">I", 6) + b"\0" * 6),
             (1, "Ext", "", "", 0, 0)),
            (id3(4, [frame(4, "TIT2", struct.pack(">I", 4) + text(0, "DLI"), flags=0x0001)]), (1, "DLI", "", "", 0, 0)),
            # a surrogate pair (U+1D11E) in UTF-16
            (id3(3, [frame(3, "TIT2", text(1, "G clef 𝄞"))]), (1, "G clef 𝄞", "", "", 0, 0)),
        ]
        got = self.read(*[c[0] + MP3_BODY for c in cases])
        for (blob, want), g in zip(cases, got):
            self.assertEqual(g, want)

    def fmt(self, blob):
        """rate, frames, channels, bits as the header says (tags_format)"""
        p = os.path.join(self.tmp, "fmt.bin")
        with open(p, "wb") as f:
            f.write(blob)
        r = subprocess.run([self.exe, p], capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        return tuple(int(x) for x in r.stdout.decode("utf-8", errors="replace").rstrip("\n").split("|")[11:15])

    def test_format_made_by_hand(self):
        def dsf(fs, count, ch=2):
            return (b"DSD " + struct.pack("<QQQ", 28, 0, 0) + b"fmt " +
                    struct.pack("<QIIIIIIQII", 52, 1, 0, 2, ch, fs, 1, count, 4096, 0) + b"data" + struct.pack("<Q", 12))
        self.assertEqual(self.fmt(dsf(2822400, 2822400 * 3)), (88200, 88200 * 3, 2, 1))
        self.assertEqual(self.fmt(dsf(5644800, 5644800 * 1000, 1)), (88200, 88200000, 1, 1))   # (more than 32 bits)
        self.assertEqual(self.fmt(dsf(11289600, 100)), (0, 0, 0, 0))                           # DSD256: not played
        self.assertEqual(self.fmt(riff()), (44100, 2, 2, 16))
        self.assertEqual(self.fmt(b"OggS" + bytes(24) + b"OpusHead\x01\x02" + bytes(20)), (48000, 0, 2, 16))
        h = b"\xff\xfb\x90\x00"                  # MPEG-1, 128 kbit/s, 44.1 kHz: 417 bytes a frame
        body = (h + bytes(413)) * 100
        for pre in (b"", id3(3, [frame(3, "TIT2", text(0, "x"))]), id3(4, []) + id3(3, []), bytes(1000), b"\xff\xfb\x90\x00junk"):
            self.assertEqual(self.fmt(pre + body)[:1] + self.fmt(pre + body)[2:], (44100, 2, 16))
            self.assertAlmostEqual(self.fmt(pre + body)[1], 115200, delta=300)   # (no padding: a bit short)
        xing = h + bytes(32) + b"Xing" + struct.pack(">II", 1, 500) + bytes(413 - 44)
        self.assertEqual(self.fmt(xing + body), (44100, 500 * 1152, 2, 16))
        for b in (b"", b"ID3", b"fLaC", b"RIFF1234WAVE", b"DSD " + bytes(30), os.urandom(3), bytes(5000), h + bytes(40)):
            self.assertEqual(self.fmt(b), (0, 0, 0, 0))

    @unittest.skipUnless(shutil.which("ffmpeg"), "needs ffmpeg")
    def test_format_of_real_files(self):
        def make(name, *opts, rate=44100, ch=2, d="3.7"):
            p = os.path.join(self.tmp, name)
            r = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i",
                                f"sine=f=440:r={rate}:d={d}", "-ac", str(ch), *opts, p], capture_output=True)
            if r.returncode:
                return None                      # (an encoder this ffmpeg lacks)
            with open(p, "rb") as f:
                return f.read()
        for rate, fmt, bits in ((44100, "s16", 16), (96000, "s32", 24), (192000, "s32", 24), (48000, "s16", 16)):
            for ch in (1, 2):
                n = rate * 37 // 10
                self.assertEqual(self.fmt(make("a.flac", "-sample_fmt", fmt, rate=rate, ch=ch)), (rate, n, ch, bits))
                self.assertEqual(self.fmt(make("a.wav", "-c:a", f"pcm_s{bits}le", rate=rate, ch=ch)), (rate, n, ch, bits))
        for rate in (44100, 48000, 32000, 22050, 24000):
            for ch in (1, 2):
                for o in (["-b:a", "128k"], ["-q:a", "4"], ["-b:a", "96k", "-write_xing", "0"]):
                    b = make("a.mp3", "-c:a", "libmp3lame", *o, rate=rate, ch=ch)
                    if b is None:
                        continue
                    with self.subTest(rate=rate, ch=ch, o=o):
                        r = self.fmt(b)
                        self.assertEqual((r[0], r[2], r[3]), (rate, ch, 16))
                        self.assertAlmostEqual(r[1] / rate, 3.7, delta=0.15)
        b = make("a.opus", "-c:a", "libopus", rate=48000)
        if b is not None:
            self.assertEqual(self.fmt(b), (48000, 0, 2, 16))

    def test_unsynchronisation(self):
        raw = text(0, "\xffun\xffsync")
        uns = raw.replace(b"\xff", b"\xff\0")
        g = self.read(id3(3, [frame(3, "TIT2", uns)], flags=0x80) + MP3_BODY)[0]
        self.assertEqual(g[1], "\u00ffun\u00ffsync")

    def lib(self, *blobs):
        """title, artist, album, album artist, genre, disc as the library gets them"""
        paths = []
        for i, b in enumerate(blobs):
            p = os.path.join(self.tmp, f"l{i}.bin")
            with open(p, "wb") as f:
                f.write(b)
            paths.append(p)
        r = subprocess.run([self.exe, *paths], capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        rows = [x.split("|") for x in r.stdout.decode("utf-8").split("\n")[:-1]]
        self.sorts = [tuple(x[-10:-6]) for x in rows]
        return [(*x[-6:-1], int(x[-1])) for x in rows]

    def test_library_fields(self):
        v23 = id3(3, [frame(3, "TIT2", text(0, "T")), frame(3, "TPE1", text(0, "A")), frame(3, "TALB", text(0, "B")),
                      frame(3, "TPE2", text(1, "合唱団")), frame(3, "TCON", text(0, "(17)")), frame(3, "TPOS", text(0, "2/3"))])
        v22 = id3(2, [frame(2, "TT2", text(0, "T")), frame(2, "TP2", text(0, "AA")), frame(2, "TCO", text(0, "Shoegaze")),
                      frame(2, "TPA", text(0, "1"))])
        fl = flac(["TITLE=T", "ARTIST=First", "ARTIST=Second", "ALBUMARTIST=AA", "genre=Dub", "GENRE=Pop", "DISCNUMBER=4"])
        fl2 = flac(["TITLE=T", "Album Artist=Spaced", "DISCNUMBER=1/2"])
        wav = riff(info=[("INAM", "T"), ("IGNR", "Folk"), ("IPRT", "5")])
        v1 = MP3_BODY + id3v1("T", "A", "B", "1990", 3)[:-1] + bytes([79])
        got = self.lib(v23 + MP3_BODY, v22 + MP3_BODY, fl, fl2, wav, v1)
        self.assertEqual(got, [("T", "A", "B", "合唱団", "Rock", 2), ("T", "", "", "AA", "Shoegaze", 1),
                               ("T", "First", "", "AA", "Dub", 4), ("T", "", "", "Spaced", "", 1),
                               ("T", "", "", "", "Folk", 0), ("T", "A", "B", "", "Hard Rock", 0)])

    def test_names_to_sort_by(self):
        want = ("よぞら", "ほしのまい", "ナミ", "うみ")
        ids = {2: ("TST", "TSP", "TSA", "TS2"), 3: ("TSOT", "TSOP", "TSOA", "TSO2"), 4: ("TSOT", "TSOP", "TSOA", "TSO2")}
        files = [id3(v, [frame(v, k, text(3 if v == 4 else 1, s)) for k, s in zip(ids[v], want)]) + MP3_BODY for v in ids]
        files.append(flac([k + "=" + s for k, s in zip(("TITLESORT", "artistsort", "AlbumSort", "ALBUMARTISTSORT"), want)]))
        files.append(m4a([item(k, s.encode()) for k, s in zip(("sonm", "soar", "soal", "soaa"), want)]))
        self.assertEqual(self.lib(*files), [("", "", "", "", "", 0)] * 5)
        self.assertEqual(self.sorts, [want] * 5)
        self.lib(flac(["TITLESORT=" + "あ" * 40, "TITLESORT=b"]), MP3_BODY)     # cut between characters; the first one counts
        self.assertEqual(self.sorts, [("あ" * 15, "", "", ""), ("", "", "", "")])

    def test_genre_forms(self):
        want = {"17": "Rock", "(0)": "Blues", "(17)Rock": "Rock", "(4)Eurodisco": "Eurodisco", "(51)(39)": "Techno-Industrial",
                "((Foo)": "(Foo)", "(RX)(8)": "Jazz", "(200)": "", "255": "", "99999": "99999", "80s": "80s", "(80s)": "(80s)",
                "(": "(", "()": "()", "": "", "Rock": "Rock", "(79)": "Hard Rock"}
        got = self.lib(*[id3(3, [frame(3, "TIT2", text(0, "T")), frame(3, "TCON", text(0, g))]) + MP3_BODY for g in want])
        self.assertEqual([g[4] for g in got], list(want.values()))
        # several genres in v2.4, apart by a zero: the first
        self.assertEqual(self.lib(id3(4, [frame(4, "TCON", text(3, "Dub\0Pop"))]) + MP3_BODY)[0][4], "Dub")

    def test_library_text_ends_with_an_ellipsis(self):
        cases = {"x" * 63: "x" * 63, "x" * 64: "x" * 60 + "…", "x" * 63 + "   ": "x" * 63, "日" * 21: "日" * 21,
                 "日" * 22: "日" * 20 + "…", "𝄞" * 16: "𝄞" * 15 + "…", "x" * 58 + "  " + "y" * 9: "x" * 58 + "…",
                 "é" * 600: "é" * 30 + "…"}
        for enc in (1, 2, 3):
            ver = 3 if enc == 1 else 4
            got = self.lib(*[id3(ver, [frame(ver, "TIT2", text(enc, k))]) + MP3_BODY for k in cases])
            self.assertEqual([g[0] for g in got], list(cases.values()))
        self.assertEqual(self.read(id3(4, [frame(4, "TIT2", text(3, "日" * 22))]) + MP3_BODY)[0][1], "日" * 15)

    def test_opus(self):
        def page(serial, seq, data, flags=0, more=False):
            """data as one packet's bytes; more: it goes on in the next page (whole segments of 255 only)"""
            assert not more or len(data) % 255 == 0
            seg = bytes([255] * (len(data) // 255)) + (b"" if more else bytes([len(data) % 255]))
            return b"OggS\0" + bytes([flags]) + b"\0" * 8 + struct.pack("<III", serial, seq, 0) + bytes([len(seg)]) + seg + data
        head = page(7, 0, b"OpusHead" + bytes([1, 2]) + b"\0" * 9, 2)

        def opus(comments, split=0, other=b""):
            body = b"OpusTags" + struct.pack("<I", 4) + b"test" + struct.pack("<I", len(comments))
            for c in comments:
                body += struct.pack("<I", len(c.encode())) + c.encode()
            if not split:
                return head + other + page(7, 1, body) + page(7, 2, b"\0" * 99)
            out, k = head, 1
            while len(body) >= split:
                out += page(7, k, body[:split], k > 1, True) + other
                body, k = body[split:], k + 1
            return out + page(7, k, body, 1) + page(7, k + 1, b"\0" * 99)
        tags = ["TITLE=" + "日本" * 3, "x=" + "p" * 1500, "ARTIST=A", "ALBUM=B", "ALBUMARTIST=C", "GENRE=D", "DISCNUMBER=2",
                "TRACKNUMBER=9", "DATE=2020-02-02"]
        blobs = [opus(tags), opus(tags, 255), opus(tags, 510), opus(tags, 255, page(9, 0, b"other"))]
        for g in self.read(*blobs):
            self.assertEqual(g, (4, "日本" * 3, "A", "B", 9, 2020))
        for g in self.lib(*blobs):
            self.assertEqual(g, ("日本" * 3, "A", "B", "C", "D", 2))
        # the packet ends: nothing behind it is taken for a comment
        short = head + page(7, 1, b"OpusTags" + struct.pack("<II", 0, 5) + struct.pack("<I", 7) + b"TITLE=T")
        self.assertEqual(self.read(short + page(7, 2, struct.pack("<I", 8) + b"ARTIST=X"))[0][:3], (4, "T", ""))
        self.assertEqual(self.read(head + page(8, 1, b"OpusTags" + b"\0" * 8))[0][0], 0)       # not this stream's

    def secs(self, *blobs):
        """the length in seconds and the bytes read for it"""
        paths = []
        for i, b in enumerate(blobs):
            paths.append(os.path.join(self.tmp, f"s{i}.bin"))
            with open(paths[-1], "wb") as f:
                f.write(b)
        r = subprocess.run([self.exe, "-s", *paths], capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        return [tuple(int(x) for x in row.split("|")) for row in r.stdout.decode().split()]

    def test_mp4(self):
        items = [item("\xa9nam", "日本語".encode()), item("\xa9ART", b"A"), item("\xa9ART", b"Second"), item("----", b"no"),
                 item("\xa9alb", "Café".encode("utf-16-be"), 2), item("aART", b"AA"), item("gnre", struct.pack(">H", 18), 0),
                 item("trkn", struct.pack(">HHHH", 0, 7, 12, 0), 0), item("disk", struct.pack(">HHH", 0, 2, 3), 0),
                 item("\xa9day", b"2019-05-01T07:00:00Z")]
        forms = [m4a(items), m4a(items, last=True), m4a(items, qt=True), m4a(items, last=True, wide=True)]
        for g in self.read(*forms):
            self.assertEqual(g, (16, "日本語", "A", "Café", 7, 2019))
        for g in self.lib(*forms):
            self.assertEqual(g, ("日本語", "A", "Café", "AA", "Rock", 2))
        self.assertEqual([x[0] for x in self.secs(*forms)], [200] * 4)
        self.assertEqual(self.lib(m4a([item("\xa9gen", b"Dub"), item("gnre", b"\0\1", 0)]))[0][4], "Dub")
        self.assertEqual(self.lib(m4a([item("gnre", b"\0\0", 0), item("\xa9nam", b"x" * 900)]))[0][:5:4], ("x" * 60 + "…", ""))
        self.assertEqual(self.read(m4a([]), m4a([atom("\xa9nam"), item("\xa9nam", b"TT", 21), item("trkn", b"\0", 0)])),
                         [(16, "", "", "", 0, 0)] * 2)
        far = m4a(items, last=True, wide=True)      # a box said to be longer than 4 GB
        k = far.index(b"mdat") + 7
        self.assertEqual((self.secs(far[:k] + b"\1" + far[k + 1:])[0][0], self.read(far[:k] + b"\1" + far[k + 1:])[0][0]), (0, 0))
        # the cover: its kind and its very bytes
        for typ, kind in ((13, 1), (14, 2), (27, 3)):
            pic = os.urandom(5000)
            blob = m4a([item("covr", pic, typ)])
            p = os.path.join(self.tmp, "cover.bin")
            with open(p, "wb") as f:
                f.write(blob)
            c = [int(x) for x in subprocess.run([self.exe, p], capture_output=True).stdout.decode().split("|")[6:10]]
            self.assertEqual((c[0], c[1], blob[c[2]:c[2] + c[3]]), (kind, 3, pic))
        # lengths: 64-bit times; none known (cut into fragments, no rate, all ones, too long); a file cut short
        heads = {200: mvhd(1000, 200999, 1), 0: mvhd(1000, 0), 1: mvhd(600, 1199)}
        self.assertEqual([x[0] for x in self.secs(*[m4a([], h) for h in heads.values()])], list(heads))
        none = [m4a([], h) for h in (mvhd(0, 5), mvhd(1000, 0xFFFFFFFF), mvhd(1000, 1 << 32, 1), atom("mvhd", bytes(12)))]
        self.assertEqual([x[0] for x in self.secs(*none, m4a(items, last=True)[:-1], atom("ftyp", bytes(8)))], [0] * 6)

    def test_opus_length(self):
        def page(gran, data, serial=7, flags=0):
            seg = bytes([255] * (len(data) // 255) + [len(data) % 255])
            return b"OggS\0" + bytes([flags]) + struct.pack("<QIII", gran, serial, 0, 0) + bytes([len(seg)]) + seg + data
        none = (1 << 64) - 1
        head = page(0, b"OpusHead" + bytes([1, 2]) + struct.pack("<H", 312) + bytes(7), flags=2) + page(0, b"OpusTags" + bytes(8))
        body = b"".join(page(48000 * k, os.urandom(16000)) for k in range(1, 9))
        end = 48000 * 10 + 312
        good = {"plain": head + body + page(end, bytes(400)), "large last page": head + body + page(end, os.urandom(65000)),
                "a page in which no packet ends": head + body + page(end, bytes(300)) + page(none, bytes(255 * 9)),
                "another stream behind": head + body + page(end, bytes(300)) + page(48000 * 99, bytes(300), 8),
                "junk behind": head + body + page(end, bytes(300)) + b"OggS" * 50 + bytes(777),
                "a page cut short behind": head + body + page(end, bytes(300)) + page(48000 * 20, bytes(9000))[:-1]}
        for (what, b), g in zip(good.items(), self.secs(*good.values())):
            with self.subTest(what):
                self.assertEqual(g[0], 10)
        for n in range(1, 260):                 # the page's mark at every place in a window
            good[n] = head + body + page(48000 * 9, bytes(n)) + page(end, bytes(200))
        self.assertEqual({g[0] for g in self.secs(*[good[n] for n in range(1, 260)])}, {10})
        edge = head + body + page(end - 1, bytes(9))
        long = head + b"".join(page(0, bytes(65000)) for _ in range(20))
        self.assertEqual([g[0] for g in self.secs(edge, long + page((1 << 32) + 47999 + 312 - (1 << 32) % 48000, bytes(9)))], [9, 0])
        day = head + b"".join(page(0, bytes(65000)) for _ in range(90)) + page((1 << 32) + 100, bytes(9))     # 24.9 hours
        self.assertEqual(self.secs(day)[0][0], ((1 << 32) + 100 - 312) // 48000)
        bad = [head, head + page(5, b"x"), head + body + page(48000 * 9000, b"x"), head + body + page(1 << 50, b"x"),
               head + body + page(end, b"x", 8) + bytes(66000), head[:39], head.replace(b"OpusHead", b"OpusHeaD")]
        self.assertEqual([g[0] for g in self.secs(*bad)], [0] * len(bad))

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "needs ffmpeg")
    def test_lengths_of_real_files(self):
        done = 0
        for name, *opts in (("a.opus", "-c:a", "libopus", "-b:a", "128k"), ("b.opus", "-c:a", "libopus", "-b:a", "16k"),
                            ("c.opus", "-c:a", "libopus", "-page_duration", "20000"), ("a.m4a", "-c:a", "aac"),
                            ("b.m4a", "-c:a", "aac", "-movflags", "+faststart"), ("c.m4a", "-c:a", "alac")):
            p = os.path.join(self.tmp, name)
            r = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "sine=f=440:r=48000:d=33.5",
                                "-ac", "2", *opts, "-metadata", "title=Tone", "-metadata", "artist=Test", "-metadata", "album=Tones",
                                "-metadata", "track=3/9", "-metadata", "date=2001", "-metadata", "genre=Noise", p], capture_output=True)
            if r.returncode:
                continue                         # (an encoder this ffmpeg lacks)
            with open(p, "rb") as f:
                b = f.read()
            with self.subTest(name):
                self.assertEqual(self.secs(b)[0][0], 33)
                self.assertEqual(self.read(b)[0][1:], ("Tone", "Test", "Tones", 3, 2001))
                self.assertEqual(self.lib(b)[0][4], "Noise")
            done += 1
        self.assertGreater(done, 0)

    def test_dsf(self):
        def dsf(tag, at=None):
            body = b"fmt " + struct.pack("<QIIIIIIQII", 52, 1, 0, 2, 2, 2822400, 1, 2822400, 4096, 0) + \
                b"data" + struct.pack("<Q", 12 + 8192) + b"\x69" * 8192
            at = 28 + len(body) if at is None else at
            return b"DSD " + struct.pack("<QQQ", 28, 28 + len(body) + len(tag), at) + body + tag
        tag = id3(3, [frame(3, "TIT2", text(0, "D")), frame(3, "TPE2", text(0, "E"))])
        self.assertEqual(self.read(dsf(tag), dsf(b"", 0), dsf(tag, 1 << 33), dsf(tag, 0xFFFFFFF0)),
                         [(1, "D", "", "", 0, 0)] + [(0, "", "", "", 0, 0)] * 3)
        self.assertEqual(self.lib(dsf(tag))[0][3], "E")

    def test_id3v1_and_fallback(self):
        v1 = id3v1("V1 Title", "V1 Artist", "V1 Album", "1987", 5)
        g1, g2 = self.read(MP3_BODY + v1, id3(3, [frame(3, "TIT2", text(0, "From v2"))]) + MP3_BODY + v1)
        self.assertEqual(g1, (2, "V1 Title", "V1 Artist", "V1 Album", 5, 1987))
        self.assertEqual(g2, (3, "From v2", "V1 Artist", "V1 Album", 5, 1987))       # v2 first, v1 fills the gaps
        # title, artist and album all in v2: the v1 block at the end is not read (a card read saved per file)
        full = id3(3, [frame(3, "TIT2", text(0, "T")), frame(3, "TPE1", text(0, "A")), frame(3, "TALB", text(0, "B"))])
        g3 = self.read(full + MP3_BODY + v1)[0]
        self.assertEqual(g3, (1, "T", "A", "B", 0, 0))

    def test_flac_and_wav(self):
        f1 = flac(["TITLE=Flac Title", "artist=Lower Key", "ALBUM=Ålbum", "TRACKNUMBER=04", "DATE=2003"])
        f2 = flac(["TITLE=Behind ID3"], prefix=id3(3, [frame(3, "TPE1", text(0, "Id3 Artist"))]))
        w1 = riff(info=[("INAM", "Wav Title"), ("IART", "Wav Artist"), ("IPRD", "Wav Album"), ("ITRK", "2"), ("ICRD", "2010")])
        w2 = riff(id3chunk=id3(3, [frame(3, "TIT2", text(0, "Chunk Title"))]))
        g = self.read(f1, f2, w1, w2)
        self.assertEqual(g[0], (4, "Flac Title", "Lower Key", "Ålbum", 4, 2003))
        self.assertEqual(g[1], (5, "Behind ID3", "Id3 Artist", "", 0, 0))
        self.assertEqual(g[2], (8, "Wav Title", "Wav Artist", "Wav Album", 2, 2010))
        self.assertEqual(g[3][1], "Chunk Title")

    def test_two_id3v2_tags(self):
        """two tags in a row: the first one's text counts, the second fills in for one without"""
        a = id3(3, [frame(3, "TIT2", text(0, "First")), frame(3, "TPE1", text(0, "A"))])
        b = id3(3, [frame(3, "TIT2", text(0, "Second")), frame(3, "TPE1", text(0, "B")), frame(3, "TALB", text(0, "C"))])
        g = self.read(a + b + MP3_BODY, id3(3, []) + b + MP3_BODY, a + b + flac(["TITLE=Flac"]))
        self.assertEqual(g[0][1:3], ("First", "A"))
        self.assertEqual(g[1][1:4], ("Second", "B", "C"))
        self.assertEqual(g[2][1], "Flac")

    def test_plain_sizes_in_v24(self):
        """ID3v2.4 with frame sizes that are not synchsafe, as old iTunes versions wrote: text, cover and what follows it"""
        for n in (150, 300, 5000, 40000, 1873082):
            jpg = b"\xff\xd8" + random.Random(n).randbytes(n) + b"\xff\xd9"
            fr = [frame(3, "TIT2", text(0, "T" * 40)), frame(3, "APIC", b"\0image/jpeg\0\3\0" + jpg),
                  frame(3, "TPE1", text(0, "A" * 40))]
            for pad in (0, 64):
                blob = id3(4, fr, pad=pad) + MP3_BODY
                with self.subTest(n=n, pad=pad):
                    self.assertEqual(self.read(blob)[0][1:3], ("T" * 40, "A" * 40))
                    k, _, off, ln = self.pic(blob)
                    self.assertEqual((k, ln), (1, len(jpg)))
                    self.assertEqual(blob[off:off + ln], jpg)

    def test_plain_size_that_ends_on_a_zero(self):
        """a frame of 302 zeros with a plain size: read as synchsafe it ends on one of them, which is not the padding"""
        jpg = b"\xff\xd8" + random.Random(1).randbytes(30000) + b"\xff\xd9"
        rest = [frame(3, "TIT2", text(0, "Title")), frame(3, "APIC", b"\0image/jpeg\0\3\0" + jpg)]
        for pad in (0, 64):
            blob = id3(4, [frame(3, "PRIV", b"x\0" + bytes(300))] + rest, pad=pad) + MP3_BODY
            self.assertEqual(self.read(blob)[0][1], "Title")
            self.assertEqual(self.pic(blob)[3], len(jpg))
        # a right v2.4 tag of the same kind stays as it is, also with the frame last, before padding
        ok = id3(4, [frame(4, "TIT2", text(0, "Right")), frame(4, "PRIV", b"x\0" + bytes(300))], pad=2000) + MP3_BODY
        self.assertEqual(self.read(ok)[0][1], "Right")

    def test_plain_size_among_likely_bytes(self):
        """a picture with a plain size, where the synchsafe reading ends on something that could be a frame or padding"""
        head, n = b"\0image/jpeg\0\3\0", 30000
        at = int.from_bytes(syncsafe_of(n), "big") - len(head)
        noise = random.Random(2).randbytes(n - len(head))
        for there in (b"9IBW", b"QIBW\xff\xff\xff\xff", b"QIBW\x7f\x00\x00\x00", b"\0", bytes(300)):
            jpg = noise[:at] + there + noise[at + len(there):]
            for after in ([], [frame(3, "TIT2", text(0, "Title"))]):
                for pad in (0, 64, 2000):
                    with self.subTest(there=there[:8], after=len(after), pad=pad):
                        blob = id3(4, [frame(3, "APIC", head + jpg)] + after, pad=pad) + MP3_BODY
                        _, _, off, ln = self.pic(blob)
                        self.assertEqual(blob[off:off + ln], jpg)

    def test_invalid_utf8(self):
        """tag text in UTF-8 (ID3v2 encoding 3, Vorbis comments) comes out valid UTF-8: every byte of a malformed
        sequence (overlong, a surrogate, past U+10FFFF, a stray continuation, a cut end, F5-FF) is U+FFFD"""
        bad = [(b"A\xc0\x80B", "A\ufffd\ufffdB"),                    # overlong NUL
               (b"x\xed\xa0\x80y", "x\ufffd\ufffd\ufffdy"),            # a UTF-16 surrogate in UTF-8
               (b"p\xf4\x90\x80\x80q", "p\ufffd\ufffd\ufffd\ufffdq"),   # past U+10FFFF
               (b"\x80lone", "\ufffdlone"),                          # a stray continuation byte
               (b"cut \xe3\x81", "cut \ufffd\ufffd"),                  # a character cut at the end
               (b"\xff\xf5ok", "\ufffd\ufffdok"),
               ("ok 日本語 𝄞".encode(), "ok 日本語 𝄞")]                  # valid text stays as it is
        blobs = [id3(4, [frame(4, "TIT2", b"\x03" + raw)]) + MP3_BODY for raw, _ in bad]
        blobs += [flac([b"TITLE=" + raw]) for raw, _ in bad]
        r = subprocess.run([self.exe] + [self.write(i, b) for i, b in enumerate(blobs)], capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        titles = [ln.split(b"|")[1] for ln in r.stdout.split(b"\n")[:-1]]
        for got, (_, want) in zip(titles, bad + bad):
            self.assertEqual(got.decode("utf-8"), want)              # strict: the field is valid UTF-8

    def write(self, i, b):
        p = os.path.join(self.tmp, f"u{i}.bin")
        with open(p, "wb") as f:
            f.write(b)
        return p

    def test_long_text_cut_at_a_character(self):
        g = self.read(id3(3, [frame(3, "TIT2", text(1, "é" * 100))]) + MP3_BODY)[0]
        self.assertTrue(g[1] and set(g[1]) == {"é"} and len(g[1].encode()) <= 47, g[1])

    def test_real_tools(self):
        made = []
        sine = os.path.join(self.tmp, "s.wav")
        if shutil.which("ffmpeg"):
            subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "sine=f=440:d=0.2",
                            "-metadata", "title=FF Title", "-metadata", "artist=FF Artist", "-metadata", "album=FF Album",
                            "-metadata", "track=6", sine], check=True)
            made.append(("ffmpeg wav", sine, ("FF Title", "FF Artist", "FF Album")))
            if shutil.which("lame"):
                mp3 = os.path.join(self.tmp, "l.mp3")
                subprocess.run(["lame", "--quiet", "--tt", "Lame Title", "--ta", "Lame Artist", "--tl", "Lame Album",
                                "--tn", "3", "--ty", "2015", "--add-id3v2", sine, mp3], check=True)
                made.append(("lame", mp3, ("Lame Title", "Lame Artist", "Lame Album")))
            if shutil.which("flac"):
                fl = os.path.join(self.tmp, "t.flac")
                subprocess.run(["flac", "-s", "-f", "-T", "TITLE=Flac Tool", "-T", "ARTIST=Xiph", "-T", "ALBUM=Ref",
                                "-o", fl, sine], check=True)
                made.append(("flac", fl, ("Flac Tool", "Xiph", "Ref")))
        if not made:
            self.skipTest("no ffmpeg / lame / flac")
        with_blobs = []
        for _, p, _ in made:
            with open(p, "rb") as f:
                with_blobs.append(f.read())
        for (name, _, want), g in zip(made, self.read(*with_blobs)):
            self.assertEqual(g[1:4], want, name)

    def pic(self, blob):
        p = os.path.join(self.tmp, "pic.bin")
        with open(p, "wb") as f:
            f.write(blob)
        r = subprocess.run([self.exe, p], capture_output=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        f = r.stdout.decode("utf-8", errors="replace").split("\n")[0].split("|")
        return tuple(int(x) for x in f[6:10])          # kind, type, offset, length

    def test_pictures(self):
        jpg = b"\xff\xd8" + bytes(range(256)) * 20 + b"\xff\xd9"
        # v2.3: a back cover first, then the front cover with a description: the front cover wins
        back = frame(3, "APIC", b"\0image/png\0\4back\0" + b"\x89PNG" + bytes(300))
        front = frame(3, "APIC", b"\0image/jpeg\0\3the cover\0" + jpg)
        tag = id3(3, [frame(3, "TIT2", text(0, "Song")), back, front])
        k, t, off, ln = self.pic(tag + b"\xff\xfb" + bytes(500))
        self.assertEqual((k, t, ln), (1, 3, len(jpg)))
        self.assertEqual((tag + b"\xff\xfb")[off:off + ln], jpg)
        # only the back cover: taken, PNG
        tag = id3(3, [back])
        k, t, off, ln = self.pic(tag + bytes(100))
        self.assertEqual((k, t, ln), (2, 4, 304))
        # v2.4 with a UTF-16 description and a data length indicator
        body = b"\1image/jpeg\0\3" + b"\xff\xfe" + "Ä".encode("utf-16-le") + b"\0\0" + jpg
        tag = id3(4, [frame(4, "APIC", struct.pack(">I", len(body)) + body, flags=0x0001)])
        k, t, off, ln = self.pic(tag + bytes(100))
        self.assertEqual((k, t), (1, 3))
        self.assertEqual(tag[off:off + ln], jpg)
        # v2.2 PIC with the three-letter format
        tag = id3(2, [frame(2, "PIC", b"\0JPG\3\0" + jpg)])
        k, t, off, ln = self.pic(tag)
        self.assertEqual((k, t), (1, 3))
        self.assertEqual(tag[off:off + ln], jpg)
        # an unsynchronised tag: no raw range, left out
        tag = id3(3, [front], flags=0x80)
        self.assertEqual(self.pic(tag + bytes(10))[0], 0)
        # FLAC: PICTURE after the comments (which are not the last block)
        mime, desc = b"image/jpeg", b"cover"
        pb = struct.pack(">II", 3, len(mime)) + mime + struct.pack(">I", len(desc)) + desc + \
            struct.pack(">IIIII", 500, 500, 24, 0, len(jpg)) + jpg
        streaminfo = bytes([0x00]) + struct.pack(">I", 34)[1:] + b"\0" * 34
        f = b"fLaC" + streaminfo + vorbis_block(["TITLE=x"], last=False) + bytes([0x86]) + \
            struct.pack(">I", len(pb))[1:] + pb + b"\xff\xf8" + bytes(64)
        k, t, off, ln = self.pic(f)
        self.assertEqual((k, t), (1, 3))
        self.assertEqual(f[off:off + ln], jpg)
        # a picture longer than the file: left out
        bad = f[:len(f) - 100 - len(jpg) // 2]
        self.assertEqual(self.pic(bad)[0], 0)

    def skips(self, blob):
        r = subprocess.run([self.exe, self.write("s", blob)], capture_output=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr.decode(errors="replace")[-2000:])
        f = r.stdout.decode("utf-8", errors="replace").split("\n")[0].split("|")[10]
        return [tuple(int(v) for v in x.split("+")) for x in f.split()]

    def test_skipped_parts(self):
        """the large parts a decoder only skips: every cover, also those without a usable picture range; never text or a
        comment (iTunes' gapless values), nor FLAC's STREAMINFO, seek table and comments"""
        def at(blob, *datas):
            return [(blob.index(d), len(d)) for d in datas]
        big = [b"\0image/jpeg\0" + bytes([t]) + b"\0" + os.urandom(20000 + t) for t in range(3, 9)]
        comm = b"\0eng" + b"c" * 30000
        for ver in (3, 4):
            tag = id3(ver, [frame(ver, "APIC", big[0]), frame(ver, "COMM", comm), frame(ver, "TIT2", b"\0" + b"t" * 20000),
                            frame(ver, "APIC", big[1]), frame(ver, "PRIV", big[2])]) + MP3_BODY
            first, second, third = at(tag, *big[:3])            # the last two lie side by side: one part
            self.assertEqual(self.skips(tag), [first, (second[0], third[0] + third[1] - second[0])])
        tag = id3(2, [frame(2, "COM", comm), frame(2, "PIC", big[0])]) + MP3_BODY
        self.assertEqual(self.skips(tag), at(tag, big[0]))
        uns = big[0].replace(b"\xff", b"\xff\0")               # v2.4: the frame's size counts the bytes in the file
        tag = id3(4, [frame(4, "APIC", uns, flags=0x0002)], flags=0x80) + MP3_BODY
        self.assertEqual(self.skips(tag), at(tag, uns))
        self.assertEqual(self.pic(tag)[0], 0)
        small = os.urandom(16383)                               # one byte under the limit, and at it
        tag = id3(3, [frame(3, "APIC", small), frame(3, "APIC", small + b"x")]) + MP3_BODY
        self.assertEqual(self.skips(tag), [(tag.rindex(small), 16384)])
        tag = id3(3, [frame(3, "APIC", d) for d in big])             # side by side, in two tags
        one = (tag.index(big[0]), tag.index(big[-1]) + len(big[-1]) - tag.index(big[0]))
        self.assertEqual(self.skips(tag + tag + MP3_BODY), [one, (len(tag) + one[0], one[1])])
        parts = [frame(3, "APIC", d) + frame(3, "TIT3", b"\0x") for d in big]     # text between them: no more than fit
        tag = id3(3, parts) + MP3_BODY
        self.assertEqual(self.skips(tag), at(tag, *big[:4]))

        def block(kind, d, last=False):
            return bytes([kind | (0x80 if last else 0)]) + struct.pack(">I", len(d))[1:] + d
        front = id3(3, [frame(3, "APIC", big[0])])
        seek = os.urandom(18000)
        f = front + b"fLaC" + block(0, b"\0" * 34) + block(3, seek) + vorbis_block(["TITLE=" + "x" * 20000], last=False) + \
            block(6, big[1]) + block(6, big[2]) + block(1, bytes(17000), last=True) + b"\xff\xf8" + b"\1" * 64
        pad = len(f) - 66 - 17000
        self.assertEqual(self.skips(f), at(f, *big[:3]) + [(pad, 17000)])
        self.assertEqual(self.skips(f[:pad - 100]), at(f, *big[:2]))            # cut inside the last picture

    def test_mutated_files(self):
        seeds = [
            id3(3, [frame(3, "TIT2", text(1, "Seed")), frame(3, "TPE1", text(0, "A"))]) + MP3_BODY
            + id3v1("t", "a", "b", "2000", 1),
            id3(4, [frame(4, "TIT2", text(3, "x" * 50), flags=0x0003)], flags=0x80) + MP3_BODY,
            flac(["TITLE=Seed", "ARTIST=B"]),
            riff(info=[("INAM", "Seed")], id3chunk=id3(2, [frame(2, "TT2", text(0, "C"))])),
            id3(3, [frame(3, "APIC", b"\0image/png\0\3\0" + bytes(20000)), frame(3, "PRIV", bytes(17000))])[:200] + bytes(40000),
            id3(3, [frame(3, "TCON", text(0, "(17)(4)Seed")), frame(3, "TPE2", text(1, "D" * 90)), frame(3, "TPOS", text(0, "1/2"))]),
            b"DSD " + struct.pack("<QQQ", 28, 200, 28) + id3(3, [frame(3, "TIT2", text(0, "Seed"))]),
            b"OggS\0\2" + bytes(8) + struct.pack("<III", 7, 0, 0) + b"\1\x13OpusHead" + bytes(11) +
            b"OggS\0\0" + bytes(8) + struct.pack("<III", 7, 1, 0) + b"\1\xff" + b"OpusTags" + struct.pack("<IIII", 0, 2, 240, 0x3D58) +
            bytes(231) + b"OggS\0\1" + bytes(8) + struct.pack("<III", 7, 2, 0) + b"\1\x20" + bytes(32),
            m4a([item("\xa9nam", b"Seed"), item("covr", bytes(300), 13), item("trkn", bytes(8), 0), item("gnre", b"\0\5", 0)])[:900],
        ]
        rnd = random.Random(3)
        blobs = []
        for i in range(3000):
            b = bytearray(rnd.choice(seeds))
            for _ in range(rnd.choice((1, 2, 4, 12))):
                k = rnd.randrange(len(b))
                b[k] = rnd.randrange(256) if rnd.random() < 0.6 else b[k] ^ (1 << rnd.randrange(8))
            if rnd.random() < 0.2:
                b = b[:rnd.randrange(1, len(b))]
            blobs.append(bytes(b))
        for k in range(0, len(blobs), 500):
            self.assertEqual(len(self.read(*blobs[k:k + 500])), len(blobs[k:k + 500]))


if __name__ == "__main__":
    unittest.main()
