# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The library's file on a card (services/library/index/libfile.c) on made-up FAT32 and exFAT volumes, judged by fsck where
it is installed."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.dirname(__file__))
import fsimage  # noqa: E402

HOSTCC = shutil.which("cc") or shutil.which("gcc")
KEY = 0x1234ABCD ^ 1000000000 * 0x9E3779B1 & 0xFFFFFFFF
NAME, SIZE = f"{KEY:08X}.IDX", 16384 * 512


def fat32(path, state, sectors=80000):
    f = fsimage.Fat32(path, sectors)
    f.add_file(f.root, "song.flac", fsimage.data(1, 70000), gap=1)
    if state:
        d = f.add_dir(f.root, ".munix")
        size = SIZE if state == "pieces" else SIZE - 512
        f.add_file(d, NAME, bytes(size), gap=1 if state == "pieces" else 0, path="/.munix")
        for where, short in ((d, NAME.replace(".", "").encode()), (f.root, b"MUNIX~1    ")):     # as a computer names them
            f.dirs[where] = [e for e in f.dirs[where][:-1] if where == f.root or e[11] != 0x0F] + [short + f.dirs[where][-1][11:]]
            while f.dirs[where][-2][11] == 0x0F and where != d:
                del f.dirs[where][-2]
    f.finish()


def exfat(path, state, sectors=60000, dirty=False, broken=False, shared=None):
    x = fsimage.ExFat(sectors)
    root = []
    blob = fsimage.data(2, 70000)
    cs = x.alloc(x.ncl(len(blob)), gap=1)
    x.put(cs, blob)
    root.append(fsimage._file_set("song.flac", 0x20, cs[0], len(blob), False))
    if state:
        size = SIZE if state == "pieces" else SIZE - 512
        cs = x.alloc(x.ncl(size), gap=1 if state == "pieces" else 0)
        raw = fsimage._file_set(NAME, 0x20, cs[0], size, False)
        d = x.alloc(1, chain=False)
        x.put(d, raw)
        root.append(fsimage._file_set(".munix", 0x10, d[0], x.spc * 512, True))
    if shared:                                    # a file that begins in a cluster of ours, as damage leaves it
        root.append(fsimage._file_set("other.flac", 0x20, {"index": cs[len(cs) // 2], "folder": d[0]}[shared], 3000, True))
    if broken:                                    # a cluster in use that is marked free
        x.used.discard(cs[0])
    x.finish(root)
    if dirty:
        x.img[106] |= 2
    with open(path, "wb") as fh:
        fh.write(x.img)


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibfileHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(prefix="munix-libfile-")
        cls.exe = os.path.join(cls.dir.name, "test_libfile")
        cls.build(cls.exe, "-fsanitize=address,undefined", "-fno-sanitize-recover=all")

    @staticmethod
    def build(exe, *flags):
        subprocess.run([HOSTCC, "-std=c11", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-clobbered", *flags,
                        "-Iservices/library/include", "-Iservices/library/index/include", "-Iservices/storage/include",
                        "-Isoc/rknanod/include", "services/library/index/libfile.c", "services/library/pager.c", "services/library/index/idxfile.c",
                        "services/storage/fs.c",
                        "services/storage/fsw.c", "services/storage/fswcheck.c", "soc/rknanod/src/crc32.c", "tests/host/test_libfile.c", "-o", exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_it(self, *args, exe=None):
        r = subprocess.run([exe or self.exe, *args], capture_output=True, text=True, timeout=600)
        self.assertEqual(r.returncode, 0, r.stdout[-800:] + r.stderr[-2000:])
        return r.stdout

    def good(self, make, state, fsck):
        img, out = os.path.join(self.dir.name, "img"), os.path.join(self.dir.name, "out")
        make(img, state)
        print(self.run_it(img, "new", out).splitlines()[0])
        if shutil.which(fsck[0]):
            r = subprocess.run([*fsck, out], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_new_fat32(self):
        self.good(fat32, "", ["fsck.fat", "-n"])

    def test_new_exfat(self):
        self.good(exfat, "", ["fsck.exfat", "-n"])

    def test_left_by_a_computer(self):
        for state in ("pieces", "size"):
            self.good(exfat, state, ["fsck.exfat", "-n"])
            self.good(fat32, state, ["fsck.fat", "-n"])

    def test_grown(self):
        img = os.path.join(self.dir.name, "img")
        fat32(img, "", 160000)
        print(self.run_it(img, "grow").splitlines()[0])
        exfat(img, "", 160000)
        print(self.run_it(img, "grow").splitlines()[0])

    def test_what_a_cut_costs(self):
        img, fast = os.path.join(self.dir.name, "img"), os.path.join(self.dir.name, "fast")
        self.build(fast)                         # (every single write: with the sanitizers it takes minutes)
        for make in (fat32, exfat):
            make(img, "", 240000)
            print(self.run_it(img, "costs", exe=fast).splitlines()[0])

    def test_refused(self):
        img = os.path.join(self.dir.name, "img")
        exfat(img, "", sectors=16000)
        self.assertIn("make -16", self.run_it(img, "refused"))
        exfat(img, "", dirty=True)
        self.assertEqual(self.run_it(img, "refused"), "open 1 make -21 writes 0\n")

    def test_not_ejected(self):
        img = os.path.join(self.dir.name, "img")
        for state in ("", "size"):
            exfat(img, state, dirty=True)
            self.assertEqual(self.run_it(img, "check"), "check 0 writes 0 make 0\n")
            exfat(img, state, dirty=True, broken=True)
            self.assertEqual(self.run_it(img, "check"), "check -21 writes 0 make -21\n")
        for shared in ("index", "folder"):
            exfat(img, "size", dirty=True, shared=shared)
            self.assertEqual(self.run_it(img, "check"), "check -21 writes 0 make -21\n")


if __name__ == "__main__":
    unittest.main()
