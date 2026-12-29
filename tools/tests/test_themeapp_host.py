# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The theme files' service (services/appsrv/theme; UI backlog S-1) on the host under ASan + UBSan
(tests/host/test_themeapp.c): files made by tools/themefile.py on two FAT32 volumes, among damaged and foreign ones.
Skipped without a host C compiler or mkfs.fat."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__)), os.path.join(ROOT, "tools")]
import fsimage  # noqa: E402
import test_ui_themefile_host as themes  # noqa: E402
import themefile  # noqa: E402

CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
INC = ["services/appsrv/include", "services/appsrv/browser/include", "services/appsrv/theme/include", "sdk/include",
       "kernel/include", "kernel/user/include", "services/browser/include", "services/library/include",
       "services/storage/include", "services/cfgstore/include", "ui/core/include", "soc/rknanod/include"]
SRC = ["tests/host/test_themeapp.c", "services/appsrv/theme/theme_app.c", "services/appsrv/browser/browser_app.c",
       "services/browser/browser.c", "services/library/pager.c", "services/storage/fs.c", "ui/core/themefile.c",
       "soc/rknanod/src/crc32.c"]


@unittest.skipUnless(CC and shutil.which("mkfs.fat"), "needs a host C compiler and mkfs.fat")
class ThemeAppHost(unittest.TestCase):
    def test_themeapp(self):
        with tempfile.TemporaryDirectory() as tmp:
            def theme(name, marks=True, columns=1):
                s = themes.source(tmp, name=name)
                return themefile.pack(s if marks else {"theme": s["theme"]}, columns, tmp)
            amber, amber2, beta = theme("Amber"), theme("Amber", False), theme("Beta")
            card = [("beta.mthm", beta, 1), ("b2.MTHM", theme("alpha", False), 0), ("dup.mthm", amber2, 0),
                    ("rows.mthm", theme("Rows", False, 0), 0), ("cut.mthm", beta[:-1], 0),
                    ("magic.mthm", b"X" + amber2[1:], 0), ("short.mthm", amber2[:100], 0), ("empty.mthm", b"", 0),
                    ("version.mthm", amber2[:4] + b"\2" + amber2[5:], 0), ("large.mthm", amber2 + bytes(8192), 0),
                    ("app.mthm", amber2[:44] + struct.pack("<I", 4096) + amber2[48:], 0),
                    ("name.mthm", amber2[:8] + b"\n" + amber2[9:], 0), ("._beta.mthm", beta, 0),
                    ("Other.txt", theme("Text", False), 0)]
            inner = [("z.mthm", theme("Zinc"), 2), ("a.mthm", amber, 0)]
            imgs = []
            for n, (files, song) in enumerate(((card, True), (inner, False))):
                imgs.append(os.path.join(tmp, f"v{n}.img"))
                f = fsimage.Fat32(imgs[-1], 80000)
                mx = f.add_dir(f.root, ".Munix" if n else ".munix")
                th = f.add_dir(mx, "THEMES" if n else "Themes", path="/.munix")
                for name, blob, gap in files:
                    f.add_file(th, name, blob, gap=gap, path="/T")
                if song:                          # (a person's own folder with a name like ours is one like any other)
                    f.add_file(f.add_dir(f.root, "MUNIX"), "b.flac", fsimage.data(2, 100), path="/MUNIX")
                    f.add_file(f.root, "a.flac", fsimage.data(1, 2000))
                f.finish()
            exp = os.path.join(tmp, "expected")
            with open(exp, "w") as fh:
                for name, vol, blob in (("alpha", 0, card[1][1]), ("Amber", 1, amber), ("Beta", 0, beta),
                                        ("Zinc", 1, inner[0][1])):
                    p = os.path.join(tmp, name + ".want")
                    with open(p, "wb") as g:
                        g.write(blob)
                    fh.write(f"{name} {vol} {len(blob)} {struct.unpack_from('<I', blob, 44)[0]} {p}\n")
            self.assertGreater(len(beta), 1024)   # several sectors, in pieces on the card
            exe = os.path.join(tmp, "t")
            # (a non-PIE link: the protocol's words hold 32-bit addresses, as in test_appsrv_host.py)
            base = [CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g"] + ["-I" + i for i in INC] + SRC + \
                   ["-fno-pie", "-no-pie", "-o", exe]
            r = subprocess.run(base[:7] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] + base[7:],
                               cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                r = subprocess.run(base, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe, imgs[0], imgs[1], exp], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue(r.stderr.startswith("ok "), r.stderr)


if __name__ == "__main__":
    unittest.main()
