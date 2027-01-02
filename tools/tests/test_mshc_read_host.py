# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""soc/rknanod/mshc on the host: reads, and a transfer that stays open between them (tests/host/test_mshc_read.c)."""
import unittest

import test_mshc_write_host as w


@unittest.skipUnless(w.CC, "no host C compiler")
class MshcReadHost(unittest.TestCase):
    def test_reads(self):
        w.run_on_the_model(self, "tests/host/test_mshc_read.c")


if __name__ == "__main__":
    unittest.main()
