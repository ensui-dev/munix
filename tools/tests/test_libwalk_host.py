# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The library from a volume's folders to its lists (services/library/index/libwalk.c with the builder and the reader), on
made-up FAT32 and exFAT volumes: the songs it finds against those put there."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.dirname(__file__))
import fsimage  # noqa: E402
import test_tags_host as tg  # noqa: E402

HOSTCC = shutil.which("cc") or shutil.which("gcc")
SOURCES = ["services/library/index/%s.c" % n for n in ("libbuild", "libread", "libwalk", "tagslib", "names", "extsort", "collate",
                                                       "librec", "idxfile")]
SOURCES += ["services/library/tags.c", "services/library/pager.c"]


def song(title, artist, album, genre="", track=0, disc=0, year=0, seconds=0, pad=0, kind="flac", before=0, rate=44100, ch=2):
    """a file's bytes and what the library should say of it"""
    want = (title, artist, album, genre or "-", track, disc, year, seconds)
    if kind == "mp3":
        fr = [tg.frame(3, b, tg.text(3, v)) for b, v in (("TIT2", title), ("TPE1", artist), ("TALB", album), ("TCON", genre)) if v]
        return tg.id3(3, fr) + b"\0" * pad, want
    c = ["COMMENT=" + "z" * before] * bool(before) + ["%s=%s" % (k, v) for k, v in (("TITLE", title), ("ARTIST", artist), ("ALBUM", album), ("GENRE", genre), ("TRACKNUMBER", track),
                                       ("DISCNUMBER", disc), ("DATE", year)) if v]
    info = bytearray(34)
    struct.pack_into(">Q", info, 10, rate << 44 | (ch - 1) << 41 | 15 << 36 | seconds * rate)
    return b"fLaC\0" + struct.pack(">I", 34)[1:] + bytes(info) + tg.vorbis_block(c) + b"\xff\xf8" + b"\0" * pad, want


