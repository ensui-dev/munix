# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/appdata on the host under ASan + UBSan, on FAT32 and exFAT volumes (tests/host/test_appdata.c): records kept for apps, a
power cut at the writes of a save, another app file with the same id, damaged files; judged by fsck.fat / fsck.exfat."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
VOLUMES = [("f32", 34, ["mkfs.fat", "-F", "32", "-s", "1"], "fsck.fat"), ("x4", 8, ["mkfs.exfat", "-c", "4K"], "fsck.exfat"),
           ("x256", 16, ["mkfs.exfat", "-c", "256K"], "fsck.exfat")]


@unittest.skipUnless(CC, "needs a host C compiler")
class AppdataHost(unittest.TestCase):
    def test_volumes(self):
        have = [x for x in VOLUMES if shutil.which(x[2][0]) and shutil.which(x[3])]
        if not have:
            self.skipTest("no mkfs / fsck for FAT32 or exFAT")
        with tempfile.TemporaryDirectory(dir=os.environ.get("MUNIX_TEST_TMP")) as tmp:
            exe = os.path.join(tmp, "test")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-Iservices/storage/include", "-Iservices/appdata/include", "-Isoc/rknanod/include",
                            "services/appdata/appdata.c", "services/storage/fs.c", "services/storage/fsw.c", "soc/rknanod/src/crc32.c",
                            "tests/host/test_appdata.c", "-o", exe], cwd=ROOT, check=True)
            runs = []
            for name, mib, mkfs, fsck in have:
                img, out = os.path.join(tmp, name + ".img"), os.path.join(tmp, name + ".out")
                with open(out, "wb") as f:
                    f.truncate(mib << 20)
                subprocess.run(mkfs + [out], check=True, capture_output=True)
                with open(out, "rb") as f, open(img, "wb") as g:
                    g.seek(64 * 512)
                    shutil.copyfileobj(f, g)
                runs.append((name, fsck, out, subprocess.Popen([exe, img, "64", out, "3"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)))
            for name, fsck, out, p in runs:
                with self.subTest(name):
                    said = p.communicate(timeout=600)[0]
                    self.assertEqual(p.returncode, 0, said[-3000:])
                    c = subprocess.run([fsck, "-n", out], capture_output=True, text=True)
                    self.assertEqual(c.returncode, 0, c.stdout + c.stderr)


if __name__ == "__main__":
    unittest.main()
