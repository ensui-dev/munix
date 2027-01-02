# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Apps from files (services/appfiles) on the host under ASan + UBSan (tests/host/test_appfiles.c): whole, damaged and
foreign files on a FAT32 volume, in pieces, and on an exFAT one. Skipped without a host C compiler or mkfs.fat."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import fsimage  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
INC = ["services/appfiles/include", "services/apps/include", "services/storage/include", "sdk/include", "kernel/include"]
SRC = ["tests/host/test_appfiles.c", "services/appfiles/appfiles.c", "services/apps/app_loader.c", "services/apps/sha256.c",
       "services/storage/fs.c"]
OK, READ, NOT_APP, CUT, KIND, NEWER, BIG, ASKS = range(8)
ARENA = 65536


def app(name, code=3000, data=400, bss=100, stack=1024, perms=3, abi=0x00010003, kind=1, magic=0x5050414D, version=2, nrel=0, ver=b"1.2.3"):
    code, data = code & ~3, data & ~3
    body = fsimage.data(len(name) + code, code + data + 4 * nrel)
    head = struct.pack("<IHHIIIIIIIIII", magic, version, kind, abi, 0, perms, 0, code, data, bss, stack, 1, nrel)
    return head + b"org.example".ljust(32, b"\0") + name.encode("latin-1").ljust(16, b"\0") + hashlib.sha256(body).digest() + ver.ljust(32, b"\0") + body


def full(name, start, more=0):
    """an app that needs exactly the arena, with a start block of `start` bytes, or `more` than that"""
    return app(name, bss=((ARENA - 1024 - start) & ~7) - 160 - 3000 - 400 + more)


