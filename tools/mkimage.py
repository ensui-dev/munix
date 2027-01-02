#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Build and verify RKnanoFW images for the RKNanoD IDB boot loader.

Written from the MUNIX project's own format notes (specs platform.md § RKnanoFW image;
https://ap30.ensui.dev/formats/ and the boot loader notes there):

  header (0x200)       magic "RKnanoFW" at +0x1F8, u32 size at +0x1F4
                       (= offset of the header copy), six groups of
                       u32 count + {u32 offset, u32 size}[max]
                       (stage 4, font 10, gbk 5, strtbl 10, imageres 10, unk 10)
  stage[3] blob        u32 base, u32 count, count x 8 x u32 records
                       {code_va, code_pa, code_sz, data_va, data_pa, data_sz,
                        bss_pa, bss_sz}, *_va = base + offset in the blob
  resource store       (optional, MUNIX's own; specs architecture.md § 8.1) at the next 512-byte boundary:
                       u32 magic "MRES", u16 version 1, u16 count, u32 size, 20 bytes 0, then count entries of
                       {char name[16], u32 offset, u32 size, u32 crc32, u32 0}, then the blobs, each at a 512-byte
                       boundary (offsets from the store's start); the header's "unk" group entry 1 gives the store's
                       {offset, size} in the image. The loader does not read it; the kernel reads it from the slot
  zeros to the next 8 KiB boundary = header.size
  header copy (0x200)  must equal the header byte for byte (the loader checks)
  zeros to (size + 0x104000) & ~0xFFFFF
  RKCRC32 (u32 LE)     poly 0x04C10DB7, init 0, MSB first, no final XOR;
                       not checked by the loader, kept correct anyway

With a valid first slot the loader looks for the second one from (size + 0x104000) >> 20 MiB on, 16 steps of 1 MiB,
and it lies 30 MiB in: an image with size below 0xDFC000 hides it, and with it the update trial (specs architecture.md
§ 8.3). `build --reach-fw2` states a size large enough; the space up to the header copy is zeros.

The loader copies records 0..2 (code, data, zeroed bss) and boots through the
vector table at the start of section 0 data (0x03004000).

  mkimage.py build --elf t0.elf --out T0.IMG [--forbid-storage] [--res NAME=FILE]...
  mkimage.py info T0.IMG [--forbid-storage]
"""
from __future__ import annotations

import argparse
import datetime
import os
import re
import struct
import sys

HEADER_SIZE = 0x200
MAGIC = b"RKnanoFW"
OFF_MAGIC, OFF_SIZE, OFF_PAD = 0x1F8, 0x1F4, 0x1F0
GROUPS = (("stage", 4), ("font", 10), ("gbk", 5), ("strtbl", 10), ("imageres", 10), ("unk", 10))
GROUP_BASE = 0x50
UNK6 = bytes([0x00, 0x00, 0x10, 0x32, 0x54, 0x76])
COPY_ALIGN = 0x2000
RECORD_WORDS = 8
NRECORDS = 3

# RKNanoD / IDB loader constraints (specs memory_map.md, platform.md)
STAGE3_BASE = 0x03050000
VECTORS = 0x03004000
FIRST_BASE = 0x03012000                   # a first stage's code (products/first-stage/image.toml)
CODE_WORD = 7      # a reserved word of the main image's vector table: where its code goes, 0 = STAGE3_BASE (first stage)
MAIN_BLOBS = ("main.code", "main.data")   # the image a first stage starts, in the resource store
RAM = [("SYSRAM0", 0x03000000, 0x03050000), ("SYSRAM1", 0x03050000, 0x03090000),
       ("PMUSRAM", 0x03090000, 0x030A0000)]
CODE_END = 0x03088000            # the loader's data lies above
LOADER_OWNED = [("LOADER_CODE", 0x0304A000, 0x03050000), ("LOADER_DATA", 0x03088000, 0x03090000)]
SLOT_SIZE = 0x1C00000
# Records 1 and 2 are empty; their addresses point at a scratch spot in
# SYSRAM0 that the image never uses at boot, in case the loader touches a
# minimum amount of memory even for a zero size (unverified behaviour).
EMPTY_SCRATCH = 0x03040000
STORAGE_MMIO = (0x60020000, 0x60040000)   # SDMMC and eMMC controllers
RES_MAGIC = 0x5345524D                    # "MRES"
RES_VERSION = 1
RES_HEAD, RES_ENTRY, RES_NAME = 32, 32, 16    # a 32-byte head: no entry straddles a sector
SECTOR = 512


def group_offset(name: str) -> int:
    off = GROUP_BASE
    for g, n in GROUPS:
        if g == name:
            return off
        off += 4 + 8 * n
    raise KeyError(name)


assert group_offset("stage") + 4 + 8 * 3 == 0x6C   # stage[3].offset, as the loader reads it
assert group_offset("unk") + 4 + 8 * 10 == OFF_PAD


# --------------------------------------------------------------------------
# RKCRC32

def _crc_table():
    t = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C10DB7) if c & 0x80000000 else (c << 1)
        t.append(c & 0xFFFFFFFF)
    return t


_CRC_TABLE = _crc_table()
_CRC_TABLES = [_CRC_TABLE]                       # [k][b]: the byte b with k more bytes after it, for eight bytes at a time
for _ in range(7):
    _CRC_TABLES.append([((c << 8) & 0xFFFFFFFF) ^ _CRC_TABLE[c >> 24] for c in _CRC_TABLES[-1]])


def _mul(a: int, b: int) -> int:
    """a * b modulo the CRC's polynomial"""
    r = 0
    while b:
        if b & 1:
            r ^= a
        a = ((a << 1) ^ 0x104C10DB7) if a & 0x80000000 else (a << 1)
        b >>= 1
    return r


_ZERO_BLOCK = bytes(4096)
_ZERO_STEP = 1                                   # x^(8 * 4096): what a block of zeros multiplies the CRC by
for _ in range(8 * len(_ZERO_BLOCK)):
    _ZERO_STEP = _mul(_ZERO_STEP, 2)


def rkcrc32(data: bytes, crc: int = 0) -> int:
    t, t1, t2, t3, t4, t5, t6, t7 = _CRC_TABLES
    for i in range(0, len(data), len(_ZERO_BLOCK)):
        block = data[i:i + len(_ZERO_BLOCK)]
        if block == _ZERO_BLOCK:                 # (an image with --reach-fw2 is mostly zeros)
            crc = _mul(crc, _ZERO_STEP)
            continue
        whole = len(block) & ~7
        for a, b in struct.iter_unpack(">II", block[:whole]):
            a ^= crc
            crc = (t7[a >> 24] ^ t6[a >> 16 & 0xFF] ^ t5[a >> 8 & 0xFF] ^ t4[a & 0xFF]
                   ^ t3[b >> 24] ^ t2[b >> 16 & 0xFF] ^ t1[b >> 8 & 0xFF] ^ t[b & 0xFF])
        for b in block[whole:]:
            crc = ((crc << 8) & 0xFFFFFFFF) ^ t[((crc >> 24) ^ b) & 0xFF]
    return crc


def rkcrc32_bitwise(data: bytes) -> int:
    """Reference implementation (one bit at a time), used by the tests."""
    crc = 0
    for b in data:
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C10DB7) if crc & 0x80000000 else (crc << 1)
            crc &= 0xFFFFFFFF
    return crc


# --------------------------------------------------------------------------
# ELF32 (little-endian ARM) reader: only what is needed to collect sections

SHT_PROGBITS, SHT_NOBITS = 1, 8
SHF_ALLOC, SHF_EXECINSTR = 0x2, 0x4


def read_elf_sections(blob: bytes):
    if blob[:4] != b"\x7fELF" or blob[4] != 1 or blob[5] != 1:
        raise ValueError("not a 32-bit little-endian ELF file")
    (e_type, e_machine, _v, e_entry, _phoff, e_shoff, _flags, _ehsize, _phes, _phnum,
     e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", blob, 16)
    if e_machine != 40:
        raise ValueError("not an ARM ELF file")
    shdrs = [struct.unpack_from("<IIIIIIIIII", blob, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    strtab = shdrs[e_shstrndx]
    names = blob[strtab[4]:strtab[4] + strtab[5]]
    out = []
    for name, typ, flags, addr, off, size, *_ in shdrs:
        if not flags & SHF_ALLOC or size == 0:
            continue
        nm = names[name:names.index(b"\0", name)].decode()
        data = blob[off:off + size] if typ != SHT_NOBITS else None
        out.append({"name": nm, "addr": addr, "size": size, "data": data,
                    "exec": bool(flags & SHF_EXECINSTR)})
    return e_entry, out


def read_elf_data_ranges(blob: bytes):
    """Absolute [start, end) ranges marked as data ($d mapping symbols, ARM
    ELF ABI) inside executable sections: literal pools, tables, rodata."""
    (_t, _m, _v, _e, _ph, e_shoff, _f, _eh, _phes, _phn, e_shentsize, e_shnum,
     _shstr) = struct.unpack_from("<HHIIIIIHHHHHH", blob, 16)
    shdrs = [struct.unpack_from("<IIIIIIIIII", blob, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    marks = {}                                  # section index -> [(addr, is_data)]
    for sh in shdrs:
        if sh[1] != 2:                          # SHT_SYMTAB
            continue
        strtab = shdrs[sh[6]]
        for k in range(sh[5] // 16):
            st_name, st_value, _sz, _info, _oth, st_shndx = struct.unpack_from("<IIIBBH", blob, sh[4] + 16 * k)
            o = strtab[4] + st_name
            name = blob[o:blob.index(b"\0", o)]
            if name[:2] in (b"$d", b"$t", b"$a") and (len(name) == 2 or name[2:3] == b"."):
                marks.setdefault(st_shndx, []).append((st_value & ~1, name[:2] == b"$d"))
    ranges = []
    for idx, ms in marks.items():
        if idx >= len(shdrs) or not shdrs[idx][2] & SHF_EXECINSTR:
            continue
        end = shdrs[idx][3] + shdrs[idx][5]
        ms.sort()
        for (a, is_d), nxt in zip(ms, ms[1:] + [(end, False)]):
            if is_d:
                ranges.append((a, nxt[0]))
    # whole non-executable allocated sections (rodata) count as data too
    for sh in shdrs:
        if sh[2] & SHF_ALLOC and not sh[2] & SHF_EXECINSTR and sh[1] == SHT_PROGBITS:
            ranges.append((sh[3], sh[3] + sh[5]))
    return sorted(ranges)


EMBEDDED = re.compile(rb"^(rk_coreb_exec|rk_mod_[a-z0-9_]+|rk_app_[a-z0-9_]+)_(start|end)$")


def read_elf_embedded(blob: bytes):
    """[start, end) of binaries embedded in the core-A image: the core-B executive and codec modules, and system
    apps (rk_app_*, e.g. the WebAssembly VM), from their <name>_start / <name>_end symbols. Their bytes are not
    core-A literal pools: the storage check skips them (core B never gets a storage driver; an app runs
    unprivileged in its own arena, reaches the system through syscalls, and its stray stores are the no-MPU limit
    of specs architecture.md § 4.6, not something a literal scan could rule out)."""
    (_t, _m, _v, _e, _ph, e_shoff, _f, _eh, _phes, _phn, e_shentsize, e_shnum,
     _shstr) = struct.unpack_from("<HHIIIIIHHHHHH", blob, 16)
    shdrs = [struct.unpack_from("<IIIIIIIIII", blob, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    marks = {}
    for sh in shdrs:
        if sh[1] != 2:                          # SHT_SYMTAB
            continue
        strtab = shdrs[sh[6]]
        for k in range(sh[5] // 16):
            st_name, st_value = struct.unpack_from("<II", blob, sh[4] + 16 * k)
            o = strtab[4] + st_name
            m = EMBEDDED.match(blob[o:blob.index(b"\0", o)])
            if m:
                marks.setdefault(m.group(1), {})[m.group(2).decode()] = st_value
    return sorted((v["start"], v["end"]) for v in marks.values() if "start" in v and "end" in v)


def without(ranges, holes):
    """ranges minus holes, both lists of [start, end)"""
    out = []
    for a, b in ranges:
        for h0, h1 in holes:
            if h1 <= a or b <= h0:
                continue
            if a < h0:
                out.append((a, h0))
            a = max(a, h1)
            if a >= b:
                break
        if a < b:
            out.append((a, b))
    return sorted(out)


def read_elf_functions(blob: bytes):
    """[(start, end, name)] for every STT_FUNC symbol with a size."""
    (_t, _m, _v, _e, _ph, e_shoff, _f, _eh, _phes, _phn, e_shentsize, e_shnum,
     _shstr) = struct.unpack_from("<HHIIIIIHHHHHH", blob, 16)
    shdrs = [struct.unpack_from("<IIIIIIIIII", blob, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    out = []
    for sh in shdrs:
        if sh[1] != 2:                          # SHT_SYMTAB
            continue
        strtab = shdrs[sh[6]]
        for k in range(sh[5] // 16):
            st_name, st_value, st_size, st_info, _oth, _shndx = struct.unpack_from("<IIIBBH", blob, sh[4] + 16 * k)
            if st_info & 0xF != 2 or not st_size:   # STT_FUNC
                continue
            o = strtab[4] + st_name
            name = blob[o:blob.index(b"\0", o)].decode("ascii", "replace")
            a = st_value & ~1
            out.append((a, a + st_size, name))
    return sorted(out)


def split_sections(sections, code_from=STAGE3_BASE):
    """-> (code_base, code_bytes, data_base, data_bytes, bss_base, bss_size)."""
    code = [s for s in sections if s["data"] is not None and s["addr"] >= code_from]
    data = [s for s in sections if s["data"] is not None and s["addr"] < code_from]
    bss = [s for s in sections if s["data"] is None]

    def join(parts, what):
        if not parts:
            raise ValueError(f"no {what} sections")
        parts = sorted(parts, key=lambda s: s["addr"])
        base, buf = parts[0]["addr"], bytearray()
        for s in parts:
            gap = s["addr"] - (base + len(buf))
            if gap < 0:
                raise ValueError(f"overlapping {what} sections at {s['addr']:#x}")
            if gap > 0x1000:
                raise ValueError(f"{what} sections are not contiguous (gap {gap:#x} before {s['name']})")
            buf += bytes(gap) + s["data"]
        return base, bytes(buf)

    cb, cd = join(code, "code")
    db, dd = join(data, "data")
    if bss:
        bss = sorted(bss, key=lambda s: s["addr"])
        bb = bss[0]["addr"]
        bsz = bss[-1]["addr"] + bss[-1]["size"] - bb
    else:
        bb, bsz = db + len(dd), 0
    return cb, cd, db, dd, bb, bsz


# --------------------------------------------------------------------------
# build

def bcd(v: int) -> int:
    out, shift = 0, 0
    while True:
        out |= (v % 10) << shift
        v //= 10
        shift += 4
        if not v:
            return out


HEADER_NUMBER_MAX = 9999        # four BCD digits for each number of the version: the format is the loader's, not ours


def header_version(text: str) -> tuple:
    """two or three numbers as the header can hold them"""
    return tuple(min(int(x), HEADER_NUMBER_MAX) for x in (text.split(".") + ["0"])[:3])


def make_header(stage3_len: int, size: int, date: datetime.date, version=(0, 0, 1),
                vendor="MUNIX", model="MUNIX image", res=None) -> bytes:
    h = bytearray(HEADER_SIZE)
    struct.pack_into("<HBB", h, 0, bcd(date.year), bcd(date.day), bcd(date.month))
    struct.pack_into("<HHH", h, 4, *(bcd(v) for v in version))
    h[0x0A:0x10] = UNK6
    h[0x10:0x30] = vendor.encode()[:31].ljust(32, b"\0")
    h[0x30:0x50] = model.encode()[:31].ljust(32, b"\0")
    so = group_offset("stage")
    struct.pack_into("<I", h, so, 4)
    for i in range(3):
        struct.pack_into("<II", h, so + 4 + 8 * i, HEADER_SIZE, 0)
    struct.pack_into("<II", h, so + 4 + 8 * 3, HEADER_SIZE, stage3_len)
    struct.pack_into("<I", h, group_offset("unk"), 1)      # one (0, 0) entry, as in stock images
    if res:                                                 # entry 1: the resource store (offset, size)
        struct.pack_into("<III", h, group_offset("unk"), 2, 0, 0)
        struct.pack_into("<II", h, group_offset("unk") + 4 + 8, *res)
    struct.pack_into("<I", h, OFF_SIZE, size)
    h[OFF_MAGIC:OFF_MAGIC + 8] = MAGIC
    return bytes(h)


def make_stage3(code_pa, code, data_pa, data, bss_pa, bss_sz) -> bytes:
    table = 8 + NRECORDS * RECORD_WORDS * 4
    code_off = table
    data_off = (code_off + len(code) + 15) & ~15
    end_off = data_off + len(data)
    blob = bytearray(end_off)
    struct.pack_into("<II", blob, 0, STAGE3_BASE, NRECORDS)
    struct.pack_into("<8I", blob, 8, STAGE3_BASE + code_off, code_pa, len(code),
                     STAGE3_BASE + data_off, data_pa, len(data), bss_pa, bss_sz)
    for r in (1, 2):
        struct.pack_into("<8I", blob, 8 + r * 32, STAGE3_BASE + end_off, EMPTY_SCRATCH, 0,
                         STAGE3_BASE + end_off, EMPTY_SCRATCH, 0, EMPTY_SCRATCH, 0)
    blob[code_off:code_off + len(code)] = code
    blob[data_off:data_off + len(data)] = data
    return bytes(blob)


def make_store(resources) -> bytes:
    """the resource store for [(name, bytes)]: head, entries, blobs at 512-byte boundaries"""
    names = [n for n, _ in resources]
    if len(set(names)) != len(names):
        raise ValueError("resource names must be unique")
    for n in names:
        if not re.fullmatch(r"[A-Za-z0-9_.-]{1,15}", n):
            raise ValueError(f"resource name {n!r}: 1-15 characters A-Z a-z 0-9 _ . -")
    off = (RES_HEAD + RES_ENTRY * len(resources) + SECTOR - 1) & ~(SECTOR - 1)
    entries, blobs = b"", b""
    for n, data in resources:
        entries += struct.pack("<16sIIII", n.encode(), off + len(blobs), len(data), crc32_ieee(data), 0)
        blobs += data + bytes(-len(data) % SECTOR)
    store = bytearray(off) + blobs
    struct.pack_into("<IHHII", store, 0, RES_MAGIC, RES_VERSION, len(resources), len(store), 0)
    store[RES_HEAD:RES_HEAD + len(entries)] = entries
    return bytes(store)


def crc32_ieee(data: bytes) -> int:
    import zlib
    return zlib.crc32(data) & 0xFFFFFFFF


FW2_MIB, SEARCH_STEPS = 30, 16


def reaches_fw2(size: int) -> bool:
    """Does the loader's search from this image in the first slot come to the second slot?"""
    first = (size + 0x104000) >> 20
    return first <= FW2_MIB < first + SEARCH_STEPS


def build_image(stage3: bytes, date=None, resources=None, reach_fw2=False, **hdr) -> bytes:
    if date is None:
        sde = os.environ.get("SOURCE_DATE_EPOCH")
        date = (datetime.datetime.fromtimestamp(int(sde), datetime.timezone.utc).date()
                if sde else datetime.date.today())
    end = HEADER_SIZE + len(stage3)
    store = make_store(resources) if resources else b""
    res_off = (end + SECTOR - 1) & ~(SECTOR - 1)
    if store:
        end = res_off + len(store)
    size = (end + COPY_ALIGN - 1) & ~(COPY_ALIGN - 1)
    if reach_fw2:
        size = max(size, ((FW2_MIB - SEARCH_STEPS + 1) << 20) - 0x104000)
    total = (size + 0x104000) & ~0xFFFFF
    header = make_header(len(stage3), size, date, res=(res_off, len(store)) if store else None, **hdr)
    img = bytearray(total)
    img[0:HEADER_SIZE] = header
    img[HEADER_SIZE:HEADER_SIZE + len(stage3)] = stage3
    if store:
        img[res_off:res_off + len(store)] = store
    img[size:size + HEADER_SIZE] = header
    return bytes(img) + struct.pack("<I", rkcrc32(img))


# --------------------------------------------------------------------------
# verify

def in_any(a0, a1, ranges):
    return any(r0 <= a0 and a1 <= r1 for _, r0, r1 in ranges)


def verify(img: bytes, forbid_storage=False, data_ranges=None, storage_in=None, functions=None, first=None, code_at=STAGE3_BASE):
    """Return (errors, info lines). data_ranges (absolute addresses, from the
    ELF's $d mapping symbols) makes the storage check exact; without it the
    check is a heuristic and reports hits as info, not errors.
    An image with a first stage (its store holds MAIN_BLOBS) is checked twice: the main image as if the loader copied
    it, with data_ranges and functions; then the first stage, with first = (data_ranges, functions) of its own ELF."""
    errs, info = [], []
    blobs = {}
    if len(img) < 2 * HEADER_SIZE + 4:
        return ["file too small"], info
    hdr = img[:HEADER_SIZE]
    if hdr[OFF_MAGIC:OFF_MAGIC + 8] != MAGIC:
        errs.append("header magic 'RKnanoFW' missing at +0x1F8")
    size = struct.unpack_from("<I", hdr, OFF_SIZE)[0]
    info.append(f"header.size (copy offset) {size:#x}; from here the loader {'finds' if reaches_fw2(size) else 'does not find'} "
                "the second slot")
    if size % COPY_ALIGN:
        errs.append(f"header.size {size:#x} not 8 KiB aligned")
    if size + HEADER_SIZE > len(img) - 4:
        errs.append("header copy beyond end of file")
    elif img[size:size + HEADER_SIZE] != hdr:
        errs.append("header copy at header.size differs from the header")
    expect_total = ((size + 0x104000) & ~0xFFFFF) + 4
    if len(img) != expect_total:
        errs.append(f"file length {len(img):#x}, padding rule expects {expect_total:#x}")
    crc_stored = struct.unpack_from("<I", img, len(img) - 4)[0]
    crc = rkcrc32(img[:-4])
    info.append(f"RKCRC32 stored {crc_stored:#010x} computed {crc:#010x}")
    if crc != crc_stored:
        errs.append("RKCRC32 mismatch")
    if len(img) > SLOT_SIZE:
        errs.append(f"image {len(img):#x} larger than one firmware slot ({SLOT_SIZE:#x})")
    y, d, m = struct.unpack_from("<HBB", hdr, 0)
    vmaj, vmin, vrev = struct.unpack_from("<HHH", hdr, 4)
    info.append(f"date {y:04x}-{m:02x}-{d:02x}  version {vmaj:x}.{vmin:x}.{vrev:x}  "
                f"vendor {hdr[0x10:0x30].rstrip(bytes(1)).decode(errors='replace')!r}  "
                f"model {hdr[0x30:0x50].rstrip(bytes(1)).decode(errors='replace')!r}")
    so = group_offset("stage")
    scount = struct.unpack_from("<I", hdr, so)[0]
    s_off, s_len = struct.unpack_from("<II", hdr, 0x6C)
    info.append(f"stage count {scount}, stage[3] offset {s_off:#x} size {s_len:#x}")
    if scount < 4:
        errs.append("stage group count < 4: no stage[3]")
    if s_off < HEADER_SIZE or s_off + s_len > size:
        errs.append("stage[3] outside [header end, header.size)")
        return errs, info
    uo = group_offset("unk")
    if struct.unpack_from("<I", hdr, uo)[0] >= 2:          # the resource store (unk entry 1)
        r_off, r_len = struct.unpack_from("<II", hdr, uo + 12)
        if r_len:
            if r_off % SECTOR or r_off < s_off + s_len or r_off + r_len > size:
                errs.append(f"resource store {r_off:#x}+{r_len:#x} not sector-aligned after stage[3] and before "
                            "header.size")
            else:
                st_r = img[r_off:r_off + r_len]
                magic, ver, cnt, tot, _z = struct.unpack_from("<IHHII", st_r, 0)
                if magic != RES_MAGIC or ver != RES_VERSION or tot != r_len or RES_HEAD + RES_ENTRY * cnt > r_len:
                    errs.append("resource store: bad head")
                else:
                    for k in range(cnt):
                        nm, o, n, crc, _z = struct.unpack_from("<16sIIII", st_r, RES_HEAD + RES_ENTRY * k)
                        name = nm.rstrip(b"\0").decode(errors="replace")
                        if o % SECTOR or o + n > r_len:
                            errs.append(f"resource {name}: {o:#x}+{n:#x} outside the store or not sector-aligned")
                        elif crc32_ieee(st_r[o:o + n]) != crc:
                            errs.append(f"resource {name}: CRC mismatch")
                        else:
                            blobs[name] = st_r[o:o + n]
                            info.append(f"resource {name}: {n} bytes at store +{o:#x} (image {r_off + o:#x})")
    staged = all(b in blobs for b in MAIN_BLOBS)
    if staged:
        m_code, m_data = (blobs[b] for b in MAIN_BLOBS)
        m_at = (struct.unpack_from("<I", m_data, 4 * CODE_WORD)[0] if len(m_data) >= 64 else 0) or STAGE3_BASE
        if not STAGE3_BASE <= m_at < CODE_END or m_at & 0xFF:
            errs.append(f"main image: code at {m_at:#x}: the first stage refuses it")
        m_img = build_image(make_stage3(m_at, m_code, VECTORS, m_data, VECTORS + len(m_data), 0),
                            date=datetime.date(2026, 1, 1))
        m_errs, m_info = verify(m_img, forbid_storage, data_ranges, storage_in, functions, code_at=m_at)
        errs += [f"main image: {e}" for e in m_errs]
        info += [f"main image: {i.strip()}" for i in m_info if "record 0" in i or "vector table" in i or "SD/eMMC" in i]
        data_ranges, functions = first or (None, None)
        if first is None:
            storage_in = None
    elif any(b in blobs for b in MAIN_BLOBS):
        errs.append("resource store: main.code and main.data go together")
    st = img[s_off:s_off + s_len]
    if len(st) < 8:
        errs.append("stage[3] too short")
        return errs, info
    base, count = struct.unpack_from("<II", st, 0)
    info.append(f"stage3 base {base:#x}, {count} records")
    if count < NRECORDS:
        errs.append(f"stage3 has {count} records; the loader copies records 0..2, supply 3")
    if 8 + 32 * count > len(st):
        errs.append("stage3 record table exceeds the blob")
        return errs, info
    loaded = []
    sec0 = None
    for r in range(min(count, NRECORDS)):
        cva, cpa, csz, dva, dpa, dsz, bpa, bsz = struct.unpack_from("<8I", st, 8 + 32 * r)
        info.append(f"  record {r}: code va {cva:#x} pa {cpa:#x} sz {csz:#x} | data va {dva:#x} "
                    f"pa {dpa:#x} sz {dsz:#x} | bss pa {bpa:#x} sz {bsz:#x}")
        for what, va, sz in (("code", cva, csz), ("data", dva, dsz)):
            if sz and not (0 <= va - base and va - base + sz <= len(st)):
                errs.append(f"record {r} {what}: file range va {va:#x}+{sz:#x} outside stage3")
        for what, pa, sz in (("code", cpa, csz), ("data", dpa, dsz), ("bss", bpa, bsz)):
            if not sz:
                continue
            loaded.append((f"record {r} {what}", pa, pa + sz))
            if not in_any(pa, pa + sz, RAM):
                errs.append(f"record {r} {what} {pa:#x}-{pa + sz:#x} not inside one RAM block")
            for name, l0, l1 in LOADER_OWNED:
                if pa < l1 and l0 < pa + sz:
                    errs.append(f"record {r} {what} {pa:#x}-{pa + sz:#x} overlaps loader-owned "
                                f"{name} {l0:#x}-{l1:#x}")
        if r == 0:
            sec0 = (cva, cpa, csz, dva, dpa, dsz)
    loaded.sort(key=lambda t: t[1])
    for a, b in zip(loaded, loaded[1:]):
        if b[1] < a[2]:
            errs.append(f"{a[0]} and {b[0]} overlap")
    if sec0:
        cva, cpa, csz, dva, dpa, dsz = sec0
        want = FIRST_BASE if staged else code_at
        if cpa != want:
            errs.append(f"section 0 code at {cpa:#x}, expected {want:#x}")
        if dpa != VECTORS:
            errs.append(f"section 0 data at {dpa:#x}: the vector table must be at {VECTORS:#x}")
        if dsz < 8:
            errs.append("section 0 data too small for a vector table")
        else:
            sp, reset = struct.unpack_from("<II", st, dva - base)
            info.append(f"vector table at {dpa:#x}: SP {sp:#x}, reset {reset:#x}")
            if not (0x03000000 < sp <= 0x030A0000) or sp & 7:
                errs.append(f"initial SP {sp:#x} not 8-byte aligned inside RAM")
            if not reset & 1:
                errs.append(f"reset vector {reset:#x} is not a Thumb address")
            if not (cpa <= (reset & ~1) < cpa + csz):
                errs.append(f"reset vector {reset:#x} not inside section 0 code")
        if storage_in and csz:
            # storage image (T4 / M6): controller addresses may sit only in the literal pools of the storage
            # driver's own functions (name prefix), so no other code can reach the SD/eMMC registers
            code = st[cva - base:cva - base + csz]
            if data_ranges is None or functions is None:
                errs.append("--storage-in needs --elf (exact literal-pool and function check)")
            else:
                hits = [cpa + i for i in range(0, len(code) - 3, 4)
                        if STORAGE_MMIO[0] <= struct.unpack_from("<I", code, i)[0] < STORAGE_MMIO[1]
                        and any(a <= cpa + i and cpa + i + 4 <= b for a, b in data_ranges)]
                bad, owners = [], set()
                for h in hits:
                    f = next((n for a, b, n in functions if a <= h < b), None)
                    if f is None or not f.startswith(storage_in):
                        bad.append(f"{h:#x} ({f or 'no function'})")
                    else:
                        owners.add(f)
                if bad:
                    errs.append("SD/eMMC controller address outside the storage driver: " + ", ".join(bad[:8]))
                else:
                    info.append(f"SD/eMMC controller addresses only in {storage_in}* functions: "
                                + (", ".join(sorted(owners)) or "none"))
                dsect = st[dva - base:dva - base + dsz] if dsz else b""
                dh = [dpa + i for i in range(0, len(dsect) - 3, 4)
                      if STORAGE_MMIO[0] <= struct.unpack_from("<I", dsect, i)[0] < STORAGE_MMIO[1]]
                if dh:
                    errs.append("SD/eMMC controller address in initialised data at "
                                + ", ".join(hex(h) for h in dh[:8]))
        if forbid_storage and csz:
            code = st[cva - base:cva - base + csz]
            # literal pools are word aligned (Thumb LDR literal uses Align(PC, 4));
            # MOVW/MOVT-built addresses are not detected (limitation)
            hits = [cpa + i for i in range(0, len(code) - 3, 4)
                    if STORAGE_MMIO[0] <= struct.unpack_from("<I", code, i)[0] < STORAGE_MMIO[1]]
            if data_ranges is not None:
                hits = [h for h in hits if any(a <= h and h + 4 <= b for a, b in data_ranges)]
            where = ", ".join(hex(h) for h in hits[:8])
            if hits and data_ranges is not None:
                errs.append(f"SD/eMMC controller address in a literal pool/rodata at {where} (--forbid-storage)")
            elif hits:
                info.append(f"storage check (heuristic, no ELF): word(s) in the storage range at {where}; "
                            "rerun with --elf to classify code vs literal data")
            else:
                info.append("no SD/eMMC controller address in section 0 code"
                            + (" (literal pools from ELF mapping symbols)" if data_ranges is not None else ""))
    return errs, info


# --------------------------------------------------------------------------
# CLI

def read_first(path):
    """(data_ranges, functions) of the first stage's ELF, or None"""
    if not path:
        return None
    with open(path, "rb") as f:
        elf = f.read()
    return read_elf_data_ranges(elf), read_elf_functions(elf)


def cmd_build(a):
    with open(a.elf, "rb") as f:
        elf = f.read()
    entry, secs = read_elf_sections(elf)
    cb, cd, db, dd, bb, bsz = split_sections(secs)
    first, main_res = read_first(a.first_stage), []
    if a.first_stage:
        if not STAGE3_BASE <= cb < CODE_END or cb & 0xFF or db != VECTORS:
            print(f"mkimage: error: main image at {cb:#x} / {db:#x}: a first stage loads it to {STAGE3_BASE:#x} or above "
                  f"(256-byte aligned) / {VECTORS:#x}", file=sys.stderr)
            return 1
        if cb != STAGE3_BASE:                       # the first stage reads it there; the core never does
            if any(dd[4 * CODE_WORD:4 * CODE_WORD + 4]):
                print("mkimage: error: the vector table's reserved word 7 is in use", file=sys.stderr)
                return 1
            dd = dd[:4 * CODE_WORD] + struct.pack("<I", cb) + dd[4 * CODE_WORD + 4:]
        main_res = [(MAIN_BLOBS[0], cd), (MAIN_BLOBS[1], dd)]
        with open(a.first_stage, "rb") as f:
            _, secs = read_elf_sections(f.read())
        cb, cd, db, dd, bb, bsz = split_sections(secs, FIRST_BASE)
    stage3 = make_stage3(cb, cd, db, dd, bb, bsz)
    date = datetime.date.fromisoformat(a.date) if a.date else None
    version = header_version(a.version)
    if ".".join(map(str, version)) != a.version:
        print(f"mkimage: note: {a.version} stands in the image header as {'.'.join(map(str, version))}, which holds three numbers up to "
              f"{HEADER_NUMBER_MAX}; the firmware's code has the whole version (MUNIX_PRODUCT_VERSION)")
    resources = main_res
    for spec in a.res or []:
        name, _, path = spec.partition("=")
        with open(path, "rb") as f:
            resources.append((name, f.read()))
    try:
        img = build_image(stage3, date=date, resources=resources, reach_fw2=a.reach_fw2, version=version, vendor=a.vendor, model=a.model)
    except ValueError as e:
        print(f"mkimage: error: {e}", file=sys.stderr)
        return 1
    emb = read_elf_embedded(elf)
    errs, info = verify(img, a.forbid_storage, without(read_elf_data_ranges(elf), emb), a.storage_in,
                        read_elf_functions(elf), first)
    if emb:
        info.append("storage check skips the embedded core-B binaries: "
                    + ", ".join(f"{x:#x}-{y:#x}" for x, y in emb))
    if errs:
        for e in errs:
            print(f"mkimage: error: {e}", file=sys.stderr)
        return 1
    with open(a.out, "wb") as f:
        f.write(img)
    print(f"mkimage: wrote {a.out}: {len(img):#x} bytes; code {len(cd):#x} @ {cb:#x}, "
          f"data {len(dd):#x} @ {db:#x}, bss {bsz:#x} @ {bb:#x}")
    return 0


def cmd_info(a):
    with open(a.image, "rb") as f:
        img = f.read()
    ranges = funcs = None
    if a.elf:
        with open(a.elf, "rb") as f:
            blob = f.read()
        ranges = without(read_elf_data_ranges(blob), read_elf_embedded(blob))
        funcs = read_elf_functions(blob)
    errs, info = verify(img, a.forbid_storage, ranges, a.storage_in, funcs, read_first(a.first_stage))
    print(f"{a.image}: {len(img):#x} bytes")
    for line in info:
        print("  " + line)
    for e in errs:
        print("  ERROR: " + e)
    print("  verdict: " + ("OK, all loader constraints met" if not errs else f"{len(errs)} error(s)"))
    return 1 if errs else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="RKnanoFW image builder / checker")
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="ELF -> RKnanoFW image")
    b.add_argument("--elf", required=True)
    b.add_argument("--out", required=True)
    b.add_argument("--date", help="header date YYYY-MM-DD (default: SOURCE_DATE_EPOCH, else today)")
    b.add_argument("--version", default="0.0.1")
    b.add_argument("--vendor", default="MUNIX")
    b.add_argument("--model", default="MUNIX image")
    b.add_argument("--res", action="append", metavar="NAME=FILE",
                   help="a blob for the resource store (repeatable; specs architecture.md § 8.1)")
    b.add_argument("--reach-fw2", action="store_true",
                   help="a stated size large enough that the loader finds the second slot behind this image")
    b.add_argument("--forbid-storage", action="store_true",
                   help="fail if section 0 code contains an SD/eMMC controller address")
    b.add_argument("--storage-in", metavar="PREFIX",
                   help="storage image: SD/eMMC addresses allowed only in functions named PREFIX*")
    b.set_defaults(fn=cmd_build)
    i = sub.add_parser("info", aliases=["verify"], help="parse and check an image")
    i.add_argument("image")
    i.add_argument("--forbid-storage", action="store_true")
    i.add_argument("--elf", help="the ELF the image was built from (exact literal-pool storage check)")
    i.add_argument("--storage-in", metavar="PREFIX")
    for p in (b, i):
        p.add_argument("--first-stage", metavar="ELF",
                       help="the loader copies this program; it reads the main image (--elf) from the resource store")
    i.set_defaults(fn=cmd_info)
    a = ap.parse_args(argv)
    try:
        return a.fn(a)
    except (OSError, ValueError, struct.error) as e:
        print(f"mkimage: error: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
