#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Build a core-B module container (.mmod) from a module ELF: a codec module or (module ABI 1.4) a DSP stage.

The ELF is linked by coreb/modules/module.ld (code + rodata at 0, data + bss at 0x40000000) with --emit-relocs,
so its relocation sections are kept. Container (coreb/include/munix/coreb_module.h):

    struct mmod_header (64 bytes) | code image | data image | relocation words

Only absolute word relocations (R_ARM_ABS32, R_ARM_TARGET1) need the loader: each pointer word is rewritten to an
offset in its target image and listed with two flags (word in the data image? points into the data image?). PC-
relative relocations need nothing as long as they stay inside one image; one that crosses from code to data (or
back) cannot work once the images are placed apart, so it is an error, as is every other relocation type
(MOVW / MOVT absolute pairs, TLS, ...). The tool names the section and symbol that caused it.

A DSP stage (--type dsp, linked by coreb/dsp/dsp.ld) has the same container with type MMOD_TYPE_DSP, its id as the
only format, struct coreb_dsp at coreb_dsp_entry and the DSP areas' sizes as limits.

Usage: mkmod.py MODULE.elf --name wav --formats WAVE[,....] -o wav.mmod
       mkmod.py STAGE.elf --type dsp --name peq --formats PEQB -o peq.mmod
