# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Builds the kernel core with the host C compiler against the fake port
(tests/host) and runs its unit tests, with AddressSanitizer and UBSan when the
compiler supports them; also the core A <-> core B rings and the core-B module
placer."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRCS = ["kernel/src/sched.c", "kernel/src/ipc.c", "kernel/src/time.c", "kernel/user/src/syscall.c",
        "kernel/guard/src/guard.c",
        "tests/host/fake_port.c", "tests/host/test_kernel.c"]
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


@unittest.skipUnless(CC, "no host C compiler")
class KernelHost(unittest.TestCase):
    def build(self, out, sanitize):
        assert CC
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                 "-Ikernel/include", "-Ikernel/src", "-Ikernel/user/include", "-Ikernel/guard/include", "-Isdk/include", "-Itests/host"]
        if sanitize:
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        return subprocess.run([CC, *flags, *SRCS, "-o", out], cwd=ROOT,
                              capture_output=True, text=True)

    def test_kernel_core(self):
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, "test_kernel")
            r = self.build(exe, sanitize=True)
            if r.returncode != 0:                   # no sanitizer runtime: plain build
                r = self.build(exe, sanitize=False)
            self.assertEqual(r.returncode, 0, r.stderr)
            run = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn(" 0 failures", run.stdout)

    def test_coreb_ring(self):
        """The core A <-> core B rings (coreb_proto.h), incl. a two-thread run."""
        assert CC
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, "test_coreb_ring")
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-g", "-pthread",
                    "-Icoreb/include", "tests/host/test_coreb_ring.c", "-o", exe]
            # no TSan: it cannot model the fences around volatile indices. This
            # checks the ring logic under real concurrency, not the Arm memory model.
            r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            run = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn(" 0 failures", run.stdout)

    def test_coreb_mod(self):
        """The core-B module placer (soc/rknanod/coreb/coreb_mod.c), core B's memory mapped at its own addresses."""
        assert CC
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, "test_coreb_mod")
            def build(sanitize):
                flags = ["-std=c11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                         "-Itests/host/coreb_mod_shim", "-Isoc/rknanod/coreb/include", "-Isoc/rknanod/include",
                         "-Icoreb/include"]
                if sanitize:
                    flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
                return subprocess.run([CC, *flags, "soc/rknanod/coreb/coreb_mod.c", "soc/rknanod/src/crc32.c", "tests/host/test_coreb_mod.c",
                                       "-o", exe], cwd=ROOT, capture_output=True, text=True)
            r = build(True)
            if r.returncode != 0:                   # no sanitizer runtime: plain build
                r = build(False)
            self.assertEqual(r.returncode, 0, r.stderr)
            run = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, timeout=60)
            if run.stdout.startswith("SKIP"):
                self.skipTest(run.stdout.strip())
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn(" 0 failures", run.stdout)


if __name__ == "__main__":
    unittest.main()
