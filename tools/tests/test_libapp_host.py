# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The library's service (services/appsrv/library) on the host: from a card's folders to the answers apps get, with a
computer connecting, the card pulled out and music playing in between (tests/host/test_libapp.c)."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.dirname(__file__))
import test_libfile_host as files  # noqa: E402
import test_libwalk_host as walk  # noqa: E402

HOSTCC = shutil.which("cc") or shutil.which("gcc")
INC = ["services/appsrv/include", "services/appsrv/library/include", "services/library/include", "services/library/index/include", "services/storage/include",
       "sdk/include", "kernel/include", "kernel/user/include", "soc/rknanod/include"]
SOURCES = ["services/appsrv/library/library_app.c", *walk.SOURCES, "services/library/index/libfile.c", "services/storage/fs.c",
           "services/storage/fsw.c", "services/storage/fswcheck.c", "soc/rknanod/src/crc32.c", "tests/host/test_libapp.c"]


FAVS = ["services/appsrv/library_favs/library_favs.c", "services/appsrv/favs/favs_app.c", "services/favs/favs.c",
        *["-I" + i for i in ("services/appsrv/library_favs/include", "services/appsrv/favs/include", "services/appsrv/browser/include",
                             "services/favs/include", "services/browser/include")]]

LISTS = ["services/library/playlists/playlists.c", "services/library/playlists/m3u.c", "-Iservices/library/playlists/include",
         "services/library/search/search.c", "-Iservices/library/search/include"]


def count(files_):
    return sum(1 for p, what in files_ if what is not None and not p.startswith(walk.HIDDEN))


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class LibappHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(prefix="munix-libapp-")
        cls.exe, cls.small, cls.img, cls.home = (os.path.join(cls.dir.name, n) for n in ("t", "s", "img", "home"))
        cls.favs, cls.lists = (os.path.join(cls.dir.name, n) for n in "fl")
        # (a non-PIE link: the protocol's words hold 32-bit addresses)
        for exe, more in ((cls.exe, []), (cls.small, ["-DLIBAPP_SONGS(n)=((n)/1024u)", "-DLIBAPP_SIZE(s)=(((s)+1u)/2u*2048u)"]),
                          (cls.favs, ["-DWITH_FAVS", *FAVS]), (cls.lists, ["-DWITH_LISTS", *LISTS])):
            subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-fno-pie", "-no-pie", "-DLIBAPP_WORK=18432u", *more,
                            *["-I" + i for i in INC], *SOURCES, "-o", exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_it(self, kind, songs, exe=None, *more):
        r = subprocess.run([exe or self.exe, kind, self.img, str(songs), self.home, *more], capture_output=True, text=True, timeout=600)
        self.assertEqual((r.returncode, r.stdout[-3:]), (0, "ok\n"), r.stdout[-600:] + r.stderr[-2500:])
        print("\n".join(r.stdout.splitlines()[:-1]))

    def test_fat32(self):                        # (the player's internal volume is FAT32)
        walk.make_fat32(self.img)
        files.fat32(self.home, "")
        self.run_it("good", count(walk.FEW))

    def test_exfat(self):
        walk.make_exfat(self.img)
        files.fat32(self.home, "")
        self.run_it("good", count(walk.ALL))

    def test_card(self):                         # the index on the card
        for make, songs in ((walk.make_fat32, count(walk.FEW)), (walk.make_exfat, count(walk.ALL))):
            make(self.img)
            files.fat32(self.home, "")
            self.run_it("card", songs)

    def test_favourites(self):
        walk.make_fat32(self.img)
        files.fat32(self.home, "")
        self.run_it("good", count(walk.FEW), self.favs)

    def test_playlists(self):
        crowd = [p for p, _ in walk.crowd()]
        end = [("/Lists/Back.M3U", ("C:\\Old\\%s\r\nC:\\Old\\%s\r\n/Music/slow.flac\r\n" % (crowd[5][1:].replace("/", "\\"), crowd[1][1:].replace("/", "\\"))).encode()),
               ("/Twice.m3u8", ("top.flac\ntop.flac\n%s\ntop.flac\n" % crowd[2][1:]).encode())]
        mix = ["#EXTM3U\n#EXTINF:200,Late\n../Music/late.Mp3\n..%s\n../top.flac\nnot here.flac\n../Music/MUNIX/in.flac\n../Music/other.M4a\n" % crowd[3],
               "..%s\n../Music/MUNIX/in.flac\n../top.flac\n../Music/late.Mp3\n" % crowd[7]]
        for make, name in ((walk.make_fat32, "FEW"), (walk.make_exfat, "ALL")):
            old, img2 = getattr(walk, name), self.img + "2"
            try:
                for path, text in ((self.img, mix[0]), (img2, mix[1])):
                    setattr(walk, name, old[:6] + [("/Lists/", None), ("/Lists/Mix.m3u8", text.encode()), *end] + old[6:])
                    make(path)
            finally:
                setattr(walk, name, old)
            at = 67 if name == "FEW" else 100    # the same card, changed: its serial number stays
            with open(self.img, "rb") as f, open(img2, "r+b") as g:
                f.seek(at)
                g.seek(at)
                g.write(f.read(4))
            files.fat32(self.home, "")
            self.run_it("good", count(old), self.lists, img2)

    def test_grown(self):
        walk.make_exfat(self.img)
        files.fat32(self.home, "", 170000)
        self.run_it("grow", count(walk.ALL), self.small)
        files.fat32(self.home, "", 72000)
        self.run_it("tight", count(walk.ALL), self.small)

    def test_refused(self):
        walk.make_exfat(self.img)
        files.exfat(self.home, "", sectors=16000)
        self.run_it("room", 0)
        files.exfat(self.home, "", dirty=True, broken=True)
        self.run_it("eject", 0)

    def test_not_ejected(self):                  # only the mark is left: written to all the same
        walk.make_exfat(self.img)
        files.exfat(self.home, "", dirty=True)
        self.run_it("good", count(walk.ALL))


if __name__ == "__main__":
    unittest.main()
