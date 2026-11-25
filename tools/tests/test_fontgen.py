# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The console font: readable source and generated C file agree; glyph rules hold."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import fontgen  # noqa: E402


class Font(unittest.TestCase):
    def test_generated_file_is_up_to_date(self):
        self.assertEqual(fontgen.main(["--check"]), 0, "run python3 -I tools/fontgen.py")

    def test_every_printable_glyph_but_space_has_ink(self):
        for code, bits in fontgen.load():
            if code != 0x20:
                self.assertTrue(any(bits), hex(code))
            self.assertTrue(all(b < 32 for b in bits))


if __name__ == "__main__":
    unittest.main()
