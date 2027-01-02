# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Apps from files for apps (services/appsrv/apps) on the host under ASan + UBSan (tests/host/test_appsapp.c): the list over
two volumes, the change-over to an app and back, and everything that ends it early. Skipped without a host C compiler or
mkfs.fat."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import fsimage  # noqa: E402
from test_appfiles_host import CC, app  # noqa: E402
sys.path[:0] = [os.path.join(ROOT, "sdk", "tools")]
import mkapp  # noqa: E402


def module(name, n):
    return mkapp.build_wasm(b"\0asm\1\0\0\0" + fsimage.data(n, n), name, "org.example." + name.lower(), perms=("display",))

def confined(name, bad=False):
    """nops and a branch to itself; bad: with a store through r1 in it"""
    code = b"\x00\xbf" * 7 + b"\xfe\xe7"
    code = (b"\x08\x60" + code[2:] if bad else code) + b"\x00\xbf" * 7 + b"\xfe\xe7"
    return struct.pack(mkapp.HEAD, mkapp.MAPP_MAGIC, mkapp.MAPP_VERSION, mkapp.MAPP_TYPE_CONFINED, mkapp.sdk_abi(), 12 << 8 | 13 << 16, 1, 0,
                       len(code), 0, 0, 1024, 1, 0, ("org.example." + name.lower()).encode(), name.encode(), hashlib.sha256(code).digest(), b"1.2.0-beta") + code


INC = ["kernel/confine/include", "services/appsrv/apps/include", "services/appsrv/include", "services/appsrv/browser/include", "services/apprun/include",
       "services/appfiles/include", "services/apps/include", "services/res/include", "services/browser/include",
       "services/library/include", "services/storage/include", "sdk/include", "kernel/include", "kernel/user/include",
       "soc/rknanod/include"]
SRC = ["tests/host/test_appsapp.c", "services/appsrv/apps/apps_app.c", "services/appsrv/appsrv.c",
       "services/appsrv/browser/browser_app.c", "services/apprun/apprun.c", "services/appfiles/appfiles.c",
       "services/apps/app_loader.c", "services/apps/sha256.c", "services/browser/browser.c", "services/library/pager.c",
       "services/storage/fs.c", "services/apprun/appsafe.c", "kernel/confine/src/confine.c", "kernel/confine/src/appcheck.c"]


@unittest.skipUnless(CC and shutil.which("mkfs.fat"), "needs a host C compiler and mkfs.fat")
class AppsAppHost(unittest.TestCase):
    def test_appsapp(self):
        with tempfile.TemporaryDirectory() as tmp:
            broken = bytearray(app("Broken"))
            broken[2000] ^= 1
            imgs = []
            for n, files in enumerate(([("snake.mapp", app("Snake", code=2000)), ("asks.mapp", app("Asks", perms=0x23)),
                                        ("large.mapp", app("Large", code=130000)), ("broken.mapp", bytes(broken)),
                                        ("zed.mapp", module("Zed", 6000)), ("zfat.mapp", module("Zfat", 20480)),
                                        ("zok.mapp", confined("Zok")), ("zunsafe.mapp", confined("Zunsafe", True))],
                                       [("in.mapp", app("Inside", code=5000))])):
                imgs.append(os.path.join(tmp, f"v{n}.img"))
                f = fsimage.Fat32(imgs[-1], 80000)
                d = f.add_dir(f.add_dir(f.root, ".munix"), "APPS", path="/.munix")
                for name, blob in files:
                    f.add_file(d, name, blob, gap=1, path="/A")
                f.finish()
            vm = os.path.join(tmp, "vm")
            with open(vm, "wb") as fh:           # as large as apps/wasmvm
                fh.write(app("VM", code=10000, data=0, bss=8088, stack=4096))
            exe = os.path.join(tmp, "t")
            # (a non-PIE link: the protocol's words hold 32-bit addresses, as in test_appsrv_host.py)
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g"] + ["-I" + i for i in INC] + SRC + \
                   ["-fno-pie", "-no-pie", "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe] + imgs + [vm], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout, "APPSAPP OK\n")


if __name__ == "__main__":
    unittest.main()