"""
import argparse
import struct
import sys
import zlib

MMOD_MAGIC = 0x444F4D4D
MMOD_VERSION = 1
MMOD_TYPE_DECODER = 1
MMOD_TYPE_DSP = 2
COREB_MOD_ABI = 0x00010006                                  # as coreb_module.h (tested); only the major is checked
COREB_MOD_MAGIC = 0x4D42444D
COREB_DSP_MAGIC = 0x5053444D
DATA_LINK = 0x40000000
REL_IN_DATA, REL_TO_DATA = 0x80000000, 0x40000000
CODE_MAX, DATA_MAX = 0xD000, 0xC000         # the smaller code slot (52 KiB) and a data slot (48 KiB)
DSP_CODE_MAX, DSP_DATA_MAX = 0x3000, 0x3C00 # the DSP code and data areas (all stages together)
KINDS = {"decoder": (MMOD_TYPE_DECODER, "coreb_module_entry", COREB_MOD_MAGIC, "COREB_MOD_MAGIC", CODE_MAX, DATA_MAX),
         "dsp": (MMOD_TYPE_DSP, "coreb_dsp_entry", COREB_DSP_MAGIC, "COREB_DSP_MAGIC", DSP_CODE_MAX, DSP_DATA_MAX)}

SHT_SYMTAB, SHT_REL, SHT_RELA, SHT_NOBITS = 2, 9, 4, 8
SHF_ALLOC = 0x2
SHN_UNDEF, SHN_ABS = 0, 0xFFF1
R_ABS = {2: "R_ARM_ABS32", 38: "R_ARM_TARGET1"}
R_PCREL = {3: "R_ARM_REL32", 10: "R_ARM_THM_CALL", 11: "R_ARM_THM_PC8", 30: "R_ARM_THM_JUMP24",
           51: "R_ARM_THM_JUMP19", 54: "R_ARM_THM_PC12", 102: "R_ARM_THM_JUMP11", 103: "R_ARM_THM_JUMP8"}
R_IGNORE = {0: "R_ARM_NONE", 40: "R_ARM_V4BX"}


class ModError(Exception):
    pass


def fourcc(s: str) -> int:
    b = s.encode("ascii")
    if len(b) != 4:
        raise ModError(f"format {s!r} is not four characters")
    return int.from_bytes(b, "little")


def read_elf(blob: bytes):
    if blob[:4] != b"\x7fELF" or blob[4] != 1 or blob[5] != 1:
        raise ModError("not a 32-bit little-endian ELF")
    (_t, machine, _v, _e, _ph, shoff, _f, _eh, _phes, _phn, shentsize, shnum, shstrndx) = \
        struct.unpack_from("<HHIIIIIHHHHHH", blob, 16)
    if machine != 40:
        raise ModError("not an ARM ELF")
    raw = [struct.unpack_from("<IIIIIIIIII", blob, shoff + i * shentsize) for i in range(shnum)]
    strtab = raw[shstrndx]

    def name(off, tab):
        start = tab[4] + off
        return blob[start:blob.index(b"\0", start)].decode()

    secs = []
    for i, (nm, typ, flags, addr, off, size, link, info, _al, entsize) in enumerate(raw):
        secs.append({"index": i, "name": name(nm, strtab), "type": typ, "flags": flags, "addr": addr,
                     "off": off, "size": size, "link": link, "info": info, "entsize": entsize,
                     "data": blob[off:off + size] if typ != SHT_NOBITS else b""})
    syms = []
    for s in secs:
        if s["type"] == SHT_SYMTAB:
            st = secs[s["link"]]
            for k in range(s["size"] // 16):
                nm, value, size, info, other, shndx = struct.unpack_from("<IIIBBH", s["data"], k * 16)
                syms.append({"name": blob[st["off"] + nm:blob.index(b"\0", st["off"] + nm)].decode(),
                             "value": value, "shndx": shndx})
            break
    return secs, syms


def build(blob: bytes, name: str, formats: list, stack_need: int = 0, kind: str = "decoder") -> bytes:
    if kind not in KINDS:
        raise ModError(f"unknown module type {kind!r}")
    mtype, entry_sym, entry_magic, magic_name, code_max, data_max = KINDS[kind]
    if kind == "dsp" and len(formats) != 1:
        raise ModError("a DSP stage has exactly one id")
    secs, syms = read_elf(blob)
    by_name = {s["name"]: s for s in secs}
    for s in secs:
        if s["flags"] & SHF_ALLOC and s["size"] and s["name"] not in (".text", ".data", ".bss"):
            raise ModError(f"allocated section {s['name']} outside .text / .data / .bss (check module.ld)")
    text = by_name.get(".text")
    if not text or text["addr"] != 0:
        raise ModError(".text must exist and be linked at 0")
    data = by_name.get(".data")
    bss = by_name.get(".bss")
    data_bytes = data["data"] if data else b""
    if data and data["size"] and data["addr"] != DATA_LINK:
        raise ModError(f".data must be linked at {DATA_LINK:#x}")
    data_size = len(data_bytes)
    bss_size = bss["size"] if bss else 0
    if bss and bss_size and bss["addr"] != DATA_LINK + data_size:
        raise ModError(".bss must follow .data")
    code = bytearray(text["data"])
    dimg = bytearray(data_bytes)
    if len(code) > code_max or data_size + bss_size > data_max:
        raise ModError(f"too big: code {len(code)} / {code_max}, data + bss {data_size + bss_size} / {data_max}")

    def image_of_shndx(shndx):
        if shndx == text["index"]:
            return "code"
        if (data and shndx == data["index"]) or (bss and shndx == bss["index"]):
            return "data"
        return None

    rels = []
    for rs in secs:
        if rs["type"] == SHT_RELA:
            raise ModError(f"{rs['name']}: RELA relocations are not expected for ARM")
        if rs["type"] != SHT_REL:
            continue
        target = secs[rs["info"]]
        where = image_of_shndx(target["index"])
        if where is None:
            continue                            # relocations of non-loaded sections (debug info)
        img = code if where == "code" else dimg
        base = 0 if where == "code" else DATA_LINK
        for k in range(rs["size"] // 8):
            r_off, r_info = struct.unpack_from("<II", rs["data"], k * 8)
            rtype, symi = r_info & 0xFF, r_info >> 8
            sym = syms[symi] if symi < len(syms) else {"name": "?", "shndx": SHN_UNDEF, "value": 0}
            what = f"{target['name']}+{r_off - target['addr']:#x} -> {sym['name'] or 'section'}"
            if rtype in R_IGNORE:
                continue
            to = image_of_shndx(sym["shndx"])
            if rtype in R_PCREL:
                if to != where:
                    raise ModError(f"{R_PCREL[rtype]} across images ({what}): code and data load apart")
                continue
            if rtype not in R_ABS:
                raise ModError(f"relocation type {rtype} not supported ({what}); only ABS32 and in-image "
                               "PC-relative relocations are")
            if to is None:
                raise ModError(f"{R_ABS[rtype]} to an absolute or undefined symbol ({what})")
            off = r_off - base
            if off & 3 or off + 4 > len(img):
                raise ModError(f"unaligned or out-of-range relocation ({what})")
            v = struct.unpack_from("<I", img, off)[0]
            if to == "data":
                if not DATA_LINK <= v <= DATA_LINK + data_size + bss_size:
                    raise ModError(f"data pointer {v:#x} outside the data image ({what})")
                struct.pack_into("<I", img, off, v - DATA_LINK)
            elif v > len(code) + 1:
                raise ModError(f"code pointer {v:#x} outside the code image ({what})")
            rels.append((REL_IN_DATA if where == "data" else 0) | (REL_TO_DATA if to == "data" else 0) | off)
    entry = [s for s in syms if s["name"] == entry_sym]
    if not entry or image_of_shndx(entry[0]["shndx"]) != "code":
        raise ModError(f"no {entry_sym} in .text")
    eoff = entry[0]["value"]
    if struct.unpack_from("<I", code, eoff)[0] != entry_magic:
        raise ModError(f"{entry_sym} does not start with {magic_name}")
    if kind == "dsp" and struct.unpack_from("<I", code, eoff + 8)[0] != fourcc(formats[0]):
        raise ModError(f"the stage's id is not {formats[0]!r}")
    abi = struct.unpack_from("<I", code, eoff + 4)[0]       # the ABI the module was compiled against
    if abi >> 16 != COREB_MOD_ABI >> 16:
        raise ModError(f"module ABI {abi >> 16}.{abi & 0xFFFF}: this tool builds major {COREB_MOD_ABI >> 16}")
    while len(code) % 4:
        code.append(0)
    while len(dimg) % 4:
        dimg.append(0)
    fmts = [fourcc(f) for f in formats][:2] + [0, 0]
    body = bytes(code) + bytes(dimg) + b"".join(struct.pack("<I", r) for r in sorted(rels))
    hdr = struct.pack("<IHHI12s2I8I", MMOD_MAGIC, MMOD_VERSION, mtype, abi,
                      name.encode()[:12], fmts[0], fmts[1], len(code), len(dimg), bss_size, stack_need, eoff,
                      len(rels), zlib.crc32(body) & 0xFFFFFFFF, 0)
    assert len(hdr) == 64
    return hdr + body


def main(argv=None):
    ap = argparse.ArgumentParser(description="ELF -> MUNIX core-B module container")
    ap.add_argument("elf")
    ap.add_argument("--name", required=True)
    ap.add_argument("--formats", required=True, help="comma-separated four-character codes (a DSP stage: its id)")
    ap.add_argument("--type", default="decoder", choices=sorted(KINDS), help="codec module (default) or DSP stage")
    ap.add_argument("--stack", type=int, default=0, help="executive stack bytes a call may use")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args(argv)
    with open(a.elf, "rb") as f:
        blob = f.read()
    try:
        out = build(blob, a.name, a.formats.split(","), a.stack, a.type)
    except ModError as e:
        print(f"mkmod: {a.elf}: {e}", file=sys.stderr)
        return 1
    with open(a.out, "wb") as f:
        f.write(out)
    code, data, bss = struct.unpack_from("<3I", out, 32)
    nrel = struct.unpack_from("<I", out, 52)[0]
    print(f"mkmod: {a.out}: code {code} B, data {data} B, bss {bss} B, {nrel} relocations")
    return 0


if __name__ == "__main__":
    sys.exit(main())
