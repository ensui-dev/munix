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
PLAY = (".wav", ".flac", ".mp3", ".dsf", ".dff")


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
                 (d or (n.lower().endswith(PLAY) and len(b)))]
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
            f.add_file(f.root, "b song.mp3", fsimage.data(20, 2000))
            f.add_file(f.root, "A song.dsf", fsimage.data(21, 2000))
            f.add_file(f.root, "readme.txt", b"x")
            f.add_file(f.root, "A rather long file name that is longer than forty-seven characters.wav",
                       fsimage.data(22, 600))
            f.add_label("MY MUSIC")
            f.finish()
            self.run_on(img, f.stored, "MY MUSIC")

    @unittest.skipUnless(shutil.which("mkfs.fat"), "needs mkfs.fat")
    def test_fat32_no_label(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "f.img")
            f = fsimage.Fat32(img, 80000)
            f.add_file(f.root, "a.mp3", fsimage.data(1, 2000))
            f.finish()
            self.run_on(img, f.stored)               # the boot sector's NO NAME counts as none

    def test_exfat(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "x.img")
            stored = fsimage.build_exfat(img)
            self.run_on(img, stored, "MUNIXEX")
            # the sub-folder holds no playable file in that image: the walk must still enter it (checked by the
            # FAT32 case's contents); here only the order and the root are compared


if __name__ == "__main__":
    unittest.main()
