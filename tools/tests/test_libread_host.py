# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The library's lists (services/library/index/libread.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")
SOURCES = ["services/library/index/%s.c" % n for n in ("libbuild", "libread", "names", "extsort", "collate", "librec", "idxfile")]
SOURCES += ["services/library/pager.c"]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibreadHost(unittest.TestCase):
    def run_it(self, args, flags):
        with tempfile.TemporaryDirectory(prefix="munix-libread-") as tmp:
            exe = os.path.join(tmp, "test_libread")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", *flags, "-Iservices/library/include", "-Iservices/library/index/include", "-Iservices/storage/include",
                            "-Isoc/rknanod/include", "-Isdk/include", *SOURCES, "services/storage/fs.c", "soc/rknanod/src/crc32.c",
                            "tests/host/test_libread.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe, *args], capture_output=True, text=True, timeout=600)
            print("\n".join(r.stdout.splitlines()[:-1]))
            self.assertEqual((r.returncode, r.stdout[-3:]), (0, "ok\n"), r.stdout + r.stderr[-2000:])

    def test_lists(self):
        self.run_it([], [])

    def test_large(self):
        self.run_it(["large"], [])


if __name__ == "__main__":
    unittest.main()
