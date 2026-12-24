# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Unit tests for tools/mkimage.py: CRC, layout and verification."""
import datetime
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import mkimage as mk  # noqa: E402

DATE = datetime.date(2026, 11, 23)


def sample(code=None, data=None, data_pa=mk.VECTORS, code_pa=mk.STAGE3_BASE, bss_pa=None, bss_sz=0x100,
           resources=None):
    if data is None:
        data = struct.pack("<II", 0x03004000, mk.STAGE3_BASE | 1) + bytes(0xE0)
    if code is None:
        code = bytes(0x200)
    if bss_pa is None:
        bss_pa = data_pa + len(data)
    st = mk.make_stage3(code_pa, code, data_pa, data, bss_pa, bss_sz)
    return mk.build_image(st, date=DATE, resources=resources)


class Crc(unittest.TestCase):
    def test_table_matches_bitwise(self):
        for data in (b"", b"\x00", b"123456789", bytes(range(256)) * 3):
            self.assertEqual(mk.rkcrc32(data), mk.rkcrc32_bitwise(data))

    def test_residue_property(self):
        # MSB-first, no reflection, init 0, no xorout: appending the CRC big-endian gives 0
        data = b"MUNIX RKnanoFW test vector"
        c = mk.rkcrc32(data)
        self.assertEqual(mk.rkcrc32(data + c.to_bytes(4, "big")), 0)

    def test_known_value(self):
        # message polynomial 1 -> x^32 mod G = the polynomial itself
        self.assertEqual(mk.rkcrc32(b"\x00\x00\x00\x01"), 0x04C10DB7)


class Layout(unittest.TestCase):
    def test_header_offsets(self):
        img = sample()
        self.assertEqual(img[0x1F8:0x200], b"RKnanoFW")
        size = struct.unpack_from("<I", img, 0x1F4)[0]
        self.assertEqual(size % 0x2000, 0)
        self.assertEqual(img[size:size + 0x200], img[:0x200])
        self.assertEqual(len(img), ((size + 0x104000) & ~0xFFFFF) + 4)
        off, ln = struct.unpack_from("<II", img, 0x6C)
        self.assertEqual(off, 0x200)
        base, count = struct.unpack_from("<II", img, off)
        self.assertEqual((base, count), (0x03050000, 3))
        self.assertEqual(struct.unpack_from("<HBB", img, 0), (0x2026, 0x23, 0x11))

    def test_va_is_base_plus_file_offset(self):
        img = sample(code=b"\xAA" * 16)
        cva = struct.unpack_from("<I", img, 0x200 + 8)[0]
        self.assertEqual(img[0x200 + cva - 0x03050000: 0x200 + cva - 0x03050000 + 16], b"\xAA" * 16)

    def test_verify_ok(self):
        errs, _ = mk.verify(sample())
        self.assertEqual(errs, [])


class ResourceStore(unittest.TestCase):
    RES = [("ui.mapp", bytes(range(256)) * 7 + b"tail"), ("empty", b""), ("x", b"\x5a")]

    def store(self, img):
        n, off0, ln0, off, ln = struct.unpack_from("<IIIII", img, mk.group_offset("unk"))
        return n, (off0, ln0), off, ln

    def test_layout(self):
        img = sample(resources=self.RES)
        n, first, off, ln = self.store(img)
        self.assertEqual((n, first), (2, (0, 0)))                # entry 0 as in stock images
        s_off, s_len = struct.unpack_from("<II", img, 0x6C)
        self.assertEqual(off % 512, 0)
        self.assertGreaterEqual(off, s_off + s_len)
        size = struct.unpack_from("<I", img, 0x1F4)[0]
        self.assertLessEqual(off + ln, size)                       # inside the slot's copied part, before the copy
        magic, ver, cnt, tot = struct.unpack_from("<IHHI", img, off)
        self.assertEqual((magic, ver, cnt, tot), (0x5345524D, 1, 3, ln))
        for k, (name, data) in enumerate(self.RES):
            nm, o, sz, crc = struct.unpack_from("<16sIII", img, off + 32 + 32 * k)
            self.assertEqual(nm.rstrip(b"\0").decode(), name)
            self.assertEqual(o % 512, 0)
            self.assertEqual(img[off + o:off + o + sz], data)
            self.assertEqual(crc, mk.crc32_ieee(data))
        errs, info = mk.verify(img)
        self.assertEqual(errs, [])
        self.assertTrue(any("resource ui.mapp" in i for i in info))

    def test_without_resources_unchanged(self):
        self.assertEqual(sample(), sample(resources=[]))           # images without a store stay byte-identical

    def test_corrupt_blob_found(self):
        img = bytearray(sample(resources=self.RES))
        _, _, off, _ = self.store(img)
        o = struct.unpack_from("<I", img, off + 32 + 16)[0]
        img[off + o + 3] ^= 1
        size = struct.unpack_from("<I", img, 0x1F4)[0]
        img[-4:] = struct.pack("<I", mk.rkcrc32(bytes(img[:-4])))
        self.assertTrue(any("CRC mismatch" in e for e in mk.verify(bytes(img))[0]))
        self.assertEqual(size % 0x2000, 0)

    def test_bad_names(self):
        for bad in ([("a" * 16, b"")], [("a b", b"")], [("x", b""), ("x", b"1")]):
            with self.assertRaises(ValueError):
                sample(resources=bad)


