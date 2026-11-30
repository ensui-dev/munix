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

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_tool(self, *args):
        r = subprocess.run([self.exe] + list(args), capture_output=True, text=True)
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

    @unittest.skipUnless(shutil.which("mkfs.fat"), "no mkfs.fat")
    def test_fat32_extent_limit(self):
        img = os.path.join(self.tmp, "fat32b.img")
        fsimage.build_fat32(img)
        rc, out = self.run_tool(img, "0", "4")
        self.assertIn("fragmented.bin %d ENOSPC 21" % (20 * 512 + 17), out)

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

    def test_garbage_is_rejected(self):
        img = os.path.join(self.tmp, "junk.img")
        with open(img, "wb") as fh:
            fh.write(fsimage.data(99, 512 * 64))
        rc, out = self.run_tool(img, "0")
        self.assertNotEqual(rc, 0)
        self.assertIn("E mount", out)


if __name__ == "__main__":
    unittest.main()
