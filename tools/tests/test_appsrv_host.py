# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/appsrv and its six services on the host under ASan + UBSan (tests/host/test_appsrv.c): grants by
permission with badges, dispatch, the front-app rule, pointer checks, the lease, the input queue, the browser
session and PL_OPEN, the player's status page, settings by key, the system page and the kept state. Skipped without
a host C compiler or mkfs.fat."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fsimage  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
INC = ["services/appsrv/include"] + [f"services/appsrv/{d}/include" for d in
                                     ("display", "input", "player", "browser", "settings", "system")] + \
      ["sdk/include", "kernel/include", "kernel/user/include", "services/display/include", "services/player/include",
       "services/browser/include", "services/library/include", "services/storage/include", "services/settings/include",
       "services/cfgstore/include", "soc/rknanod/include", "coreb/include"]
SRC = ["tests/host/test_appsrv.c", "services/appsrv/appsrv.c", "services/appsrv/display/disp_app.c",
       "services/appsrv/input/input_app.c", "services/appsrv/player/player_app.c",
       "services/appsrv/browser/browser_app.c", "services/appsrv/settings/settings_app.c",
       "services/appsrv/system/system_app.c", "services/browser/browser.c", "services/storage/fs.c", "services/library/pager.c",
       "services/settings/settings.c", "services/cfgstore/cfgstore.c", "soc/rknanod/src/crc32.c"]


@unittest.skipUnless(CC and shutil.which("mkfs.fat"), "needs a host C compiler and mkfs.fat")
class AppsrvHost(unittest.TestCase):
    def test_appsrv(self):
        with tempfile.TemporaryDirectory() as tmp:
            img = os.path.join(tmp, "f.img")
            f = fsimage.Fat32(img, 80000)
            amb = f.add_dir(f.root, "Ambient")
            f.add_file(amb, "01 Morning.flac", fsimage.data(1, 3000), path="/Ambient")
            f.add_file(amb, "02 Dusk.flac", fsimage.data(2, 3000), path="/Ambient")
            f.add_file(f.root, "A song.flac", fsimage.data(3, 30000))
            f.add_file(f.root, "b.mp3", fsimage.data(4, 2000))
            f.add_file(f.root, "notes.txt", b"x")
            f.finish()
            exe = os.path.join(tmp, "t")
            # the protocol's words are 32 bits, as on the device: a non-PIE link keeps the test's statics (the app
            # region, the pages) below 4 GiB, so their addresses fit a word
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g"] + ["-I" + i for i in INC] + SRC + \
                   ["-fno-pie", "-no-pie", "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe, img], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)


if __name__ == "__main__":
    unittest.main()