class VerifyRejects(unittest.TestCase):
    def errs(self, img, **kw):
        return mk.verify(img, **kw)[0]

    def test_bad_magic(self):
        img = bytearray(sample())
        img[0x1F8] ^= 1
        self.assertTrue(any("magic" in e for e in self.errs(bytes(img))))

    def test_header_copy_mismatch(self):
        img = bytearray(sample())
        size = struct.unpack_from("<I", img, 0x1F4)[0]
        img[size + 0x20] ^= 0xFF
        img[-4:] = struct.pack("<I", mk.rkcrc32(img[:-4]))
        self.assertTrue(any("header copy" in e for e in self.errs(bytes(img))))

    def test_crc_mismatch(self):
        img = bytearray(sample())
        img[-1] ^= 1
        self.assertTrue(any("RKCRC32" in e for e in self.errs(bytes(img))))

    def test_bss_in_loader_code_area(self):
        img = sample(bss_pa=0x03049000, bss_sz=0x2000)
        self.assertTrue(any("LOADER_CODE" in e for e in self.errs(img)))

    def test_code_in_loader_data_area(self):
        img = sample(code=bytes(0x39000))   # 0x03050000 + 0x39000 > 0x03088000
        self.assertTrue(any("LOADER_DATA" in e for e in self.errs(img)))

    def test_vector_table_elsewhere(self):
        img = sample(data_pa=0x03005000)
        self.assertTrue(any("vector table" in e for e in self.errs(img)))

    def test_even_reset_vector(self):
        data = struct.pack("<II", 0x03004000, mk.STAGE3_BASE) + bytes(0xE0)
        self.assertTrue(any("Thumb" in e for e in self.errs(sample(data=data))))

    def test_reset_outside_code(self):
        data = struct.pack("<II", 0x03004000, 0x03060001) + bytes(0xE0)
        self.assertTrue(any("not inside section 0 code" in e for e in self.errs(sample(data=data))))

    def test_forbid_storage_literal(self):
        code = bytes(8) + struct.pack("<I", 0x60030000) + bytes(4)
        img = sample(code=code)
        lit = (mk.STAGE3_BASE + 8, mk.STAGE3_BASE + 12)        # marked as literal data
        self.assertTrue(any("storage" in e for e in self.errs(img, forbid_storage=True, data_ranges=[lit])))
        # same word classified as an instruction: no error
        self.assertEqual(self.errs(img, forbid_storage=True, data_ranges=[]), [])
        # no ELF: heuristic hit is reported as info only
        errs, info = mk.verify(img, forbid_storage=True)
        self.assertEqual(errs, [])
        self.assertTrue(any("heuristic" in i for i in info))
        self.assertEqual(self.errs(img), [])


class EmbeddedBlobs(unittest.TestCase):
    """Core-B binaries embedded in the core-A image are cut out of the storage check's data ranges."""

    def test_without(self):
        self.assertEqual(mk.without([(0, 100)], [(10, 20), (50, 60)]), [(0, 10), (20, 50), (60, 100)])
        self.assertEqual(mk.without([(0, 100)], [(0, 100)]), [])
        self.assertEqual(mk.without([(0, 10), (30, 40)], [(5, 35)]), [(0, 5), (35, 40)])
        self.assertEqual(mk.without([(0, 10)], []), [(0, 10)])

    def test_names(self):
        for n in (b"rk_coreb_exec_start", b"rk_mod_wav_end", b"rk_mod_flac_start"):
            self.assertTrue(mk.EMBEDDED.match(n), n)
        for n in (b"rk_coreb_exec", b"mod_wav_start", b"rk_mod_wav_begin", b"x_rk_mod_wav_start"):
            self.assertFalse(mk.EMBEDDED.match(n), n)


if __name__ == "__main__":
    unittest.main()
