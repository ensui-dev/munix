# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Run records and pages are public: no card or chip serial number in them (tests/results/README.md). A card's CID
holds its serial number (PSN), so neither its four words nor the PSN's value may stand there; MID, OID, PNM and PRV may."""
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HEX = r"(?:0x)?[0-9A-Fa-f]{8}\b"
BAD = [re.compile(r"\bCID\b[\s:=]*" + HEX + r"\s+" + HEX), re.compile(r"\bPSN\b[\s:=]*(?:0x[0-9A-Fa-f]{2,}|[0-9A-Fa-f]{8}\b)")]


def finds(text):
    return [text.count("\n", 0, m.start()) + 1 for b in BAD for m in b.finditer(text)]


class ResultsPrivate(unittest.TestCase):
    def test_no_serial_numbers(self):
        for top in ("tests/results", "docs"):
            for d, _, files in os.walk(os.path.join(ROOT, top)):
                for f in files:
                    if f.endswith((".md", ".toml", ".txt", ".log")):
                        path = os.path.join(d, f)
                        with open(path, encoding="utf-8", errors="replace") as h:
                            # (the line only: the value itself must not reach a public build log)
                            self.assertEqual(finds(h.read()), [], os.path.relpath(path, ROOT) + ": serial number at line")

    def test_the_check_itself(self):
        self.assertEqual(finds("a\nCID 01234567 89ABCDEF 0 0"), [2])
        self.assertEqual(finds("CID\n0x01234567 0x89ABCDEF"), [1])
        self.assertEqual(finds("PRV 0x10, PSN\n0x12345678, MDT"), [1])
        self.assertEqual(finds("CID (serial number left out; MID 0x9F), PSN never shown, CID, CSD 01234567 89ABCDEF"), [])


if __name__ == "__main__":
    unittest.main()
