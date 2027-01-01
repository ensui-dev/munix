# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The memory a module borrows from the system and gives back (apps/wasmvm/vm.c) on the host, under ASan + UBSan where they
link (tests/host/test_vmmem.c). Skipped without a host C compiler."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "needs a host C compiler")
class VmMemHost(unittest.TestCase):
    def test_vmmem(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "t")
            # (a non-PIE link: the module's addresses are 32 bits)
            base = [CC, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-pointer-to-int-cast", "-Wno-int-to-pointer-cast", "-O1",
                    "-g", "-Iapps/wasmvm", "-Isdk/include", "tests/host/test_vmmem.c", "apps/wasmvm/wasm.c",
                    "-fno-pie", "-no-pie", "-o", exe]
            r = subprocess.run(base[:1] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[1:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout, "VMMEM OK\n")


if __name__ == "__main__":
    unittest.main()
