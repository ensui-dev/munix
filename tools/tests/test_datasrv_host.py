# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/appsrv/data on the host under ASan + UBSan (tests/host/test_datasrv.c): what apps keep, written at once, held while music
plays, or refused. Skipped without a host C compiler or low addresses for the program."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
INC = ["services/appsrv/data/include", "services/appsrv/include", "services/appdata/include", "services/lend/include", "services/res/include",
       "services/storage/include", "sdk/include", "kernel/include", "kernel/user/include", "soc/rknanod/include"]
SRC = ["tests/host/test_datasrv.c", "services/appsrv/data/data_app.c", "services/storage/fs.c", "services/storage/fsw.c",
       "services/storage/pace.c", "soc/rknanod/src/crc32.c"]


@unittest.skipUnless(CC, "needs a host C compiler")
class DatasrvHost(unittest.TestCase):
    def test_datasrv(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test")
            subprocess.run([CC, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-pointer-to-int-cast", "-Wno-int-to-pointer-cast", "-O1", "-g",
                            "-fno-pie", "-no-pie", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            *("-I" + i for i in INC), *SRC, "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            if r.returncode == 77:
                self.skipTest(r.stdout.strip())
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr[-3000:])


if __name__ == "__main__":
    unittest.main()
