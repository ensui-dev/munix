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


class SecondSlot(unittest.TestCase):
    """The loader's search for the second slot behind a valid image in the first one."""
    @staticmethod
    def probes(size):                            # as the loader does it: 16 steps of 1 MiB
        return [((size + 0x104000) >> 20) + i for i in range(16)]

    def test_header_version(self):
        for text, want in (("1.2.3", (1, 2, 3)), ("1.2", (1, 2, 0)), ("2027.1.2", (2027, 1, 2)), ("1.0.20270102", (1, 0, 9999))):
            self.assertEqual(mk.header_version(text), want)
            mk.make_header(512, 1 << 16, datetime.date(2027, 1, 2), version=want)

    def test_rule(self):
        for size in (0x2000, 0xDFA000, 0xDFC000, 0xE00000, 0x1B90000, 0x1CFC000, 0x1DFC000):
            self.assertEqual(mk.reaches_fw2(size), 30 in self.probes(size), hex(size))
        self.assertFalse(mk.reaches_fw2(0xDFA000))
        self.assertTrue(mk.reaches_fw2(0xDFC000))
        self.assertEqual(self.probes(0x1B90000)[2], 30)          # the vendor's images: the third probe

    def test_image(self):
        st = mk.make_stage3(mk.STAGE3_BASE, bytes(0x200), mk.VECTORS,
                            struct.pack("<II", 0x03004000, mk.STAGE3_BASE | 1) + bytes(0xE0), mk.VECTORS + 0xE8, 0x100)
        small = mk.build_image(st, date=DATE)
        img = mk.build_image(st, date=DATE, reach_fw2=True)
        self.assertFalse(mk.verify(small)[0])
        errs, info = mk.verify(img)
        self.assertFalse(errs)
        self.assertIn("finds the second slot", " ".join(" ".join(info).split()))
        size = struct.unpack_from("<I", img, mk.OFF_SIZE)[0]
        self.assertEqual(size, 0xDFC000)
        self.assertEqual(img[size:size + 0x200], img[:0x200])
        self.assertFalse(any(img[mk.HEADER_SIZE + len(st):size]))
        # nothing the loader copies differs, only the stated size
        self.assertEqual(img[mk.HEADER_SIZE:mk.HEADER_SIZE + len(st)], small[mk.HEADER_SIZE:mk.HEADER_SIZE + len(st)])


class Crc(unittest.TestCase):
    def test_table_matches_bitwise(self):
        for data in (b"", b"\x00", b"123456789", bytes(range(256)) * 3):
            self.assertEqual(mk.rkcrc32(data), mk.rkcrc32_bitwise(data))

    def test_blocks_of_zeros(self):
        n = len(mk._ZERO_BLOCK)
        for data in (b"\x01" + bytes(3 * n), b"\xA5" * n + bytes(2 * n) + b"end", bytes(n) + b"\x80" * 5 + bytes(n - 1),
                     bytes(2 * n - 1) + b"\x01" + bytes(2 * n)):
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


class FirstStage(unittest.TestCase):
    """an image whose loader-copied part is a first stage: the main image is two blobs in the store"""
    MAIN = (bytes(0x400), struct.pack("<II", 0x03004000, mk.STAGE3_BASE | 1) + bytes(0xE0))

    def image(self, code=MAIN[0], data=MAIN[1], blobs=None, code_pa=mk.FIRST_BASE):
        res = blobs if blobs is not None else list(zip(mk.MAIN_BLOBS, (code, data)))
        return sample(data=struct.pack("<II", 0x03004000, mk.FIRST_BASE | 1) + bytes(0xE0), code_pa=code_pa,
                      bss_pa=mk.FIRST_BASE + 0x200, resources=res)

    def test_good(self):
        errs, info = mk.verify(self.image())
        self.assertEqual(errs, [])
        self.assertTrue(any(i.startswith("main image: vector table") for i in info))

    def test_first_stage_must_not_lie_where_the_main_image_goes(self):
        self.assertTrue(any("section 0 code" in e for e in mk.verify(self.image(code_pa=mk.STAGE3_BASE))[0]))

    def test_no_main_image(self):
        self.assertTrue(any("section 0 code" in e for e in mk.verify(self.image(blobs=[("a", b"x")]))[0]))
        self.assertTrue(any("go together" in e
                            for e in mk.verify(self.image(blobs=[("main.code", self.MAIN[0])]))[0]))

    def test_main_image_is_checked_like_any_other(self):
        bad = struct.pack("<II", 0x03004000, mk.FIRST_BASE | 1) + bytes(0xE0)      # its reset vector is not in its code
        self.assertTrue(any(e.startswith("main image: reset vector") for e in mk.verify(self.image(data=bad))[0]))
        big = bytes(0x03088000 - mk.STAGE3_BASE + 4)
        self.assertTrue(any(e.startswith("main image:") and "loader-owned" in e
                            for e in mk.verify(self.image(code=big))[0]))

    def test_main_image_elsewhere(self):
        """reserved word 7 of its vector table says where its code goes (0: STAGE3_BASE)"""
        def data(at, reset):
            return struct.pack("<II20xI", 0x03004000, reset | 1, at) + bytes(0xC8)
        at = mk.STAGE3_BASE + 0x1000
        self.assertEqual(mk.verify(self.image(data=data(at, at)))[0], [])
        errs = mk.verify(self.image(data=data(at, mk.STAGE3_BASE)))[0]
        self.assertTrue(any(e.startswith("main image: reset vector") for e in errs))
        for bad in (at + 4, mk.STAGE3_BASE - 0x1000, mk.CODE_END):
            self.assertTrue(any("the first stage refuses it" in e
                                for e in mk.verify(self.image(data=data(bad, bad & ~1)))[0]), hex(bad))
        big = bytes(mk.CODE_END - at + 4)
        self.assertTrue(any("loader-owned" in e for e in mk.verify(self.image(code=big, data=data(at, at)))[0]))

    def test_main_image_storage_check(self):
        code = struct.pack("<I", mk.STORAGE_MMIO[0]) + bytes(0x1FC)
        img = self.image(code=code)
        ranges = [(mk.STAGE3_BASE, mk.STAGE3_BASE + 4)]
        fn = [(mk.STAGE3_BASE, mk.STAGE3_BASE + 0x100, "other")]
        first = ([], [])
        errs = mk.verify(img, data_ranges=ranges, storage_in="mshc_", functions=fn, first=first)[0]
        self.assertTrue(any(e.startswith("main image: SD/eMMC") for e in errs))
        ok = [(mk.STAGE3_BASE, mk.STAGE3_BASE + 0x100, "mshc_read")]
        self.assertEqual(mk.verify(img, data_ranges=ranges, storage_in="mshc_", functions=ok, first=first)[0], [])


if __name__ == "__main__":
    unittest.main()
