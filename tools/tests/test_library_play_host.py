#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/appsrv/library_play (playing from the library's lists) on the host, under ASan + UBSan, with the player, the
library and the main loop's hooks replaced (tests/host/test_library_play.c)."""

import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HOSTCC = shutil.which("cc")
INC = ["services/appsrv/include", "services/appsrv/library/include", "services/appsrv/library_task/include",
       "services/appsrv/library_play/include", "services/appsrv/player/include", "services/player/include", "services/hooks/include",
       "services/lend/include", "services/library/include", "services/library/index/include", "services/storage/include", "sdk/include", "kernel/include",
       "kernel/user/include", "coreb/include", "soc/rknanod/include"]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibraryPlayHost(unittest.TestCase):
    def test_library_play(self):
        with tempfile.TemporaryDirectory(prefix="munix-libplay-") as tmp:
            exe = os.path.join(tmp, "test_library_play")
            subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", *("-I" + i for i in INC), "services/appsrv/library_play/library_play.c",
                            "tests/host/test_library_play.c", "-o", exe], cwd=ROOT, check=True)
            for how in ([], ["taken up"], ["no list kept"], ["nothing plays"], ["internal volume"], ["the list is of another song"],
                        ["pulled before it opens"], ["pulled while it opens"], ["fails"], ["built for the first time"], ["no music"],
                        ["a computer"], ["another song"], ["another folder"], ["a list chosen"], ["hangs"], ["not in the list"], ["never taken"],
                        ["something opened"], ["another song, known late"], ["later: the same song"], ["later: another song"], ["later: not in the list"],
                        ["later: changed at that moment"], ["later: opened something"], ["later: opened at that moment"],
                        ["later: another card"]):
                r = subprocess.run([exe, *how], capture_output=True, text=True, timeout=120)
                self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
