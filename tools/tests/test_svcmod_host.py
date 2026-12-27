# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Services loaded on demand (D-041, services/svcmod): start, stop, force, fault and every refusal, on the host (ASan +
UBSan) over a real resource store; and mkapp's service containers (type 3)."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path[:0] = [HERE, os.path.join(ROOT, "sdk", "tools")]
import mkapp  # noqa: E402
from test_res_host import image  # noqa: E402

ARM = "arm-none-eabi-gcc"
HOSTCC = shutil.which("cc") or shutil.which("gcc")
SLOT = 0x2000


@unittest.skipUnless(shutil.which(ARM) and HOSTCC, "needs arm-none-eabi-gcc and a host C compiler")
class SvcmodHost(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="munix-svc-")
        self.addCleanup(shutil.rmtree, self.tmp, True)
        elf = os.path.join(self.tmp, "demo.elf")
        subprocess.run([ARM, "-mcpu=cortex-m3", "-mthumb", "-Os", "-std=c11", "-ffreestanding", "-nostdlib",
                        "-DMUNIX_APP",
                        "-I" + os.path.join(ROOT, "sdk/include"), "-Wl,--emit-relocs", "-Wl,--no-warn-rwx-segments",
                        "-T", os.path.join(ROOT, "sdk/app.ld"), *(os.path.join(ROOT, f) for f in
                        ("apps/svcdemo/svcdemo.c", "sdk/src/crt0.c", "sdk/src/libc.c")), "-o", elf], check=True)
        with open(elf, "rb") as f:
            self.elf = f.read()

    def test_life_and_refusals(self):
        svc = mkapp.build(self.elf, "Demo", "org.munix.svcdemo", stack=1024, service=True)
        app = mkapp.build(self.elf, "Demo", "org.munix.svcdemo", stack=1024)
        self.assertEqual((svc[6], app[6]), (3, 1))
        disk = bytearray(SLOT * 512) + bytearray(image([("demo.svc", svc), ("app.mapp", app), ("bad.svc", svc[:-4]),
                                                        ("crc.svc", svc + bytes(4))])) + bytearray(4096)
        at = disk.rindex(b"Demo")                                   # in the last blob, after its CRC was taken
        disk[at] ^= 0x20
        path = os.path.join(self.tmp, "disk")
        with open(path, "wb") as f:
            f.write(disk)
        exe = os.path.join(self.tmp, "t")
        subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", *("-I" + os.path.join(ROOT, d) for d in
                        ("services/svcmod/include", "services/apps/include", "services/res/include", "kernel/include",
                         "kernel/user/include", "sdk/include", "soc/rknanod/include")),
                        *(os.path.join(ROOT, f) for f in ("services/svcmod/svcmod.c", "services/apps/app_loader.c",
                          "services/apps/sha256.c", "services/res/res.c", "soc/rknanod/src/crc32.c",
                          "tests/host/test_svcmod.c")), "-o", exe], check=True)
        r = subprocess.run([exe, path, str(SLOT)], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("PASS", r.stdout)

    def test_mkapp_refuses(self):
        for kw in ({"perms": ["display"]}, {"fullscreen": True}):
            with self.assertRaises(mkapp.AppError):
                mkapp.build(self.elf, "Demo", "org.munix.svcdemo", service=True, **kw)


if __name__ == "__main__":
    unittest.main()
