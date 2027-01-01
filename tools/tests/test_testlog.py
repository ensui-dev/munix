# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""tools/testlog.py: the logs that test images leave on the internal flash (docs/testlog.md)."""
import os
import struct
import sys
import unittest
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import testlog  # noqa: E402


def log(run, text=b"T38  DONE: PASS\n", name=b"T38"):
    head = struct.pack("<2I12s8I", 0x474F4C54, 1, name, 0x1234, run, len(text), zlib.crc32(text), 1, 1, 2, 0)
    head += struct.pack("<I", zlib.crc32(head))
    return (head.ljust(512, b"\0") + text).ljust(32 * 512, b"\0")


class TestLog(unittest.TestCase):
    def test_order_and_place(self):
        got = testlog.logs(b"\xff" * 1024 + log(8) + b"\xff" * 16384 + log(7))
        self.assertEqual([x["run"] for x in got], [7, 8])
        self.assertTrue(all(x["whole"] and x["finished"] and x["image"] == "T38" for x in got))

    def test_damage(self):
        bad = bytearray(log(1))
        bad[24] ^= 1                            # the header: not a log
        self.assertEqual(testlog.logs(bytes(bad)), [])
        bad = bytearray(log(1))
        bad[515] ^= 1                           # the text: shown, but not as whole
        self.assertFalse(testlog.logs(bytes(bad))[0]["whole"])
        self.assertFalse(testlog.logs(log(1)[:514])[0]["whole"])


if __name__ == "__main__":
    unittest.main()
