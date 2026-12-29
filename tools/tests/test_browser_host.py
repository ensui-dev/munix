# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The folder browser (services/browser) on the host under ASan + UBSan, on a FAT32 and an exFAT image
(tools/tests/fsimage.py): every folder walked; folders before playable files, each group sorted without case;
hidden names, empty and unplayable files left out; the player's name hash per entry. Skipped without a host C
compiler or mkfs.fat."""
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
NOT_MUSIC = ("system volume information", "$recycle.bin")    # folders, at the top only (M-081)
PLAY = (".wav", ".flac", ".mp3", ".dsf", ".dff", ".opus")


def fnv(name):
    h = 2166136261
    for ch in name.upper():
        h = ((h ^ ord(ch)) * 16777619) & 0xFFFFFFFF
    return h or 1


def expected(stored):
    """the browser's lines for a {path: blob} tree (directories end in '/')"""
    tree = {}
    for p, blob in stored.items():
        parts = [x for x in p.split("/") if x]
        isdir = p.endswith("/")
        parent = "/" + "/".join(parts[:-1])
        tree.setdefault(parent.rstrip("/") or "/", []).append((parts[-1], isdir, blob))
        if isdir:
            tree.setdefault("/" + "/".join(parts), [])
    out = []

    def walk(path, depth):
        items = [(n, d, b) for n, d, b in tree.get(path, []) if not n.startswith(".") and
                 (d or (n.lower().endswith(PLAY) and len(b))) and not (d and path == "/" and n.lower() in NOT_MUSIC)]
        items.sort(key=lambda x: (not x[1], x[0].upper()))
        for n, d, _ in items:
            out.append(f"{depth} {'D' if d else 'F'} {fnv(n):08x} {n[:39]}")   # PG_NAME - 1 (ASCII names here)
            if d:
                walk((path.rstrip("/") + "/" + n), depth + 1)
    walk("/", 0)
    return out


