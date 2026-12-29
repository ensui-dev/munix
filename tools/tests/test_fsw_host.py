# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/storage/fsw.c on the host (tests/host/test_fsw.c): files and folders made, overwritten and deleted on FAT32
and exFAT volumes, with a power cut at the writes of each step; the result is judged by fsck.fat / fsck.exfat."""
import os
import shutil
import subprocess
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
PLAN = [("f32", 40, ["mkfs.fat", "-F", "32", "-s", "1"], "fsck.fat"),
        ("x4", 24, ["mkfs.exfat", "-c", "4K"], "fsck.exfat"),
        ("x128", 60, ["mkfs.exfat", "-c", "128K"], "fsck.exfat")]
EDGE = [("f32", 40, ["mkfs.fat", "-F", "32", "-s", "1"], "fsck.fat"),
        ("f32c", 300, ["mkfs.fat", "-F", "32", "-s", "8"], "fsck.fat"),
        ("x4", 24, ["mkfs.exfat", "-c", "4K"], "fsck.exfat"),
        ("x256", 200, ["mkfs.exfat", "-c", "256K"], "fsck.exfat")]


@unittest.skipUnless(CC, "no host C compiler")
class FswHost(unittest.TestCase):
    def judge(self, source, volumes, start, *args, **env_):
        have = [v for v in volumes if shutil.which(v[2][0]) and shutil.which(v[3])]
        if not have:
            self.skipTest("no mkfs / fsck for FAT32 or exFAT")
        with tempfile.TemporaryDirectory(dir=os.environ.get("MUNIX_TEST_TMP")) as tmp:
            exe = os.path.join(tmp, "test")
            subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", os.path.join(ROOT, "services/storage/include"), "-o", exe]
                           + [os.path.join(ROOT, s) for s in ("services/storage/fs.c", "services/storage/fsw.c", "services/storage/fswcheck.c", source)],
                           check=True)

            def one(vol):
                name, mib, mkfs, fsck = vol
                img, out = os.path.join(tmp, name + ".img"), os.path.join(tmp, name + ".out")
                with open(out, "wb") as f:
                    f.truncate(mib << 20)
                subprocess.run(mkfs + [out], check=True, capture_output=True)
                with open(out, "rb") as f, open(img, "wb") as g:      # the volume behind `start` empty sectors
                    g.seek(start * 512)
                    shutil.copyfileobj(f, g)
                os.remove(out)
                env = {k: x for k, x in os.environ.items() if k not in ("FSW_SHARED", "FSW_WIN", "FSW_STEPS")} | dict(env_)
                r = subprocess.run([exe, img, str(start), out, *args], capture_output=True, text=True, env=env)
                c = subprocess.run([fsck, "-n", out], capture_output=True, text=True) if r.returncode == 0 else None
                for p in (img, out):
                    if os.path.exists(p):
                        os.remove(p)
                return name, r, c

            with ThreadPoolExecutor(2) as pool:
                for name, r, c in pool.map(one, have):
                    self.assertEqual(r.returncode, 0, name + "\n" + r.stdout[-2000:] + r.stderr[-2000:])
                    self.assertEqual(c.returncode, 0, name + "\n" + c.stdout[-2000:] + c.stderr[-2000:])

    def test_plan_with_cuts(self):
        self.judge("tests/host/test_fsw.c", PLAN, 0, "1", FSW_WIN="8")

    def test_plan_with_cuts_shared(self):
        """the volume shared (the writes as steps of the device's task), one sector at a time for free space"""
        self.judge("tests/host/test_fsw.c", PLAN, 0, "2", FSW_SHARED="1")

    def test_steps_with_cuts(self):
        """created, renamed and deleted in steps"""
        self.judge("tests/host/test_fsw.c", PLAN, 0, "3", FSW_STEPS="1", FSW_WIN="8")
        self.judge("tests/host/test_fsw.c", PLAN, 0, "4", FSW_STEPS="1", FSW_SHARED="1")

    def test_limits(self):
        self.judge("tests/host/test_fsw_edge.c", EDGE, 2048)

    def test_limits_shared(self):
        self.judge("tests/host/test_fsw_edge.c", EDGE, 2048, FSW_SHARED="1", FSW_WIN="8")

    def test_check(self):
        """volumes marked as not cleanly removed: the sound ones are found safe, each kind of damage is not"""
        self.judge("tests/host/test_fswcheck.c", EDGE, 2048)

    def test_check_shared(self):
        self.judge("tests/host/test_fswcheck.c", EDGE, 2048, FSW_SHARED="1")


if __name__ == "__main__":
    unittest.main()
