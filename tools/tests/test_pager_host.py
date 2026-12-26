# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The folder pager (services/library/pager.c, feature F-005) on the host under ASan + UBSan, on exFAT images
(tools/tests/fsimage.py) with folders of thousands of entries over several clusters, chained and fragmented:
* every page, in order, is the folder sorted as a whole would be: folders first, then the full names without case
  (names that share a prefix longer than a cut name, ASCII and Japanese, still in their true order);
* pages reached out of order (through the ones before them) give the same entries;
* hidden names, empty and unplayable files left out; at most PG_PAGES pages, the rest counted as left out;
* each entry's hash is the player's name hash of the full name."""
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fsimage  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
PLAY = (".wav", ".flac", ".mp3", ".dsf", ".dff")
PG_NAME = 40
PG_PAGES = 32                                            # the test's boundary keys (test_pager.c PAGES)


def fnv(name):
    h = 2166136261
    for b in name.encode("utf-8"):
        c = b - 32 if 97 <= b <= 122 else b
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return h or 1


def fold(name):
    return bytes(b - 32 if 97 <= b <= 122 else b for b in name.encode("utf-8"))


def shown(name):
    """the slot's name: the start of the name, whole characters, at most PG_NAME - 1 bytes"""
    b = name.encode("utf-8")[:PG_NAME - 1]
    while True:
        try:
            return b.decode("utf-8")
        except UnicodeDecodeError:
            b = b[:-1]


def build(path, folders):
    """folders: {name: (entries, chain, gap)}; entries: [(name, kind)] with kind 'f' a file, 'd' a folder, 'e' an
    empty file, 'x' an unplayable file"""
    x = fsimage.ExFat(1 << 16, spc_shift=3)                # 4 KiB clusters: a large folder spans many
    root = []
    for fname, (ents, chain, gap) in folders.items():
        raw = b""
        for name, kind in ents:
            if kind == "d":
                c = x.alloc(1, chain=False)
                raw += fsimage._file_set(name, 0x10, c[0], x.spc * 512, True)
            elif kind == "e":
                raw += fsimage._file_set(name, 0x20, 0, 0, False)
            else:
                c = x.alloc(1, chain=False)
                x.put(c, b"data")
                raw += fsimage._file_set(name, 0x20, c[0], 4, True)
        cs = x.alloc(x.ncl(len(raw)), chain=chain, gap=gap)
        x.put(cs, raw)
        root.append(fsimage._file_set(fname, 0x10, cs[0], len(cs) * x.spc * 512, not chain))
    x.finish(root)
    with open(path, "wb") as fh:
        fh.write(x.img)


def expected(ents):
    kept = [(n, k) for n, k in ents if not n.startswith(".") and (k == "d" or (k == "f" and n.lower().endswith(PLAY)))]
    return sorted(kept, key=lambda e: (e[1] != "d", fold(e[0])))


class PagerHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not CC:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = os.path.join(cls.tmp.name, "test_pager")
        subprocess.run([CC, "-std=c11", "-D_DEFAULT_SOURCE", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-Iservices/storage/include", "-Iservices/library/include", "services/storage/fs.c", "services/library/pager.c",
                        "tests/host/test_pager.c", "-o", cls.exe], cwd=ROOT, check=True)
        rnd = random.Random(5)
        big = []
        for i in range(2000):                            # one prefix longer than a cut name, ASCII and Japanese
            if i % 3 == 0:
                big.append(("Very Long Artist Name - Even Longer Album Title - %04d Song.flac" % i, "f"))
            elif i % 3 == 1:
                big.append(("長い歌手名の例 - 長いアルバム名の例 - %04d 曲.flac" % i, "f"))   # invented words: 54 bytes before the number
            else:
                big.append(("%04d Mixed Case title.FLAC" % i, "f"))
        big += [("Sub %02d" % i, "d") for i in range(20)]
        big += [(".hidden.flac", "f"), ("cover.jpg", "x"), ("empty.flac", "e"), ("notes.txt", "x")]
        rnd.shuffle(big)
        many = [("Track %05d.mp3" % i, "f") for i in range(4200)]
        rnd.shuffle(many)
        small = [("b.wav", "f"), ("A.wav", "f"), ("c.flac", "f"), ("Zed", "d"), ("alpha", "d")]
        cls.folders = {"Big": (big, True, 1), "Many": (many, False, 0), "Small": (small, True, 0)}
        cls.img = os.path.join(cls.tmp.name, "pager.img")
        build(cls.img, cls.folders)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_pager(self, folder, per, mx, positions=None, extra=None, first=False, filt=False):
        args = [self.exe, self.img, folder, str(per), str(mx)] + ([",".join(map(str, positions))] if positions else [])
        args += [extra] if extra else []
        env = {k: v for k, v in os.environ.items() if k not in ("PG_FIRST", "PG_FILTER")}
        if first: env["PG_FIRST"] = "1"
        if filt: env["PG_FILTER"] = "1"
        r = subprocess.run(args, capture_output=True, text=True, timeout=600, env=env)
        self.assertEqual(r.returncode, 0, r.stdout[-400:] + r.stderr[-2000:])
        self.out = r.stdout
        lines = r.stdout.split("\n")
        head = lines[0].split()
        counts = dict(zip(head[0::2], head[1::2]))
        rows = [ln.split(" ", 4)[1:] for ln in lines[1:] if ln.startswith("A ")]
        self.b_rows = [ln.split(" ", 4)[1:] for ln in lines[1:] if ln.startswith("B ")]
        return counts, rows

    def listed(self, folder, mx):
        """the folder's listed entries: the first mx kept in directory order, then sorted"""
        ents = self.folders[folder][0]
        kept = [(n, k) for n, k in ents if not n.startswith(".") and (k == "d" or (k == "f" and n.lower().endswith(PLAY)))]
        return sorted(kept[:mx], key=lambda e: (e[1] != "d", fold(e[0]))), max(0, len(kept) - mx)

    def check_rows(self, rows, want):
        for r in rows:
            i = int(r[0])
            n, k = want[i]
            self.assertEqual((r[3], r[1]), (shown(n), k), "position %d" % i)
            self.assertEqual(int(r[2], 16), fnv(n), "hash at %d" % i)

    def check_folder(self, folder, per, mx, first=False, filt=False):
        want, out = self.listed(folder, mx)
        counts, rows = self.run_pager(folder, per, mx, first=first, filt=filt)
        self.assertEqual(int(counts["total"]), len(want))
        self.assertEqual(int(counts["left_out"]), out)
        self.assertEqual(int(counts["dirs"]), sum(1 for _, k in want if k == "d"))
        self.assertEqual([int(r[0]) for r in rows], list(range(len(want))))   # every position once, in order
        self.check_rows(rows, want)
        return counts

    def test_big_folder_in_order(self):
        for per in (64, 61, 128):
            counts = self.check_folder("Big", per, 4096)
            self.assertGreater(int(counts["nsamp"]), 0)

    def test_any_position(self):
        """the end, the start and the middle in any order: each its own chunk, the right entries"""
        want, _ = self.listed("Big", 4096)
        last = len(want) - 1
        _, rows = self.run_pager("Big", 64, 4096, [last, 0, last // 2, 1000, 1001, 63, 64, last - 64, last])
        self.check_rows(rows, want)

    def test_two_pagers_interleaved(self):
        """two pagers in one program, B's passes run inside A's (between A's sector reads): each gets its own order"""
        want_a, _ = self.listed("Big", 4096)
        want_b, _ = self.listed("Many", 4096)
        counts, rows = self.run_pager("Big", 64, 4096, extra="@Many:128")
        self.assertEqual([int(r[0]) for r in rows], list(range(len(want_a))))
        self.check_rows(rows, want_a)
        self.assertGreater(len(self.b_rows), 1000)
        self.check_rows(self.b_rows, want_b)

    def test_open_with_the_top(self):
        """pg_open_first (the browser): the top from the sampling pass, the counts when a chunk past it is asked for;
        the same entries at the same positions, the same samples, as pg_open"""
        for folder, per in (("Big", 64), ("Big", 61), ("Many", 128), ("Small", 64)):
            eager = self.check_folder(folder, per, 4096)
            lazy = self.check_folder(folder, per, 4096, first=True)
            self.assertEqual(lazy, eager, folder)
        want, _ = self.listed("Big", 4096)
        last = len(want) - 1
        _, rows = self.run_pager("Big", 64, 4096, [last, 0, last // 2, 63, 64], first=True)
        self.check_rows(rows, want)
        # the chunk right after the top, and the end, read in the counting pass (no counts needed for them): first,
        # then the other positions as usual
        for order in ([64, last, last // 2, 0], [last, last - 70, 64, 130], [100, 64, last]):
            _, rows = self.run_pager("Big", 64, 4096, order, first=True)
            self.check_rows(rows, want)
            self.assertEqual(sorted({int(r[0]) for r in rows} & set(order)), sorted(set(order)), order)

    def test_with_the_file_systems_filter(self):
        """fs_dir_filter on the playable extensions (the browser's): files of other kinds left out before their names
        are built; the same entries in the same positions, as eager and as pg_open_first"""
        for folder, per in (("Big", 64), ("Many", 128), ("Small", 64)):
            self.check_folder(folder, per, 4096, filt=True)
            self.check_folder(folder, per, 4096, first=True, filt=True)

    def test_chunk_of_a_name(self):
        """pg_chunk_of: the chunk holding a name's hash, at its true position, anywhere in the folder, with the counts
        made or not, also when a range is larger than a chunk; no chunk for a name that is not there"""
        for folder, per, first in (("Big", 128, False), ("Big", 128, True), ("Many", 64, False), ("Big", 5, False),
                                   ("Small", 64, False)):
            want, _ = self.listed(folder, 4096)
            at = sorted({0, 1, len(want) // 3, len(want) // 2, len(want) - 2, len(want) - 1})
            hs = [fnv(want[i][0]) for i in at] + [fnv("not there.flac")]
            _, rows = self.run_pager(folder, per, 4096, extra="FIND:" + ",".join("%x" % h for h in hs), first=first)
            self.check_rows(rows, want)
            r = [ln.split()[1:] for ln in self.out.split("\n") if ln.startswith("F ")]
            self.assertEqual(len(r), len(hs))
            for i, (f, c) in zip(at, r):
                self.assertTrue(int(f) <= i < int(f) + int(c), (folder, per, i, f, c))
            self.assertEqual(r[-1], ["0", "0"])

    def test_walk_across_chunks(self):
        """Next and Previous as the player takes them from chunk to chunk (services/player/chunkwalk.h; M-024): every
        track once and in order, round both ends of the folder, also when some of a chunk's tracks are not kept"""
        for folder, per, drop in (("Big", 128, 0), ("Big", 61, 0), ("Many", 128, 0), ("Big", 128, 7), ("Big", 64, 3)):
            want, _ = self.listed(folder, 4096)
            keep = [i for i, (n, _) in enumerate(want) if not drop or fnv(n) % drop]
            steps = len(keep) + 200                      # past the end and round
            r = subprocess.run([self.exe, self.img, folder, str(per), "4096", "WALK:%d:%d" % (steps, drop)],
                               capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout[-400:] + r.stderr[-2000:])
            got = [int(ln[2:]) for ln in r.stdout.split("\n") if ln.startswith("W ")]
            fwd = [keep[k % len(keep)] for k in range(steps + 1)]
            self.assertEqual(got, fwd + fwd[-2::-1], (folder, per, drop))

    def test_next_chunk_during_its_last_track(self):
        """The next chunk as the player loads it while the last track of a chunk plays (gapless across chunks): that
        track is in it, and the folder comes out whole and in order"""
        for folder, per, slots in (("Big", 128, 64), ("Many", 128, 64), ("Big", 61, 61), ("Big", 64, 17)):
            want, _ = self.listed(folder, 4096)
            r = subprocess.run([self.exe, self.img, folder, str(per), "4096", "EARLY:16:%d" % slots],
                               capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout[-400:] + r.stderr[-2000:])
            got = [ln.split()[1:] for ln in r.stdout.split("\n") if ln.startswith("W ")]
            self.assertEqual(got, [[str(i), "%08x" % fnv(n)] for i, (n, _) in enumerate(want)], (folder, per, slots))

    def test_cap_and_small(self):
        self.check_folder("Many", 64, 4096)              # 4200 entries: the first 4096 listed, 104 left out
        self.check_folder("Small", 64, 4096)
        counts = self.check_folder("Small", 64, 4096)
        self.assertEqual(int(counts["nsamp"]), 0)        # one chunk: no samples


if __name__ == "__main__":
    unittest.main()
