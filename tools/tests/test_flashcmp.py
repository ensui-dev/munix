# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""tools/flashcmp.py: what differs between two copies of the internal storage, and where."""
import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import flashcmp  # noqa: E402

VOL, N, ALL = 5000, 3000, 9000


def boot(n):
    b = bytearray(512)
    b[11:13] = b"\x00\x02"
    b[82:90] = b"FAT32   "
    struct.pack_into("<I", b, 32, n)
    b[510:] = b"\x55\xaa"
    return bytes(b)


class FlashCmp(unittest.TestCase):
    def run_it(self, changed, size=ALL, args=()):
        a = bytearray(ALL * 512)
        a[VOL * 512:VOL * 512 + 512] = boot(N)
        a[(VOL + 6) * 512:(VOL + 6) * 512 + 512] = boot(N - 6)            # its copy of the boot sector: smaller
        a[100 * 512:100 * 512 + 512] = boot(ALL)                          # one that can't fit
        b = bytearray(a)
        for s in changed:
            b[s * 512 + 511] ^= 1
        with tempfile.TemporaryDirectory() as tmp:
            p = [os.path.join(tmp, n) for n in ("a", "b", "v")]
            with open(p[0], "wb") as f:
                f.write(a)
            with open(p[1], "wb") as f:
                f.write(b[:size * 512])
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                r = flashcmp.main([p[0], p[1], "--volume", p[2]])
            got = b""
            if r < 2:
                with open(p[2], "rb") as f:
                    got = f.read()
                self.assertEqual(got, bytes(b[VOL * 512:(VOL + N) * 512]))
            return r, out.getvalue()

    def test_where(self):
        self.assertEqual(self.run_it([]), (0, f"volume at {VOL}, {N} sectors. Changed in it: 0, elsewhere: 0\n"))
        r, t = self.run_it([VOL + 1, VOL + 2, VOL + N - 1])
        self.assertEqual((r, t.splitlines()[:2]), (0, ["  volume +1: 2 sectors", f"  volume +{N - 1}: 1 sectors"]))
        for s in (0, VOL - 1, VOL, VOL + N, ALL - 1, 4095, 4096):
            r, t = self.run_it([s])
            self.assertEqual((r, t.splitlines()[0]), (1, f"  OUTSIDE {s}: 1 sectors"))
        self.assertEqual(self.run_it([4095, 4096])[1].splitlines()[0], "  OUTSIDE 4095: 2 sectors")
        self.assertEqual(self.run_it([VOL + N - 1, VOL + N])[0], 1)        # a run across the end

    def test_cant_compare(self):
        self.assertEqual(self.run_it([], size=ALL - 1)[0], 2)


if __name__ == "__main__":
    unittest.main()
