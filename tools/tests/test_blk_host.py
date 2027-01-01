# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/storage/blk.c on the host (tests/host/test_blk.c): who may ask, and which functions it runs"""
import os
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class BlkHost(unittest.TestCase):
    def test_blk(self):
        for more in ([], ["-DNO_CHAIN"]):        # an image without one of the three
            with tempfile.TemporaryDirectory() as d:
                exe = os.path.join(d, "t")
                # addresses are 32-bit words in a message: a program below 4 GiB
                subprocess.run(["gcc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-no-pie", "-fno-pie", *more,
                                "-Ikernel/include", "-Iservices/storage/include", "services/storage/blk.c",
                                "tests/host/test_blk.c", "-o", exe], cwd=ROOT, check=True)
                r = subprocess.run([exe], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout)
                self.assertIn("BLK OK", r.stdout)


if __name__ == "__main__":
    unittest.main()
