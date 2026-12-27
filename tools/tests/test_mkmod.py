# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Unit tests for tools/mkmod.py: container layout and relocation rules, on synthetic ARM ELF files."""
import os
import re
import struct
import sys
import unittest
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import mkmod  # noqa: E402

MAGIC_WORD = struct.pack("<I", mkmod.COREB_MOD_MAGIC)
ABI_WORD = struct.pack("<I", mkmod.COREB_MOD_ABI)


def elf(text: bytes, data: bytes = b"", bss: int = 0, rels=(), entry_off=0, extra_alloc=None,
        entry_name=b"coreb_module_entry"):
    """A minimal ET_EXEC ARM ELF: .text at 0, .data at 0x40000000, .bss after it, .rel.text / .rel.data,
    a symbol table with coreb_module_entry and one symbol per section. rels = [(section, offset, type, symsec)]
    where symsec names the section the relocation's symbol lives in."""
    names = [b"", b".text", b".data", b".bss", b".symtab", b".strtab", b".shstrtab", b".rel.text", b".rel.data"]
    if extra_alloc:
        names.append(extra_alloc)
    shstr = b"\0".join(names) + b"\0"
    off_name = {n: shstr.index(n + b"\0") if n else 0 for n in names}
    # symbols: 0 null, 1 .text section, 2 .data section, 3 .bss section, 4 coreb_module_entry
    strtab = b"\0" + entry_name + b"\0"
    syms = struct.pack("<IIIBBH", 0, 0, 0, 0, 0, 0)
    syms += struct.pack("<IIIBBH", 0, 0, 0, 3, 0, 1)
    syms += struct.pack("<IIIBBH", 0, 0x40000000, 0, 3, 0, 2)
    syms += struct.pack("<IIIBBH", 0, 0x40000000 + len(data), 0, 3, 0, 3)
    syms += struct.pack("<IIIBBH", 1, entry_off, 0, 0x11, 0, 1)
    symidx = {"text": 1, "data": 2, "bss": 3, "abs": 0}
    rel = {"text": b"", "data": b""}
    for sec, off, typ, symsec in rels:
        base = 0 if sec == "text" else 0x40000000
        rel[sec] += struct.pack("<II", base + off, symidx[symsec] << 8 | typ)
    body = b""
    layout = []                                  # (name, type, flags, addr, data or size, link, info, entsize)
    layout.append((b".text", 1, 0x6, 0, text, 0, 0, 0))
    layout.append((b".data", 1, 0x3, 0x40000000, data, 0, 0, 0))
    layout.append((b".bss", 8, 0x3, 0x40000000 + len(data), bss, 0, 0, 0))
    layout.append((b".symtab", 2, 0, 0, syms, 5, 4, 16))
    layout.append((b".strtab", 3, 0, 0, strtab, 0, 0, 0))
    layout.append((b".shstrtab", 3, 0, 0, shstr, 0, 0, 0))
    layout.append((b".rel.text", 9, 0, 0, rel["text"], 4, 1, 8))
    layout.append((b".rel.data", 9, 0, 0, rel["data"], 4, 2, 8))
    if extra_alloc:
        layout.append((extra_alloc, 1, 0x2, 0x100000, b"\0" * 4, 0, 0, 0))
    hdr_size = 52
    offsets = []
    for item in layout:
        payload = item[4]
        offsets.append(hdr_size + len(body))
        if isinstance(payload, bytes):
            body += payload + b"\0" * (-len(payload) % 4)
    shoff = hdr_size + len(body)
    shdrs = struct.pack("<10I", *([0] * 10))
    for item, off in zip(layout, offsets):
        name, typ, flags, addr, payload, link, info, ent = item
        size = payload if isinstance(payload, int) else len(payload)
        shdrs += struct.pack("<10I", off_name[name], typ, flags, addr, off, size, link, info, 4, ent)
    ehdr = b"\x7fELF\x01\x01\x01" + b"\0" * 9
    ehdr += struct.pack("<HHIIIIIHHHHHH", 2, 40, 1, 0, 0, shoff, 0x05000000, 52, 0, 0, 40, len(layout) + 1, 6)
    return ehdr + body + shdrs