@unittest.skipUnless(CC, "needs a host C compiler")
class BrowserHost(unittest.TestCase):
    def run_on(self, img, stored, label=""):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "t")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-Iservices/storage/include",
                    "-Iservices/browser/include", "-Iservices/library/include", "tests/host/test_browser.c", "services/browser/browser.c",
                    "services/storage/fs.c", "services/library/pager.c", "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe, img], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            lines = r.stdout.splitlines()
            self.assertEqual(lines[-2:], ["END /", "LABEL " + label])
            self.assertEqual(lines[:-2], expected(stored))

    @unittest.skipUnless(shutil.which("mkfs.fat"), "needs mkfs.fat")
    def test_fat32(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "f.img")
            f = fsimage.Fat32(img, 80000)
            amb = f.add_dir(f.root, "Ambient")
            for i, n in enumerate(("03 Paper Boats.flac", "01 Morning Light.flac", "02 harbour at dusk.FLAC",
                                   "cover.jpg", "notes.txt", "04 Empty.wav")):
                f.add_file(amb, n, fsimage.data(i, 0 if "Empty" in n else 3000 + i), path="/Ambient")
            bonus = f.add_dir(amb, "Bonus", path="/Ambient")
            f.add_file(bonus, "Live take.mp3", fsimage.data(9, 4000), path="/Ambient/Bonus")
            f.add_dir(f.root, "jazz")
            f.add_dir(f.root, ".hidden")
            for where, path in ((f.root, ""), (amb, "/Ambient")):    # marked as hidden, as the system's
                for n, attr in (("veiled", 0x12), ("sys.flac", 0x24), ("AlbumArt.mp3", 0x26)):
                    if attr & 0x10:
                        f.add_dir(where, n, path=path)
                    else:
                        f.add_file(where, n, fsimage.data(33, 2000), path=path)
                    e = bytearray(f.dirs[where][-1])
                    e[11] = attr
                    f.dirs[where][-1] = bytes(e)
                    f.stored.pop(path + "/" + n + ("/" if attr & 0x10 else ""))
            for n in ("System Volume Information", "MUNIX", "$Recycle.Bin", "Android", "System"):
                f.add_file(f.add_dir(f.root, n), "in.flac", fsimage.data(30, 2000), path="/" + n)
            f.add_file(f.add_dir(amb, "MUNIX", path="/Ambient"), "in.flac", fsimage.data(31, 2000), path="/Ambient/MUNIX")
            f.add_file(f.root, "MUNIX.wav", fsimage.data(32, 2000))
            f.add_file(f.root, "b song.mp3", fsimage.data(20, 2000))
            f.add_file(f.root, "A song.dsf", fsimage.data(21, 2000))
            f.add_file(f.root, "readme.txt", b"x")
            f.add_file(f.root, "A rather long file name that is longer than forty-seven characters.wav",
                       fsimage.data(22, 600))
            f.add_label("MY MUSIC")
            f.finish()
            self.run_on(img, f.stored, "MY MUSIC")

    def test_chunks_in_ram(self):
        self.chunks_in_ram([])
        self.chunks_in_ram(["two"])                  # with a second chunk, as a product with the room gives one

    def chunks_in_ram(self, extra):
        # two chunks kept (F-004): a screen scrolled back and forth over a chunk border reads nothing once the two
        # chunks are in RAM; a third replaces the least recently used; the pager's groups of ranges fill a chunk
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "c.img")
            x = fsimage.ExFat(1 << 16, spc_shift=3)              # 4 KiB clusters: the folder spans several
            raw = b""
            for i in range(200):
                c = x.alloc(1, chain=False)
                x.put(c, b"data")
                raw += fsimage._file_set("Artist - Album - %03d Track number %d.flac" % ((i * 37) % 200, i), 0x20,
                                         c[0], 4, True)
            cs = x.alloc(x.ncl(len(raw)), chain=True)
            x.put(cs, raw)
            x.finish([fsimage._file_set("Big", 0x10, cs[0], len(cs) * x.spc * 512, False)])
            with open(img, "wb") as fh:
                fh.write(x.img)
            exe = os.path.join(tmp, "t")
            r = subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                "-Iservices/storage/include", "-Iservices/browser/include",
                                "-Iservices/library/include", "tests/host/test_browser.c",
                                "services/browser/browser.c", "services/storage/fs.c", "services/library/pager.c",
                                "-o", exe], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe, img, "border", *extra], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            out = dict(line.split(" ", 1) for line in r.stdout.splitlines())
            self.assertEqual(out["TOPFREE"], "0")    # the top came with the folder's open (pg_open_first)
            self.assertEqual(out["NCHUNKS"], "2" if extra else "1")
            # a screen moved back and forth over a border 20 times: the pager's chunks are anchored on the range of
            # the row asked for, so once read, one chunk holds the whole screen (fixed chunk borders took 40 reads)
            self.assertLessEqual(int(out["ACROSS"]), 0 if extra else 2)
            if extra:                                # two chunks kept
                self.assertEqual(out["PROBE"], "2")
                self.assertLessEqual(int(out["THREE"]), 2)   # a third chunk replaces the least recently used
            self.assertEqual(out["BAD"], "0 N 200")
            # scrolling a screen through all 200 rows, down then up: a chunk read about every 48 rows (64 less the
            # margin), never a read for each redraw at a chunk's edge
            self.assertLessEqual(int(out["SCROLLDOWN"]), 6, out["SCROLLDOWN"])
            self.assertLessEqual(int(out["SCROLLUP"]), 6, out["SCROLLUP"])
            na, nb = map(int, out["SIZES"].split())
            # the chunks are full (64 entries) wherever they are anchored
            self.assertEqual((na, nb), (64, 64))
            print("chunks of %d and %d entries" % (na, nb))
            r = subprocess.run([exe, img, "lend", *extra], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            # without a second chunk nothing to lend; with one, no row shows the borrower's data, the chunk in use
            # stays in RAM, and the memory is taken back when a list needs it
            self.assertEqual(r.stdout.strip(), "LEND BAD 0 REREAD 0 TAKEN 1 SIZE 7936" if extra else "NONE 1 0")

    @unittest.skipUnless(shutil.which("mkfs.fat"), "needs mkfs.fat")
    def test_fat32_no_label(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "f.img")
            f = fsimage.Fat32(img, 80000)
            f.add_file(f.root, "a.mp3", fsimage.data(1, 2000))
            f.finish()
            self.run_on(img, f.stored)               # the boot sector's NO NAME counts as none

    @unittest.skipUnless(shutil.which("mkfs.fat"), "needs mkfs.fat")
    def test_fat32_label_zeros(self):
        # some formatters leave the boot sector's name field at zeros: no name, not eleven question marks
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "f.img")
            f = fsimage.Fat32(img, 80000)
            f.add_file(f.root, "a.mp3", fsimage.data(1, 2000))
            f.img[71:82] = bytes(11)
            f.finish()
            self.run_on(img, f.stored)

    def test_exfat(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "x.img")
            stored = fsimage.build_exfat(img)
            self.run_on(img, stored, "MUNIXEX")
            # the sub-folder holds no playable file in that image: the walk must still enter it (checked by the
            # FAT32 case's contents); here only the order and the root are compared


if __name__ == "__main__":
    unittest.main()
