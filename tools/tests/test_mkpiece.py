# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""tools/mkpiece.py on code compiled and linked as the Makefile does it: what runs anywhere is packed, what would be tied to one
place is refused, with the name of what ties it."""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import mkpiece  # noqa: E402

CC = shutil.which("arm-none-eabi-gcc")
with open(os.path.join(ROOT, "Makefile"), encoding="utf-8") as _f:
    FLAGS = re.search(r"^PIECEFLAGS := (.*)$", _f.read(), re.M)[1].split()

GOOD = """
static const unsigned short t[] = { 3, 1, 4, 1, 5, 9, 2, 6 };
static const char *const none = 0;
__attribute__((noinline)) static int inner(int a) { return t[a & 7] + a; }
int first(int a) { return inner(a) * 2; }
int second(int a, int (*f)(int)) {
    const char *s = a ? "yes" : "no";
    switch (a) { case 0: return f(1); case 1: return inner(2); case 2: return f(7); case 3: return 9; case 4: return f(3); case 5: return s[1]; }
    return none ? 1 : first(a);
}
"""


@unittest.skipUnless(CC, "needs arm-none-eabi-gcc")
class MkPiece(unittest.TestCase):
    def pack(self, src, entries=("first", "second")):
        with tempfile.TemporaryDirectory() as tmp:
            c, o, e = (os.path.join(tmp, "p." + x) for x in ("c", "o", "elf"))
            with open(c, "w") as f:
                f.write(src)
            subprocess.run([CC, "-mcpu=cortex-m3", "-mthumb", "-Os", "-std=c11", "-ffreestanding", "-fno-common", "-ffunction-sections",
                            "-fdata-sections", *FLAGS, "-c", c, "-o", o], check=True)
            subprocess.run([CC, "-mcpu=cortex-m3", "-mthumb", "-nostdlib", "-Wl,--gc-sections", "-Wl,--emit-relocs", "-Wl,-e,0",
                            *[f"-Wl,-u,{x}" for x in entries],
                            "-T", os.path.join(ROOT, "tools", "piece.ld"), o, "-o", e], check=True, capture_output=True)
            with open(e, "rb") as f:
                return mkpiece.build(f.read(), list(entries))

    def test_good(self):
        p = self.pack(GOOD)
        magic, size, n, a, b = struct.unpack_from("<5I", p)
        self.assertEqual((magic, size, n), (mkpiece.MAGIC, len(p), 2))
        self.assertTrue(a & 1 and b & 1 and a != b and 24 <= min(a, b) and max(a, b) < size)
        self.assertEqual(len(p) % 4, 0)
        q = self.pack(GOOD, ("second", "first"))
        self.assertEqual(struct.unpack_from("<2I", q, 12), (b, a))

    def refused(self, src, why):
        with self.assertRaisesRegex(mkpiece.PieceError, why):
            self.pack(src, ("first",))

    def test_refused(self):
        self.refused("static int n; int first(void) { return ++n; }", "bss.*no variables")
        self.refused("static int n = 4; int first(void) { return ++n; }", "data.*no variables")
        self.refused("static int a(void){return 1;} static int b(void){return 2;} static int (*const volatile t[])(void) = {a, b};"
                     "int first(int i) { return t[i](); }", "by its address|no variables")
        for src in ("int other(int); int first(int i) { return other(i) + 1; }", "extern int far; int first(void) { return far; }"):
            with self.assertRaises(subprocess.CalledProcessError) as cm:      # the linker says it already
                self.pack(src, ("first",))
            self.assertRegex(cm.exception.stderr.decode(), "undefined reference to `(other|far)'")
        with self.assertRaisesRegex(mkpiece.PieceError, "no function second"):
            self.pack("int first(void) { return 1; }")


if __name__ == "__main__":
    unittest.main()