def module_text(words):
    """struct coreb_module first: magic, ABI, then the given words"""
    return MAGIC_WORD + ABI_WORD + b"".join(struct.pack("<I", w) for w in words)


class Container(unittest.TestCase):
    # struct coreb_module starts the code: magic at 0, ABI at 4; the test words follow from offset 8
    def test_abi_as_in_the_headers(self):
        """The numbers people read in the tool and the SDK's page are the ones the headers define."""
        root = os.path.join(os.path.dirname(__file__), "..", "..")
        def define(path, name):
            with open(os.path.join(root, path), encoding="utf-8") as f:
                return int(re.search(rf"#define\s+{name}\s+(0x[0-9A-Fa-f]+)", f.read()).group(1), 16)
        self.assertEqual(mkmod.COREB_MOD_ABI, define("coreb/include/munix/coreb_module.h", "COREB_MOD_ABI"))
        abi = define("sdk/include/munix/sysno.h", "SYS_ABI_VERSION")
        with open(os.path.join(root, "sdk", "README.md"), encoding="utf-8") as f:
            self.assertIn(f"app ABI {abi >> 16}.{abi & 0xFFFF} ", f.read())

    def test_layout_and_relocations(self):
        # word at 8: pointer to data+4; at 12: pointer to a Thumb function at code+0x11
        text = module_text([0x40000004, 0x11, 0x12345678])
        data = struct.pack("<II", 0x40000008, 0x9)   # a data pointer and a code pointer in .data
        out = mkmod.build(elf(text, data, 16, [("text", 8, 2, "data"), ("text", 12, 2, "text"),
                                                ("data", 0, 2, "data"), ("data", 4, 2, "text"),
                                                ("text", 12, 10, "text")]),
                          "wav", ["WAVE"])
        h = struct.unpack_from("<IHHI12s2I8I", out)
        self.assertEqual(h[0], mkmod.MMOD_MAGIC)
        self.assertEqual(h[3], mkmod.COREB_MOD_ABI)      # taken from the module's entry table
        self.assertEqual(h[4].rstrip(b"\0"), b"wav")
        self.assertEqual(h[5], int.from_bytes(b"WAVE", "little"))
        code_size, data_size, bss, entry, nrel, crc = h[7], h[8], h[9], h[11], h[12], h[13]
        self.assertEqual((code_size, data_size, bss, entry, nrel), (20, 8, 16, 0, 4))
        body = out[64:]
        self.assertEqual(crc, zlib.crc32(body) & 0xFFFFFFFF)
        code, dimg, rels = body[:20], body[20:28], struct.unpack("<4I", body[28:])
        self.assertEqual(struct.unpack_from("<I", code, 8)[0], 4)          # data pointer made image-relative
        self.assertEqual(struct.unpack_from("<I", code, 12)[0], 0x11)      # code pointers keep their offset
        self.assertEqual(struct.unpack_from("<I", dimg, 0)[0], 8)
        self.assertEqual(sorted(rels), sorted([8 | mkmod.REL_TO_DATA, 12, mkmod.REL_IN_DATA | mkmod.REL_TO_DATA | 0,
                                               mkmod.REL_IN_DATA | 4]))

    def test_rejects_unsupported_relocations(self):
        text = module_text([0, 0])
        with self.assertRaisesRegex(mkmod.ModError, "type 43"):          # R_ARM_MOVW_ABS_NC
            mkmod.build(elf(text, rels=[("text", 8, 43, "text")]), "m", ["WAVE"])
        with self.assertRaisesRegex(mkmod.ModError, "across images"):    # PC-relative from code into data
            mkmod.build(elf(text, b"\0" * 4, rels=[("text", 8, 3, "data")]), "m", ["WAVE"])
        with self.assertRaisesRegex(mkmod.ModError, "absolute or undefined"):
            mkmod.build(elf(text, rels=[("text", 8, 2, "abs")]), "m", ["WAVE"])

    def test_rejects_bad_layout(self):
        with self.assertRaisesRegex(mkmod.ModError, "COREB_MOD_MAGIC"):
            mkmod.build(elf(struct.pack("<II", 1, 2)), "m", ["WAVE"])
        with self.assertRaisesRegex(mkmod.ModError, "module ABI 2"):
            mkmod.build(elf(MAGIC_WORD + struct.pack("<I", 0x00020000)), "m", ["WAVE"])
        with self.assertRaisesRegex(mkmod.ModError, "outside .text"):
            mkmod.build(elf(module_text([0]), extra_alloc=b".rodata.extra"), "m", ["WAVE"])
        with self.assertRaisesRegex(mkmod.ModError, "too big"):
            mkmod.build(elf(module_text([0] * (mkmod.CODE_MAX // 4))), "m", ["WAVE"])
        with self.assertRaisesRegex(mkmod.ModError, "four characters"):
            mkmod.build(elf(module_text([0])), "m", ["WAV"])


class DspStage(unittest.TestCase):
    """module ABI 1.4: a DSP stage's container (type 2, its id as the only format, struct coreb_dsp at
    coreb_dsp_entry, the DSP areas' sizes as limits)"""
    DSP_MAGIC = struct.pack("<I", mkmod.COREB_DSP_MAGIC)

    def stage_text(self, sid=b"PEQB", pad=8):
        # magic, ABI, id, configure / run / reset (Thumb code pointers at 0x19, 0x1b, 0x1d)
        return self.DSP_MAGIC + ABI_WORD + sid + struct.pack("<3I", 0x19, 0x1B, 0x1D) + b"\0" * pad

    def build(self, text, fmts=("PEQB",), **kw):
        return mkmod.build(elf(text, entry_name=b"coreb_dsp_entry", rels=[("text", 12, 2, "text"),
                                                                          ("text", 16, 2, "text"),
                                                                          ("text", 20, 2, "text")], **kw),
                           "peq", list(fmts), 0, "dsp")

    def test_container(self):
        out = self.build(self.stage_text())
        h = struct.unpack_from("<IHHI12s2I8I", out)
        self.assertEqual((h[0], h[1], h[2]), (mkmod.MMOD_MAGIC, 1, mkmod.MMOD_TYPE_DSP))
        self.assertEqual(h[3], mkmod.COREB_MOD_ABI)
        self.assertEqual((h[5], h[6]), (int.from_bytes(b"PEQB", "little"), 0))
        self.assertEqual(h[12], 3)                                   # the three function pointers are relocated

    def test_rejected(self):
        with self.assertRaisesRegex(mkmod.ModError, "id is not"):
            self.build(self.stage_text(b"XXXX"))
        with self.assertRaisesRegex(mkmod.ModError, "exactly one id"):
            self.build(self.stage_text(), ("PEQB", "PEQC"))
        with self.assertRaisesRegex(mkmod.ModError, "COREB_DSP_MAGIC"):
            self.build(module_text([0, 0, 0, 0]))
        with self.assertRaisesRegex(mkmod.ModError, "too big"):       # 12 KiB DSP code area
            self.build(self.stage_text(pad=mkmod.DSP_CODE_MAX))
        with self.assertRaisesRegex(mkmod.ModError, "too big"):       # 15 KiB DSP data area
            self.build(self.stage_text(), bss=mkmod.DSP_DATA_MAX + 4)
        with self.assertRaisesRegex(mkmod.ModError, "no coreb_module_entry"):   # a stage is not a codec module
            mkmod.build(elf(self.stage_text(), entry_name=b"coreb_dsp_entry"), "peq", ["PEQB"])


if __name__ == "__main__":
    unittest.main()
