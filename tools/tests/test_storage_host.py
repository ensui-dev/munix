# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/storage on the host: partition map / write guard self test, FAT32 and exFAT listings and file
contents read through fs_extents, compared with what the image builders stored."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fsimage  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
SRCS = ["services/storage/fs.c", "services/storage/part.c", "tests/host/test_storage.c"]


@unittest.skipUnless(CC, "no host C compiler")
class StorageHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        cls.exe = os.path.join(cls.tmp, "test_storage")
        subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-I", os.path.join(ROOT, "services/storage/include"), "-o", cls.exe]
                       + [os.path.join(ROOT, s) for s in SRCS], check=True)
        for w in (1, 5):                                            # the FAT read 1 / 5 sectors at a time
            exe = os.path.join(cls.tmp, "test_storage_w%d" % w)
            setattr(cls, "exe%d" % w, exe)
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-DFS_FAT_WINDOW=%du" % w,
                            "-DFS_DIR_WINDOW=%du" % (1 if w == 1 else 3),
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", os.path.join(ROOT, "services/storage/include"), "-o", exe]
                           + [os.path.join(ROOT, s) for s in SRCS], check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_tool(self, *args):
        r = subprocess.run([self.exe] + list(args), capture_output=True, text=True)
        if args[0] != "part":                                       # the same as a shared volume, on every image
            for exe in (self.exe, self.exe1, self.exe5):
                s = subprocess.run([exe] + list(args), capture_output=True, text=True, env=dict(os.environ, FS_SHARED="1"))
                self.assertEqual((s.returncode, s.stderr), (r.returncode, r.stderr), s.stdout)
                self.assertEqual([l for l in s.stdout.splitlines() if not l.startswith("R ")],
                                 [l for l in r.stdout.splitlines() if not l.startswith("R ")])
            if not r.returncode:
                w = subprocess.run([self.exe, "swap", *args[:2]], capture_output=True, text=True)
                self.assertEqual((w.returncode, w.stdout, w.stderr), (0, "SWAP OK\n", ""))
        return r.returncode, r.stdout

    def listing(self, out):
        lines = set()
        for line in out.splitlines():
            if line.startswith("F "):
                head, size, crc, _runs = line.rsplit(" ", 3)   # names may contain spaces
                lines.add("%s %s %s" % (head, size, crc))
            elif line.startswith("D "):
                lines.add(line)
        return lines

    def test_part(self):
        rc, out = self.run_tool("part")
        self.assertEqual(rc, 0, out)
        self.assertIn("PART OK", out)

    @unittest.skipUnless(shutil.which("mkfs.fat"), "no mkfs.fat")
    def test_fat32(self):
        img = os.path.join(self.tmp, "fat32.img")
        stored = fsimage.build_fat32(img)
        if shutil.which("fsck.fat"):
            r = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)    # the builder made a clean volume
        rc, out = self.run_tool(img, "0")
        self.assertEqual(rc, 0, out)
        self.assertTrue(out.startswith("M fat32"), out)
        self.assertEqual(self.listing(out), fsimage.expected_lines(stored), out)
        frag = [l for l in out.splitlines() if "fragmented.bin" in l][0]
        self.assertTrue(frag.endswith(" 21"), frag)                    # gap 1: every cluster its own run

    # UTF-8 names (feature F-006's file-system part): Japanese, an emoji (a UTF-16 surrogate pair; in exFAT one
    # placed across two name records), and a name longer than 255 bytes in UTF-8, cut at a character
    UTF8_NAMES = ["日本語の曲.flac", "emoji 🎵 song.mp3", "abcdefghijklmn🎵x.wav", "長" * 100 + ".flac"]

    @staticmethod
    def cut255(name):
        b = name.encode("utf-8")[:255]
        while True:
            try:
                return b.decode("utf-8")
            except UnicodeDecodeError:
                b = b[:-1]

    def utf8_check(self, out):
        names = set()
        for line in out.splitlines():
            if line.startswith("F /"):
                names.add(line[3:].rsplit(" ", 3)[0])
        for n in self.UTF8_NAMES:
            self.assertIn(self.cut255(n), names, out)
        self.assertNotIn("?", "".join(names))

    @unittest.skipUnless(shutil.which("mkfs.fat"), "no mkfs.fat")
    def test_utf8_names_fat32(self):
        img = os.path.join(self.tmp, "utf8f.img")
        f = fsimage.Fat32(img, 80000)
        for i, n in enumerate(self.UTF8_NAMES):
            f.add_file(f.root, n, fsimage.data(40 + i, 100))
        f.finish()
        rc, out = self.run_tool(img, "0")
        self.assertEqual(rc, 0, out)
        self.utf8_check(out)

    def test_utf8_names_exfat(self):
        x = fsimage.ExFat(40000)
        root = []
        for i, n in enumerate(self.UTF8_NAMES):
            blob = fsimage.data(50 + i, 100)
            cs = x.alloc(1, chain=False)
            x.put(cs, blob)
            root.append(fsimage._file_set(n, 0x20, cs[0], len(blob), True))
        x.finish(root)
        img = os.path.join(self.tmp, "utf8x.img")
        with open(img, "wb") as fh:
            fh.write(x.img)
        rc, out = self.run_tool(img, "0")
        self.assertEqual(rc, 0, out)
        self.utf8_check(out)

    @unittest.skipUnless(shutil.which("mkfs.fat"), "no mkfs.fat")
    def test_fat_window(self):
        """FS_FAT_WINDOW: the same files, far fewer reads for a long chain; a window cut short at the FAT's end"""
        img = os.path.join(self.tmp, "fat32w.img")
        f = fsimage.Fat32(img, 80000)
        f.add_file(f.root, "long chain.bin", fsimage.data(5, 3000000))           # 5860 clusters: 46 FAT sectors
        many = f.add_dir(f.root, "A folder of many long names")                  # a directory of 8 clusters
        for i in range(24):
            f.add_file(many, "Track %02d, a long name.flac" % i, fsimage.data(100 + i, 700 + i),
                       path="/A folder of many long names")
        f.next_free = 2 + (80000 - f.data) - 40                                  # the volume's last clusters
        f.add_file(f.root, "at the end.bin", fsimage.data(6, 30 * 512 + 3), gap=0)
        f.finish()
        if shutil.which("fsck.fat"):
            r = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        outs = {}
        last = (2 + (80000 - f.data) - 1) // 128
        self.assertEqual(last, f.fatsz - 1)                                      # its FAT entries: the last sector
        self.assertNotEqual(f.fatsz % 5, 0)                                      # w5: a window cut short there
        for name, exe in (("w8", self.exe), ("w1", self.exe1), ("w5", self.exe5)):
            r = subprocess.run([exe, img, "0"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)
            self.assertEqual(self.listing(r.stdout), fsimage.expected_lines(f.stored), r.stdout)
            outs[name] = int([l for l in r.stdout.splitlines() if l.startswith("R ")][0].split()[1])
        self.assertLessEqual(outs["w8"] + 38, outs["w1"], outs)

    @unittest.skipUnless(shutil.which("mkfs.fat"), "no mkfs.fat")
    def test_fat32_extent_limit(self):
        img = os.path.join(self.tmp, "fat32b.img")
        fsimage.build_fat32(img)
        rc, out = self.run_tool(img, "0", "4")
        self.assertIn("fragmented.bin %d ENOSPC 21" % (20 * 512 + 17), out)

    def test_times(self):
        """the time of last change, FAT32 and exFAT, of files and folders"""
        for name, build in (("fat32t.img", fsimage.build_fat32), ("exfatt.img", fsimage.build_exfat)):
            if build is fsimage.build_fat32 and not shutil.which("mkfs.fat"):
                continue
            img = os.path.join(self.tmp, name)
            build(img)
            r = subprocess.run([self.exe, img, "0"], capture_output=True, text=True, env=dict(os.environ, FS_TIMES="1"))
            seen = [l.split(" ", 4)[1:4] for l in r.stdout.splitlines() if l.startswith("T ")]
            self.assertGreaterEqual(len(seen), 5, r.stdout)
            for t, cluster, size in seen:
                self.assertEqual(int(t, 16), fsimage.stamp(int(cluster), int(size)), name)

    def test_exfat(self):
        img = os.path.join(self.tmp, "exfat.img")
        stored = fsimage.build_exfat(img)
        rc, out = self.run_tool(img, "0")
        self.assertEqual(rc, 0, out)
        self.assertTrue(out.startswith("M exfat"), out)
        self.assertEqual(self.listing(out), fsimage.expected_lines(stored), out)
        frag = [l for l in out.splitlines() if "fragmented with" in l][0]
        self.assertTrue(frag.endswith(" 6"), frag)                     # 6 clusters, each its own run
        cont = [l for l in out.splitlines() if "contiguous.flac" in l][0]
        self.assertTrue(cont.endswith(" 1"), cont)

    def test_exfat_offset(self):
        """a volume behind an MBR at sector 2048"""
        img = os.path.join(self.tmp, "exfat_off.img")
        fsimage.build_exfat(img)
        with open(img, "rb") as fh:
            raw = fh.read()
        with open(img, "wb") as fh:
            fh.write(bytes(2048 * 512) + raw)
        rc, out = self.run_tool(img, "2048")
        self.assertEqual(rc, 0, out)
        self.assertIn("/Album/inner.txt", out)

    # fs_dir_filter: folders always; files whose name ends in "." + one of the extensions, decided on the raw
    # records. Names at and across a long-name record's edge (FAT32: 13 characters a record, exFAT: 15), so an
    # extension split between two records; case; no extension; longer and shorter extensions; a hidden ".flac"; a
    # folder named like a file; 8.3-only names
    FILTER = ("WAV", "FLAC", "MP3", "DSF", "DFF", "OPUS")
    NAMES = ["abcdefgh.flac", "abcdefghi.flac", "abcdefghij.flac", "abcdefghijk.flac", "abcdefghijkl.flac",
             "UPPER.FLAC", "song.Opus", "noext", "a.flacc", "x.fl", ".flac", "notes.txt", "long name.mp3",
             "\u3042\u3044.dsf", "z" * 200 + ".wav", "y" * 200 + ".txt"]

    def kept(self, name):
        base = name.rsplit("/", 1)[-1]
        return "." in base and base.rsplit(".", 1)[1].upper() in self.FILTER

    def ordered(self, out):
        return [l.rsplit(" ", 3)[0] if l.startswith("F ") else l for l in out.splitlines() if l[:2] in ("F ", "D ")]

    def check_filter(self, img):
        rc, full = self.run_tool(img, "0")
        self.assertEqual(rc, 0, full)
        r = subprocess.run([self.exe, img, "0"], capture_output=True, text=True,
                           env=dict(os.environ, FS_FILTER=",".join(self.FILTER)))
        self.assertEqual(r.returncode, 0, r.stdout)
        want = [l for l in self.ordered(full) if l.startswith("D ") or self.kept(l[2:])]
        self.assertEqual(self.ordered(r.stdout), want, r.stdout)
        got = {l[2:].rsplit("/", 1)[-1] for l in self.ordered(r.stdout) if l.startswith("F ")}
        return got

    @unittest.skipUnless(shutil.which("mkfs.fat"), "no mkfs.fat")
    def test_filter_fat32(self):
        img = os.path.join(self.tmp, "filt32.img")
        f = fsimage.Fat32(img, 80000)
        for i, n in enumerate(self.NAMES):
            f.add_file(f.root, n, fsimage.data(40 + i, 700), path="")
        sub = f.add_dir(f.root, "folder.flac", path="")
        f.add_file(sub, "inside.wav", fsimage.data(70, 300), path="/folder.flac")
        f.add_file(sub, "inside.jpg", fsimage.data(71, 300), path="/folder.flac")
        for short11, seed in ((b"TRACK   WAV", 80), (b"README  TXT", 81), (b"NOEXT      ", 82)):
            cs = f.alloc(1)
            f.put(cs, fsimage.data(seed, 400))
            f.dirs[f.root].append(fsimage._short_entry(short11, 0x20, cs[0], 400))
        f.finish()
        got = self.check_filter(img)
        self.assertIn("abcdefghi.flac", got)                           # ".fla" | "c" across two records
        self.assertIn("TRACK.WAV", got)                                # an 8.3 name
        self.assertNotIn("README.TXT", got)
        self.assertIn("inside.wav", got)
        self.assertNotIn("inside.jpg", got)
        self.assertIn(".flac", got)                                    # hidden is the browser's business

    def test_filter_exfat(self):
        img = os.path.join(self.tmp, "filtex.img")
        x = fsimage.ExFat(40000)
        root = []
        for i, n in enumerate(self.NAMES):
            blob = fsimage.data(40 + i, 700)
            cs = x.alloc(x.ncl(len(blob)), chain=False)
            x.put(cs, blob)
            root.append(fsimage._file_set(n, 0x20, cs[0], len(blob), True))
        x.finish(root)
        with open(img, "wb") as fh:
            fh.write(x.img)
        got = self.check_filter(img)
        self.assertIn("abcdefghijk.flac", got)                         # 16: ".fla" | "c" across two records
        self.assertIn("abcdefghij.flac", got)                          # 15: one record exactly
        self.assertNotIn("a.flacc", got)
        self.assertNotIn("noext", got)

    def test_exfat_cut_sets(self):
        """what a write cut in the middle leaves of an entry's records: the rest is not listed, and it takes no
        healthy file behind it out of the list (M-071). At every place in a sector, so also across its end"""
        whole = fsimage._file_set("a long name in three records.flac", 0x20, 9, 700, True)
        rec = [whole[i:i + 32] for i in range(0, len(whole), 32)]
        self.assertEqual(len(rec), 5)
        off = [bytes([r[0] & 0x7F]) + r[1:] for r in rec]              # a record marked unused
        rests = {"first alone": rec[:1], "first, the others unused": rec[:1] + off[1:], "no names": rec[:2],
                 "no names, the others unused": rec[:2] + off[2:], "one name": rec[:3], "two names": rec[:4],
                 "stream alone": rec[1:2], "names alone": rec[2:], "twice": rec[:1] + rec[:2]}
        img = os.path.join(self.tmp, "cut.img")
        for what, rest in rests.items():
            for before in range(16):
                x = fsimage.ExFat(8000)
                root, want = [off[0]] * before, []
                for i in range(3):
                    blob = fsimage.data(60 + i, 700)
                    cs = x.alloc(x.ncl(len(blob)), chain=False)
                    x.put(cs, blob)
                    want.append("whole%d.flac" % i)
                    root.append(fsimage._file_set(want[-1], 0x20, cs[0], len(blob), True))
                    if i < 2:
                        root.extend(rest)
                x.finish(root)
                with open(img, "wb") as fh:
                    fh.write(x.img)
                r = subprocess.run([self.exe, img, "0"], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                got = [l.split(" ")[1].lstrip("/") for l in r.stdout.splitlines() if l.startswith("F ")]
                self.assertEqual(got, want, (what, before))

    def test_garbage_is_rejected(self):
        img = os.path.join(self.tmp, "junk.img")
        with open(img, "wb") as fh:
            fh.write(fsimage.data(99, 512 * 64))
        rc, out = self.run_tool(img, "0")
        self.assertNotEqual(rc, 0)
        self.assertIn("E mount", out)


if __name__ == "__main__":
    unittest.main()