def ogg(gran, data):
    return b"OggS\0\0" + struct.pack("<QIII", gran, 7, 0, 0) + bytes([len(data) // 255 + 1]) + b"\xff" * (len(data) // 255) + bytes([len(data) % 255]) + data


OPUS = (ogg(0, b"OpusHead\1\2" + bytes(9)) + ogg(0, b"OpusTags" + struct.pack("<III", 0, 1, 7) + b"TITLE=O") +
        ogg(48000, bytes(9000)) + ogg(48000 * 77, bytes(300)))
M4A = tg.m4a([tg.item("\xa9nam", b"Box"), tg.item("\xa9ART", b"Bo"), tg.item("\xa9alb", b"Two"), tg.item("\xa9gen", b"Rock")], last=True)
FILES = [       # path, song or bytes; None: a folder. Those marked are not to be found
    ("/top.flac", song("Top", "Ann", "One", "Jazz", 3, 1, 1999, 200)),
    ("/.hidden.flac", b"x"), ("/readme.txt", b"hello"), ("/empty.flac", b""), ("/noext", b"x"), ("/a.flac.txt", b"x"),
    ("/Music/", None),
    ("/Music/01 \u9577\u3044\u66f2\u540d\u306e\u4f8b with a rather long name.FLAC",
     song("\u9577\u3044\u66f2\u540d\u306e\u4f8b", "KIRIBO", "THE BOX", "J-Pop", 1, 0, 2021, 261, pad=30000, before=6000)),
    ("/Music/late.Mp3", song("Late", "Bo", "Two", "Rock", kind="mp3", pad=9000)),
    ("/Music/no tags.wav", (b"RIFF\x24\0\0\0WAVEfmt \x10\0\0\0\1\0\2\0\x44\xac\0\0\x10\xb1\2\0\4\0\x10\0data\0\0\0\0",
                            ("no tags", "", "-", "-", 0, 0, 0, 0))),
    ("/Music/other.M4a", (b"\0\0\0\x18ftypM4A " + b"\0" * 600, ("other.M4a", "", "-", "-", 0, 0, 0, 0))),     # in the lists, though it can't be played
    ("/Music/some.Aif", (b"FORM\0\0\0\0AIFF" + b"\0" * 600, ("some.Aif", "", "-", "-", 0, 0, 0, 0))),
    ("/Music/slow.flac", song("Slow", "Bo", "Two", "Rock", 2, seconds=9, rate=32000)),
    ("/Music/wide.flac", song("Wide", "Bo", "Two", "Rock", 3, seconds=9, ch=6)),
    ("/Music/MUNIX/", None), ("/Music/MUNIX/in.flac", song("In", "Ann", "One", "Jazz", 4)),
    ("/Music/MUNIX/o.opus", (OPUS, ("O", "", "-", "-", 0, 0, 0, 77))), ("/Music/MUNIX/box.m4a", (M4A, ("Box", "Bo", "Two", "Rock", 0, 0, 0, 200))),
    ("/Music/.trash/", None), ("/Music/.trash/gone.flac", b"x"),
    ("/.munix/", None), ("/.munix/own.flac", b"x"),
    ("/Android/", None), ("/Android/data/", None), ("/Android/data/cache.flac", b"x"),
    ("/$recycle.bin/", None), ("/$recycle.bin/$R1.mp3", b"x"),
    ("/System Volume Information/", None), ("/System Volume Information/x.wav", b"x"),
    ("/Empty/", None),
]
HIDDEN = ("/.hidden", "/readme", "/empty.flac", "/noext", "/a.flac.txt", "/Music/.trash", "/.munix", "/Android", "/$recycle", "/System")
FORMATS = {"wav": 1, "flac": 2, "mp3": 3, "opus": 6, "m4a": 7, "aif": 12}
SOUND = {"/Music/MUNIX/o.opus": (48000, 2), "/Music/MUNIX/box.m4a": (0, 2), "/Music/slow.flac": (32000, 2), "/Music/wide.flac": (44100, 3), "/Music/other.M4a": (0, 2), "/Music/some.Aif": (0, 2), "/Music/late.Mp3": (0, 2)}    # 3: more than two


def crowd():                             # (more than fsimage's FAT32 folders hold: exFAT has all)
    for i in range(70):
        yield "/Crowd/%02d %s.flac" % (i, "x" * (i % 40)), song("Song %02d" % i, "Ann", "Crowd", "Jazz", i + 1, seconds=i)


ALL = FILES + [("/Crowd/", None)] + list(crowd())
FEW = ALL[:-45]


def make_fat32(path):
    f = fsimage.Fat32(path, 80000)
    at, where = {"": f.root}, {}
    for p, what in FEW:
        d, name = p.rstrip("/").rsplit("/", 1)
        if what is None:
            at[p[:-1]] = f.add_dir(at[d], name, path=d)
        else:
            blob = what[0] if isinstance(what, tuple) else what
            f.add_file(at[d], name, blob, gap=1 if "late" in name else 0, path=d)
            where[p] = struct.unpack_from("<HHHHI", f.dirs[at[d]][-1], 20)
    f.finish()
    return {p: t[2] << 16 | t[1] for p, t in where.items()}


def make_exfat(path):
    x = fsimage.ExFat(60000)
    raw, where = {"": []}, {}
    for p, what in ALL:
        if what is None:
            raw[p[:-1]] = []
    for p, what in ALL:
        if what is None:
            continue
        d, name = p.rsplit("/", 1)
        blob = what[0] if isinstance(what, tuple) else what
        chained = "late" in name or "rather" in name
        cs = x.alloc(x.ncl(len(blob)), chain=chained, gap=1 if chained else 0) if blob else [0]
        if blob:
            x.put(cs, blob)
        where[p] = fsimage.stamp(cs[0], len(blob))
        raw[d].append(fsimage._file_set(name, 0x20, cs[0], len(blob), bool(blob) and not chained))
    for d in sorted(raw, key=lambda k: -k.count("/")):          # the deepest first: a folder's entry names its place
        if not d:
            continue
        blob = b"".join(raw[d])
        chained = d == "/Music"
        cs = x.alloc(x.ncl(len(blob)), chain=chained, gap=1 if chained else 0)
        x.put(cs, blob)
        up, name = d.rsplit("/", 1)
        raw[up].append(fsimage._file_set(name, 0x10, cs[0], len(cs) * x.spc * 512, not chained))
    x.finish(raw[""])
    with open(path, "wb") as fh:
        fh.write(x.img)
    return where


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibwalkHost(unittest.TestCase):
    maxDiff = None

    def check(self, make, files):
        with tempfile.TemporaryDirectory(prefix="munix-libwalk-") as tmp:
            exe, img = os.path.join(tmp, "test_libwalk"), os.path.join(tmp, "img")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/library/include", "-Iservices/library/index/include", "-Iservices/storage/include",
                            "-Isoc/rknanod/include", "-Isdk/include", *SOURCES, "services/storage/fs.c", "soc/rknanod/src/crc32.c",
                            "tests/host/test_libwalk.c", "-o", exe], cwd=ROOT, check=True)
            times = make(img)
            r = subprocess.run([exe, img], capture_output=True, text=True, timeout=600)
            self.assertEqual((r.returncode, r.stdout[-3:]), (0, "ok\n"), r.stdout[-600:] + r.stderr[-2000:])
            want = set()
            for p, what in files:
                if what is None or p.startswith(HIDDEN):
                    continue
                blob, (title, artist, album, genre, track, disc, year, seconds) = what
                want.add("|".join(map(str, (title, artist, album, genre, track, disc, year, seconds, FORMATS[p.rsplit(".", 1)[1].lower()],
                                            len(blob), times[p] & ~31, *SOUND.get(p, (44100, 2))))))
            got = [ln.split("|", 1) for ln in r.stdout.splitlines() if ln.startswith("S ")]
            self.assertEqual(len({i for i, _ in got}), len(got))
            self.assertEqual(sorted({g for _, g in got} ^ want), [])
            self.assertEqual(len(got), len(want))
            info = {ln[0]: list(map(int, ln.split()[1:])) for ln in r.stdout.splitlines() if ln[0] in "RAF"}
            print("%d songs: %d reads of %d sectors; looking for changes: %d reads" % (len(got), *info["R"][:2], info["A"][0]))
            self.assertEqual(info["R"][2:], [0, 5])              # no bad folder; the top, Music, Music/MUNIX, Empty, Crowd
            self.assertTrue(info["F"][2] > 20)

    def test_fat32(self):
        self.check(make_fat32, FEW)

    def test_exfat(self):
        self.check(make_exfat, ALL)


if __name__ == "__main__":
    unittest.main()
