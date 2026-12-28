# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The favourites' service (services/appsrv/favs; feature F-001) on the host under ASan + UBSan
(tests/host/test_favsapp.c). Skipped without a host C compiler or mkfs.fat."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import fsimage  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
INC = ["services/appsrv/include", "services/appsrv/browser/include", "services/appsrv/favs/include", "sdk/include",
       "kernel/include", "kernel/user/include", "services/browser/include", "services/library/include", "services/favs/include",
       "services/storage/include", "soc/rknanod/include"]
SRC = ["tests/host/test_favsapp.c", "services/appsrv/favs/favs_app.c", "services/appsrv/browser/browser_app.c",
       "services/browser/browser.c", "services/library/pager.c", "services/favs/favs.c", "services/storage/fs.c",
       "soc/rknanod/src/crc32.c"]


@unittest.skipUnless(CC and shutil.which("mkfs.fat"), "needs a host C compiler and mkfs.fat")
class FavsAppHost(unittest.TestCase):
    def test_favsapp(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "card.img")
            f = fsimage.Fat32(img, 80000)
            d = f.add_dir(f.root, "Album")
            f.add_dir(d, "Scans", path="/Album")
            for i in range(100):
                blob = fsimage.data(i, 600 + i)    # (short names: the test's directories hold 128 records)
                cs = f.alloc(2)
                f.put(cs, blob)
                f.dirs[d].append(fsimage._short_entry(b"%02d      WAV" % i, 0x20, cs[0], len(blob)))
            f.add_file(f.root, "b.flac", fsimage.data(1, 2000))
            f.finish()
            exe = os.path.join(tmp, "t")
            # (a non-PIE link: the protocol's words hold 32-bit addresses, as in test_appsrv_host.py)
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g"] + ["-I" + i for i in INC] + SRC + \
                   ["-fno-pie", "-no-pie", "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe, img], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)


if __name__ == "__main__":
    unittest.main()
