# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The order of names in the music library (services/library/index/collate.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unicodedata
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class CollateHost(unittest.TestCase):
    def test_order(self):
        with tempfile.TemporaryDirectory(prefix="munix-collate-") as tmp:
            exe = os.path.join(tmp, "test_collate")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/library/include", "-Iservices/library/index/include", "services/library/index/collate.c",
                            "tests/host/test_collate.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])
            self.kana(exe)

    def kana(self, exe):
        """every kana's plain one, marks and vowel, against Unicode's names and decompositions"""
        texts, want = [], []
        for c in [*range(0x3041, 0x3097), *range(0x30A1, 0x30F7), *range(0xFF66, 0xFF9E)]:
            if c == 0xFF70:
                continue                                        # the long mark: behind each of the others
            full = unicodedata.normalize("NFKC", chr(c))
            first, *marks = unicodedata.normalize("NFD", full)
            name = unicodedata.name(first).split("LETTER ")[1]  # "SMALL TU", "KA"
            small = name.startswith("SMALL ")
            name = name.replace("SMALL ", "")
            plain = ord(unicodedata.lookup("HIRAGANA LETTER " + name))
            mark = 0 if small else {"": 1, "\u3099": 2, "\u309a": 3}["".join(marks)]
            vowel = {"A": 0x3042, "I": 0x3044, "U": 0x3046, "E": 0x3048, "O": 0x304A}.get(name[-1], 0x309C)
            for long_mark in "\u30fc\uff70":
                texts.append(chr(c) + long_mark)
                want.append("2%06x.%d 2%06x.0 " % (plain, mark, vowel))
        self.assertEqual(len(texts), 2 * (86 + 86 + 55))
        r = subprocess.run([exe, *texts], capture_output=True, text=True, timeout=120, check=True)
        self.assertEqual(r.stdout.splitlines(), want)


if __name__ == "__main__":
    unittest.main()
