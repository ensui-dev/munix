# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The library index's builder (services/library/index/libbuild.c) on the host, under ASan + UBSan."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")
SOURCES = ["services/library/index/%s.c" % n for n in ("libbuild", "names", "extsort", "collate", "librec", "idxfile")] + ["services/library/pager.c"]


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibbuildHost(unittest.TestCase):
    def run_it(self, args, flags):
        with tempfile.TemporaryDirectory(prefix="munix-libbuild-") as tmp:
            exe = os.path.join(tmp, "test_libbuild")
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", *flags, "-Iservices/library/include", "-Iservices/library/index/include", "-Iservices/storage/include",
                            "-Isoc/rknanod/include", *SOURCES, "services/storage/fs.c", "soc/rknanod/src/crc32.c",
                            "tests/host/test_libbuild.c", "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe, *args], capture_output=True, text=True, timeout=600)
            print("\n".join(r.stdout.splitlines()[:-1]))
            self.assertEqual((r.returncode, r.stdout[-3:]), (0, "ok\n"), r.stdout + r.stderr[-2000:])

    def test_build(self):
        self.run_it([], ["-DLB_SAVE_EVERY=16u"])

    def test_large(self):
        self.run_it(["large"], [])

    def test_100000(self):                       # (more songs than 16 bits count)
        self.run_it(["large", "more"], ["-DMAXN=101000", "-DDISK=140000"])


if __name__ == "__main__":
    unittest.main()
