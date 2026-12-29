# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/appmem (memory a running app gets and gives back) on the host, under ASan + UBSan (tests/host/test_appmem.c)."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
SRCS = ["services/appmem/appmem.c", "services/apps/app_loader.c", "services/apps/sha256.c", "kernel/mem/src/mem.c",
        "kernel/src/sched.c", "kernel/src/ipc.c", "kernel/src/time.c", "kernel/user/src/syscall.c", "tests/host/fake_port.c"]


@unittest.skipUnless(CC, "needs a host C compiler")
class AppMemHost(unittest.TestCase):
    def test_appmem(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "test_appmem")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-DMEM_CHECK=1", "-Iservices/appmem/include", "-Iservices/apps/include",
                            "-Ikernel/mem/include", "-Ikernel/include", "-Ikernel/src", "-Ikernel/user/include", "-Isdk/include",
                            "-Itests/host", "tests/host/test_appmem.c", *SRCS, "-o", exe], cwd=ROOT, check=True)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("PASS ", r.stdout)


if __name__ == "__main__":
    unittest.main()