@unittest.skipUnless(CC and shutil.which("mkfs.fat"), "needs a host C compiler and mkfs.fat")
class AppFilesHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        cls.exe = os.path.join(cls.tmp, "t")
        base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all"] + ["-I" + i for i in INC] + SRC + ["-o", cls.exe]
        r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        cls.start = int(subprocess.run([cls.exe], capture_output=True, text=True, check=True).stdout)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    def fat32(self, files, folder="APPS", top=".munix"):
        img = os.path.join(self.tmp, "v.img")
        f = fsimage.Fat32(img, 80000)
        d = f.add_dir(f.add_dir(f.root, top), folder, path="/" + top)
        for name, blob, gap in files:
            f.add_file(d, name, blob, gap=gap, path="/A")
        f.finish()
        return img

    def run_on(self, img, expected, maximum=64, more=0):
        exp = os.path.join(self.tmp, "expected")
        with open(exp, "w") as fh:
            for i, (why, name, blob) in enumerate(expected):
                p = "-"
                if blob is not None:
                    p = os.path.join(self.tmp, f"w{i}")
                    with open(p, "wb") as g:
                        g.write(blob)
                fh.write(f"{why}|{name}|{p}\n")
            fh.write(f"+{more}\n")
        r = subprocess.run([self.exe, img, str(ARENA), str(maximum), exp], capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout, f"APPFILES OK {len(expected)}\n")

    def test_folder_without_end(self):
        """a chain that comes back to its start: the reading ends, with an error (M-115)"""
        img = os.path.join(self.tmp, "loop.img")
        f = fsimage.Fat32(img, 80000)
        for i in range(32):                      # 4 entries each: 4 of them fill a cluster
            f.add_file(f.root, f"a long name for a small file {i:03}.txt", b"x")
        f.finish()
        with open(img, "r+b") as h:
            b = h.read(512)
            spc, res, nfat = b[13], *struct.unpack_from("<HB", b, 14)
            fatsz, root = struct.unpack_from("<I", b, 36)[0], struct.unpack_from("<I", b, 44)[0]
            h.seek((res + nfat * fatsz) * 512)
            self.assertNotEqual(h.read(spc * 512)[-32], 0)       # its first cluster is full: no end mark in it
            for k in range(nfat):
                h.seek((res + k * fatsz) * 512 + root * 4)
                h.write(struct.pack("<I", root))
        r = subprocess.run([self.exe, img], capture_output=True, text=True, timeout=60)
        self.assertEqual((r.returncode, r.stdout), (0, "OK\n"), r.stderr)

    def test_fat32(self):
        snake, big = app("Snake"), app("Big one", code=50000)
        fits, over = full("Fits", self.start), full("Over", self.start, 4)
        self.run_on(self.fat32([
            ("snake.mapp", snake, 1), ("BIG.MAPP", big, 1), ("fits.mapp", fits, 0), ("over.mapp", over, 0),
            ("vm.mapp", app("Module", kind=2), 0), ("svc.mapp", app("Service", kind=3), 0),
            ("cut.mapp", app("Cut")[:-600], 0), ("long.mapp", app("Longer") + bytes(4), 0),
            ("newer.mapp", app("Newer", abi=0x00010063), 0), ("other.mapp", app("Other", abi=0x00020000), 0),
            ("older.mapp", app("Older", abi=0x00010000), 0),
            ("asks.mapp", app("Asks", perms=0x13), 0), ("font.mapp", app("Font", perms=0x43), 0),
            ("magic.mapp", app("X", magic=1), 0), ("v0.mapp", app("X", version=0), 0),
            ("v1.mapp", app("V1 app", version=1), 0), ("short.mapp", snake[:100], 0),
            ("empty.mapp", b"", 0), ("huge.mapp", app("Huge", code=80000), 0),
            ("reloc.mapp", app("Relocations", code=50000, nrel=4000), 0), ("noname.mapp", app(""), 0),
            ("odd.mapp", app("a\x01\xe9b"), 0), ("._snake.mapp", snake, 0), ("readme.txt", snake, 0),
            ("sixteen.mapp", app("Sixteen letters!"), 2), ("dup.mapp", snake, 0)]),
            [(OK, "a??b", app("a\x01\xe9b")), (ASKS, "Asks", None), (OK, "Big one", big), (CUT, "Cut", None),
             (NOT_APP, "empty", None), (OK, "Fits", fits), (OK, "Font", app("Font", perms=0x43)), (BIG, "Huge", None),
             (CUT, "Longer", None), (NOT_APP, "magic", None), (KIND, "Module", None), (NEWER, "Newer", None),
             (OK, "noname", app("")), (OK, "Older", app("Older", abi=0x00010000)), (NEWER, "Other", None),
             (BIG, "Over", over), (BIG, "Relocations", None), (NOT_APP, "short", None),
             (OK, "Sixteen letters!", app("Sixteen letters!")),
             (OK, "Snake", snake), (OK, "Snake", snake), (NOT_APP, "svc", None), (NOT_APP, "v0", None),
             (NEWER, "V1 app", None)])

    def test_versions(self):
        """What goes to the screen as the version: what the file says, or nothing. An app called =X has to be listed with version X."""
        good = ["1.2.0", "2027.01.02", "1.0.20270102", "1.2.0-beta.1", "1.0.0+b7"]
        bad = [b"", b"1" * 32, b"1.0\x1b[2J", b"1.0 ", b"1.\xe90", b"1.0%s", b"1.0\x7f"]
        files = [(f"g{i}.mapp", app("=" + v, ver=v.encode()), 0) for i, v in enumerate(good)]
        files += [(f"b{i}.mapp", app("=", code=3000 + 4 * i, ver=v), 0) for i, v in enumerate(bad)]
        want = [(OK, "=", app("=", code=3000 + 4 * i, ver=v)) for i, v in enumerate(bad)]
        self.run_on(self.fat32(files), want + [(OK, "=" + v, app("=" + v, ver=v.encode())) for v in sorted(good)])
        self.run_on(self.fat32([("l.mapp", app("Long", ver=b"1" * 31), 0)]), [(OK, "Long", app("Long", ver=b"1" * 31))])

    def test_full_list(self):
        names = ["Echo", "alfa", "Golf", "Bravo", "delta", "Charlie", "foxtrot"]
        self.run_on(self.fat32([(n + ".mapp", app(n), 0) for n in names]),
                    [(OK, n, app(n)) for n in ("alfa", "Bravo", "Charlie", "delta")], maximum=4, more=3)

    def test_full_list_keeps_what_can_start(self):
        """files that can't start never take the place of one that can, in whatever order the card has them"""
        junk, good = [f"a{i}" for i in range(6)], ["Echo", "Golf", "zulu"]
        bad, fine = [(n + ".mapp", b"no app", 0) for n in junk], [(n + ".mapp", app(n), 0) for n in good]
        want = [(NOT_APP, "a0", None)] + [(OK, n, app(n)) for n in good]
        for files in (bad + fine, fine + bad, bad[::-1] + fine[::-1], bad[:3] + fine[:2] + bad[3:] + fine[2:]):
            self.run_on(self.fat32(files), want, maximum=4, more=5)
        self.run_on(self.fat32(bad + fine), [(OK, n, app(n)) for n in good[:2]], maximum=2, more=7)
        self.run_on(self.fat32(bad), [(NOT_APP, n, None) for n in junk[:4]], maximum=4, more=2)

    def test_no_folder(self):
        self.run_on(self.fat32([("snake.mapp", app("Snake"), 0)], folder="GAMES"), [])
        self.run_on(self.fat32([("snake.mapp", app("Snake"), 0)], top="OTHER"), [])      # (a folder inside a folder)
        self.run_on(self.fat32([("snake.mapp", app("Snake"), 0)], folder="apps", top=".Munix"), [(OK, "Snake", app("Snake"))])
        self.run_on(self.fat32([]), [])
        img = os.path.join(self.tmp, "f.img")           # a file where the folder should be
        f = fsimage.Fat32(img, 80000)
        f.add_file(f.add_dir(f.root, ".munix"), "APPS", app("Snake"), path="/.munix")
        f.finish()
        self.run_on(img, [])

    def test_anywhere_at_the_top(self):
        """at the top and in any folder there, beside music; not deeper, not in hidden folders. The places after a folder
        in the root's own list are still found: the walk comes back to where it was"""
        img = os.path.join(self.tmp, "t.img")
        f = fsimage.Fat32(img, 80000)
        want = []
        def put(d, name, path, show=True, gap=0):
            blob = app(name)
            f.add_file(d, name.lower().replace(" ", "") + ".mapp", blob, gap=gap, path=path)
            if show:
                want.append((OK, name, blob))
        put(f.root, "Top first", "/")
        for i in range(34):                             # the root fills more than one read
            d = f.add_dir(f.root, f"Some artist {i:02}", path="/")
            f.add_file(d, "01 song.flac", b"x" * 700, path=f"/Some artist {i:02}")
            if i in (0, 9, 33):
                put(d, f"In folder {i:02}", f"/Some artist {i:02}", gap=1)
            if i == 9:
                put(f.add_dir(d, "deeper", path=f"/Some artist {i:02}"), "Too deep", "/d", show=False)
        put(f.add_dir(f.root, ".Trashes", path="/"), "Thrown away", "/t", show=False)
        home = f.add_dir(f.root, ".munix", path="/")
        put(home, "Not here", "/.munix", show=False)
        put(f.add_dir(home, "apps", path="/.munix"), "In our own", "/.munix/apps")
        put(f.root, "Top last", "/", gap=2)
        f.finish()
        self.run_on(img, sorted(want, key=lambda x: x[1].lower()))

    def test_exfat(self):
        x = fsimage.ExFat(40000)
        whole, pieces = app("Whole", code=40000), app("Pieces", code=50000)
        raw = b""
        for name, blob, chain in (("whole.mapp", whole, False), ("pieces.mapp", pieces, True), ("none.mapp", b"", False)):
            cs = x.alloc(x.ncl(len(blob)), chain=chain, gap=2 if chain else 0) if blob else [0]
            if blob:
                x.put(cs, blob)
            raw += fsimage._file_set(name, 0x20, cs[0], len(blob), bool(blob) and not chain)
        size = x.spc * 512
        inner, outer = x.alloc(1, chain=False), x.alloc(1, chain=False)
        x.put(inner, raw)
        x.put(outer, fsimage._file_set("Apps", 0x10, inner[0], size, True))
        x.finish([fsimage._file_set(".munix", 0x10, outer[0], size, True)])
        img = os.path.join(self.tmp, "x.img")
        with open(img, "wb") as fh:
            fh.write(x.img)
        self.run_on(img, [(NOT_APP, "none", None), (OK, "Pieces", pieces), (OK, "Whole", whole)])


if __name__ == "__main__":
    unittest.main()
