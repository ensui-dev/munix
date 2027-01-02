# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""services/res on the host under ASan + UBSan: images built by tools/mkimage.py with a resource store, placed into a
disk file at a slot's sector offset (as FW1 / FW2 on the internal flash), read back through the store; images
without a store, a damaged store and names that are not there are refused."""
import datetime
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import mkimage as mk  # noqa: E402

HOSTCC = shutil.which("cc") or shutil.which("gcc")


def image(resources):
    data = struct.pack("<II", 0x03004000, mk.STAGE3_BASE | 1) + bytes(0xE0)
    st = mk.make_stage3(mk.STAGE3_BASE, bytes(0x400), mk.VECTORS, data, mk.VECTORS + len(data), 0x100)
    return mk.build_image(st, date=datetime.date(2026, 12, 24), resources=resources)


@unittest.skipUnless(HOSTCC, "needs a host C compiler")
class ResHost(unittest.TestCase):
    RES = [("ui.mapp", os.urandom(25220)), ("one", b"\x01"), ("sector", bytes(range(256)) * 2),
           *[(f"m{i}", bytes([i]) * (100 * i + 3)) for i in range(20)]]     # a table longer than one sector

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="munix-res-")
        cls.exe = os.path.join(cls.tmp, "test_res")
        subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-Iservices/res/include", "-Isoc/rknanod/include", "services/res/res.c", "services/res/piece.c",
                        "soc/rknanod/src/crc32.c", "tests/host/test_res.c", "-o", cls.exe], cwd=ROOT, check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def disk(self, img, slot=0x2000, name="d.bin"):
        p = os.path.join(self.tmp, name)
        with open(p, "wb") as f:
            f.write(bytes(slot * 512) + img)
        return p

    def run_(self, disk, slot, *names):
        r = subprocess.run([self.exe, disk, str(slot), *names], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return [ln.split() for ln in r.stdout.splitlines()]

    def test_piece(self):
        def piece(n=2, magic=0x4345504D, size=None, more=600):
            b = struct.pack("<5I", magic, 0, n, 33, 101) + bytes(more)
            return b[:4] + struct.pack("<I", len(b) if size is None else size) + b[8:]
        d = self.disk(image([("good", piece()), ("magic", piece(magic=1)), ("size", piece(size=8)), ("tiny", b"MPEC"),
                             ("big", piece(more=8000))]), name="p.bin")
        out = self.run_(d, 0x2000, "piece:2:good", "piece:3:good", "piece:1:good", "piece:2:magic", "piece:2:size", "piece:2:tiny",
                        "piece:2:big", "piece:2:gone")
        self.assertEqual(out[1:-1], [["good", "620", "33", "101"], ["good", "none"], ["good", "none"], ["magic", "none"],
                                     ["size", "none"], ["tiny", "none"], ["big", "none"], ["gone", "none"]])
        with open(d, "r+b") as f:                # one bit of it changed
            at = f.read().index(piece()[:20])
            f.seek(at + 300)
            f.write(b"\1")
        self.assertEqual(self.run_(d, 0x2000, "piece:2:good")[1], ["good", "none"])

    def test_read_back(self):
        d = self.disk(image(self.RES))
        names = [n for n, _ in self.RES]
        out = self.run_(d, 0x2000, *names)
        self.assertEqual(out[0], ["open", "0", str(len(self.RES))])
        for (name, data), line in zip(self.RES, out[1:]):
            # res_verify: 0 on the bytes as read, RES_ECRC (-6) with one bit changed (an empty blob has no bit)
            self.assertEqual(line, [name, str(len(data)), f"{zlib.crc32(data) & 0xFFFFFFFF:08x}", "-5", "0",
                                    "-6" if data else "0"], name)
        # one header sector, one table head sector, the table again (two sectors), each blob in one read
        reads, sectors = int(out[-1][1]), int(out[-1][3])
        self.assertLessEqual(reads, 2 + len(self.RES) * 3)
        self.assertEqual(sectors - (reads - len(self.RES)),
                         sum((len(d) + 511) // 512 for _, d in self.RES))

    def test_slot_offsets(self):
        img = image(self.RES[:2])
        self.assertEqual(self.run_(self.disk(img, 0x11000, "fw2.bin"), 0x11000, "one")[1][:2], ["one", "1"])
        self.assertEqual(self.run_(self.disk(img, 0x11000, "fw2.bin"), 0x2000, "one")[0][:2], ["open", "-2"])

    def test_refusals(self):
        self.assertEqual(self.run_(self.disk(image([]), name="none.bin"), 0x2000, "x")[0][:2], ["open", "-2"])
        d = self.disk(image(self.RES[:2]), name="ok.bin")
        self.assertEqual(self.run_(d, 0x2000, "nope", "on", "one.")[1:4],
                         [["nope", "-4"], ["on", "-4"], ["one.", "-4"]])
        bad = bytearray(image(self.RES[:2]))
        off = struct.unpack_from("<I", bad, mk.group_offset("unk") + 12)[0]
        bad[off] ^= 0xFF                                           # the store's magic
        self.assertEqual(self.run_(self.disk(bytes(bad), name="bad.bin"), 0x2000, "one")[0][:2], ["open", "-3"])
        bad = bytearray(image(self.RES[:2]))
        struct.pack_into("<I", bad, off + 32 + 16, 0x7FFFFE00)     # an entry far outside the store
        self.assertEqual(self.run_(self.disk(bytes(bad), name="bad2.bin"), 0x2000, "ui.mapp")[1], ["ui.mapp", "-3"])


if __name__ == "__main__":
    unittest.main()
