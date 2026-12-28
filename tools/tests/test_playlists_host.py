# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Playlists in the library's index (services/library/playlists) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")
INC = ["services/storage/include", "sdk/include", "soc/rknanod/include", "services/library/include", "services/library/index/include",
       "services/library/playlists/include"]
SOURCES = ["services/library/index/%s.c" % n for n in ("collate", "extsort", "names", "librec", "idxfile", "libbuild", "libread", "libwalk",
                                                       "tagslib")]
SOURCES += ["services/library/playlists/m3u.c", "services/library/playlists/playlists.c", "services/library/pager.c",
            "services/library/tags.c", "services/storage/fs.c", "soc/rknanod/src/crc32.c", "tests/host/test_playlists.c"]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class PlaylistsHost(unittest.TestCase):
    def test_playlists(self):
        with tempfile.TemporaryDirectory(prefix="munix-playlists-") as tmp:
            exe = os.path.join(tmp, "test_playlists")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", *["-I" + i for i in INC], *SOURCES, "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
            self.assertEqual((r.returncode, r.stdout), (0, "ok\n"), r.stdout + r.stderr[-2000:])


if __name__ == "__main__":
    unittest.main()
