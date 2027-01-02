#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) the MUNIX contributors
"""Build a MUNIX app container (.mapp) from an app ELF.

The ELF is linked by sdk/app.ld (code + rodata at 0, data + bss at 0x40000000) with --emit-relocs, so its
relocation sections are kept. Container (sdk/include/munix/mapp.h):

    struct mapp_header (160 bytes) | code image | data image | relocation words

Only absolute word relocations (R_ARM_ABS32, R_ARM_TARGET1) need the loader: each pointer word is rewritten to an
offset in its target image and listed with two flags (word in the data image? points into the data image?). PC-
relative relocations need nothing as long as they stay inside one image; one that crosses from code to data (or
back) cannot work once the images are placed apart, so it is an error, as is every other relocation type
(MOVW / MOVT absolute pairs, TLS, ...). The tool names the section and symbol that caused it.

Usage: mkapp.py APP.elf --name Hello --id org.munix.hello [--version 1.0.0] [--perms display,input]
                [--stack 2048] [--fullscreen] -o hello.mapp
       mkapp.py APP.wasm --wasm --name ... --id ... -o app.mapp      (a module for the VM: container type 2)
"""
import argparse
import hashlib
import os
import re
import struct
import sys

MAPP_MAGIC = 0x5050414D
MAPP_VERSION = 2
HEAD = "<IHHIIIIIIIIII32s16s32s32s"
MAPP_TYPE_APP = 1
MAPP_TYPE_WASM = 2
MAPP_TYPE_SERVICE = 3
MAPP_TYPE_CONFINED = 4
CONFINED_LOW = 256
DATA_LINK = 0x40000000
REL_IN_DATA, REL_TO_DATA = 0x80000000, 0x40000000
F_FULLSCREEN = 0x1
F_POOL = 0x2
PERMS = {"display": 0x1, "input": 0x2, "player": 0x4, "music": 0x8, "settings": 0x10, "system": 0x20, "font": 0x40, "data": 0x80}   # munix/mapp.h MAPP_P_*
STACK_MIN = 1024
ID_LEN, NAME_LEN = 32, 16
IMAGE_MAX = 0x40000                          # per image, as sdk/app.ld

SHT_NULL, SHT_SYMTAB, SHT_REL, SHT_RELA, SHT_NOBITS = 0, 2, 9, 4, 8
SHF_ALLOC = 0x2
SHN_UNDEF = 0
R_ABS = {2: "R_ARM_ABS32", 38: "R_ARM_TARGET1"}
R_PCREL = {3: "R_ARM_REL32", 10: "R_ARM_THM_CALL", 11: "R_ARM_THM_PC8", 30: "R_ARM_THM_JUMP24",
           51: "R_ARM_THM_JUMP19", 54: "R_ARM_THM_PC12", 102: "R_ARM_THM_JUMP11", 103: "R_ARM_THM_JUMP8"}
R_IGNORE = {0: "R_ARM_NONE", 40: "R_ARM_V4BX"}


class AppError(Exception):
    pass


def sdk_abi() -> int:
    """SYS_ABI_VERSION from the SDK's sysno.h next to this tool."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "include", "munix", "sysno.h")
    with open(path, encoding="utf-8") as f:
        m = re.search(r"#define\s+SYS_ABI_VERSION\s+(0x[0-9A-Fa-f]+)u?", f.read())
    if not m:
        raise AppError(f"no SYS_ABI_VERSION in {path}")
    return int(m.group(1), 16)


def read_elf(blob: bytes):
    """(sections, symbols). Everything the file says about itself is held against its length: AppError, never a part."""
    if len(blob) < 52 or blob[:4] != b"\x7fELF" or blob[4] != 1 or blob[5] != 1:
        raise AppError("not a 32-bit little-endian ELF")
    (_t, machine, _v, _e, _ph, shoff, _f, _eh, _phes, _phn, shentsize, shnum, shstrndx) = \
        struct.unpack_from("<HHIIIIIHHHHHH", blob, 16)
    if machine != 40:
        raise AppError("not an ARM ELF")
    if shentsize != 40 or not shoff or shoff + shnum * 40 > len(blob):
        raise AppError("damaged ELF: its section table is not inside the file")
    if shstrndx >= shnum:
        raise AppError("damaged ELF: no section names")
    raw = [struct.unpack_from("<IIIIIIIIII", blob, shoff + i * shentsize) for i in range(shnum)]
    shstr = raw[shstrndx]

    def cstr(start):
        end = blob.find(b"\0", start)
        if start >= len(blob) or end < 0:
            raise AppError("damaged ELF: a name outside the file")
        return blob[start:end].decode("utf-8", "replace")

    secs = []
    for i, (nm, typ, flags, addr, off, size, link, info, _al, _es) in enumerate(raw):
        if typ not in (SHT_NULL, SHT_NOBITS) and off + size > len(blob):
            raise AppError(f"damaged ELF: section {i} runs past the end of the file")
        secs.append({"index": i, "name": cstr(shstr[4] + nm), "type": typ, "flags": flags, "addr": addr,
                     "size": size, "link": link, "info": info,
                     "data": blob[off:off + size] if typ != SHT_NOBITS else b""})
    syms = []
    for s in secs:
        if s["type"] == SHT_SYMTAB:
            if s["link"] >= shnum or s["size"] % 16:
                raise AppError("damaged ELF: its symbol table")
            stoff = raw[s["link"]][4]
            for k in range(s["size"] // 16):
                nm, value, _size, _info, _other, shndx = struct.unpack_from("<IIIBBH", s["data"], k * 16)
                syms.append({"name": cstr(stoff + nm), "value": value, "shndx": shndx})
            break
    return secs, syms


VERSION = re.compile(r"([0-9]+)\.([0-9]+)(?:\.([0-9]+))?((?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?)")
VERSION_MAX = 31


def version_text(v: str) -> str:
    """a version as it is kept and shown (D-052): 1.2 is 1.2.0, 1.2-beta is 1.2.0-beta; the numbers may have any size"""
    m = VERSION.fullmatch(v)
    if not m:
        raise AppError(f"version {v!r}: want two or three numbers, such as 1.2 or 1.2.0, and -beta or the like if you wish")
    out = f"{m[1]}.{m[2]}.{m[3] or '0'}{m[4]}"
    if len(out) > VERSION_MAX:
        raise AppError(f"version {out!r} has {len(out)} characters, at most {VERSION_MAX}")
    return out


def build(blob: bytes, name: str, app_id: str, version: str = "1.0.0", perms=(), stack: int = 2048,
          fullscreen: bool = False, abi: int | None = None, service: bool = False, pool: bool = False) -> bytes:
    abi = sdk_abi() if abi is None else abi
    if service and (perms or fullscreen or pool):
        raise AppError("a service has no permissions and no screen of its own: it reaches its host only")
    if not re.fullmatch(r"[a-z][a-z0-9_-]*(\.[a-z0-9_-]+)+", app_id) or len(app_id) > ID_LEN:
        raise AppError(f"id {app_id!r}: want a reverse-DNS name (a-z 0-9 _ -, dotted), at most {ID_LEN} bytes")
    if not name or len(name.encode()) > NAME_LEN or not name.isascii() or not name.isprintable():
        raise AppError(f"name {name!r}: want 1-{NAME_LEN} printable ASCII characters")
    pbits = 0
    for p in perms:
        if p not in PERMS:
            raise AppError(f"unknown permission {p!r} (known: {', '.join(PERMS)})")
        pbits |= PERMS[p]
    if stack < STACK_MIN or stack % 8:
        raise AppError(f"stack {stack}: a multiple of 8, at least {STACK_MIN}")

    secs, syms = read_elf(blob)
    by_name = {s["name"]: s for s in secs}
    for s in secs:
        if s["flags"] & SHF_ALLOC and s["size"] and s["name"] not in (".text", ".data", ".bss"):
            raise AppError(f"allocated section {s['name']} outside .text / .data / .bss (link with sdk/app.ld)")
    text, data, bss = by_name.get(".text"), by_name.get(".data"), by_name.get(".bss")
    if not text or text["addr"] != 0:
        raise AppError(".text must exist and be linked at 0")
    if data and data["size"] and data["addr"] != DATA_LINK:
        raise AppError(f".data must be linked at {DATA_LINK:#x}")
    data_size = data["size"] if data else 0
    bss_size = bss["size"] if bss else 0
    gap = bss["addr"] - (DATA_LINK + data_size) if bss and bss_size else 0
    if not 0 <= gap < 8:                        # .bss may start up to 7 bytes on, at its own alignment
        raise AppError(".bss must follow .data")
    code = bytearray(text["data"])
    dimg = bytearray(data["data"] if data else b"") + bytes(gap)   # the gap travels as zero data
    data_size += gap
    if len(code) > IMAGE_MAX or data_size + bss_size > IMAGE_MAX:
        raise AppError(f"too big: code {len(code)}, data + bss {data_size + bss_size} (at most {IMAGE_MAX} each)")

    def image_of(shndx):
        if shndx == text["index"]:
            return "code"
        if (data and shndx == data["index"]) or (bss and shndx == bss["index"]):
            return "data"
        return None

    rels = []
    for rs in secs:
        if rs["type"] == SHT_RELA:
            raise AppError(f"{rs['name']}: RELA relocations are not expected for ARM")
        if rs["type"] != SHT_REL:
            continue
        if rs["info"] >= len(secs) or rs["size"] % 8:
            raise AppError(f"damaged ELF: {rs['name']}")
        target = secs[rs["info"]]
        where = image_of(target["index"])
        if where is None:
            continue                            # relocations of sections that are not loaded (debug info)
        img = code if where == "code" else dimg
        base = 0 if where == "code" else DATA_LINK
        for k in range(rs["size"] // 8):
            r_off, r_info = struct.unpack_from("<II", rs["data"], k * 8)
            rtype, symi = r_info & 0xFF, r_info >> 8
            sym = syms[symi] if symi < len(syms) else {"name": "?", "shndx": SHN_UNDEF, "value": 0}
            what = f"{target['name']}+{r_off - target['addr']:#x} -> {sym['name'] or 'section'}"
            if rtype in R_IGNORE:
                continue
            to = image_of(sym["shndx"])
            if rtype in R_PCREL:
                if to != where:
                    raise AppError(f"{R_PCREL[rtype]} across images ({what}): code and data load apart")
                continue
            if rtype not in R_ABS:
                raise AppError(f"relocation type {rtype} not supported ({what}); only ABS32 and in-image "
                               "PC-relative relocations are (build without -mpure-code / -mslow-flash-data)")
            if to is None:
                raise AppError(f"{R_ABS[rtype]} to an absolute or undefined symbol ({what})")
            off = r_off - base
            if off & 3 or off < 0 or off + 4 > len(img):
                raise AppError(f"unaligned or out-of-range relocation ({what})")
            v = struct.unpack_from("<I", img, off)[0]
            if to == "data":
                if not DATA_LINK <= v <= DATA_LINK + data_size + bss_size:
                    raise AppError(f"data pointer {v:#x} outside the data image ({what})")
                struct.pack_into("<I", img, off, v - DATA_LINK)
            elif v > len(code) + 1:
                raise AppError(f"code pointer {v:#x} outside the code image ({what})")
            rels.append((REL_IN_DATA if where == "data" else 0) | (REL_TO_DATA if to == "data" else 0) | off)

    entry = [s for s in syms if s["name"] == "_start"]
    if not entry or image_of(entry[0]["shndx"]) != "code":
        raise AppError("no _start in .text (link sdk/src/crt0.c)")
    eoff = entry[0]["value"]
    if not eoff & 1 or (eoff & ~1) >= len(code):
        raise AppError(f"_start at {eoff:#x} is not a Thumb function inside the code image")
    while len(code) % 4:
        code.append(0)
    while len(dimg) % 4:
        dimg.append(0)
    bss_size = (bss_size + 3) & ~3
    body = bytes(code) + bytes(dimg) + b"".join(struct.pack("<I", r) for r in sorted(rels))
    hdr = struct.pack(HEAD, MAPP_MAGIC, MAPP_VERSION, MAPP_TYPE_SERVICE if service else MAPP_TYPE_APP, abi,
                      (F_FULLSCREEN if fullscreen else 0) | (F_POOL if pool else 0), pbits, 0, len(code), len(dimg),
                      bss_size, stack, eoff, len(rels), app_id.encode(), name.encode(), hashlib.sha256(body).digest(), version_text(version).encode())
    assert len(hdr) == 160
    return hdr + body


def build_confined(blob: bytes, name: str, app_id: str, version: str = "1.0.0", perms=(), stack: int = 4096,
                   fullscreen: bool = False, code_bits: int = 15, data_bits: int = 16, abi: int | None = None) -> bytes:
    """An app made by confine.py, linked by confined.ld (container type 4). The player checks the code; what is checked here
    only gives a better message."""
    secs, syms = read_elf(blob)
    by_name = {s["name"]: s for s in secs}
    text, data, bss = by_name.get(".text"), by_name.get(".data"), by_name.get(".bss")
    for s in secs:
        if s["flags"] & SHF_ALLOC and s["size"] and s["name"] not in (".text", ".data", ".bss"):
            raise AppError(f"allocated section {s['name']} outside .text / .data / .bss (link with sdk/confined.ld)")
    link = DATA_LINK + CONFINED_LOW
    if not text or text["addr"] != 0 or len(text["data"]) % 16:
        raise AppError(".text must be linked at 0 and end on a multiple of 16")
    dimg = bytearray(data["data"] if data and data["size"] else b"")
    dimg += bytes(-len(dimg) % 4)
    bss_size = 0
    if bss and bss["size"]:
        gap = bss["addr"] - link - len(dimg)
        if not 0 <= gap < 64:
            raise AppError(".bss must follow .data")
        dimg += bytes(gap)
        bss_size = (bss["size"] + 3) & ~3
    code = bytes(text["data"])
    stack = max(stack, (len(code) // 16 + 64 + 7) & ~7)      # the kernel checks in it, beside the start block (appsafe.c)
    need = CONFINED_LOW + len(dimg) + bss_size + 48 + stack
    if len(code) > 1 << code_bits or need > 1 << data_bits:
        raise AppError(f"too big for a confined app: code {len(code)} of {1 << code_bits} B, data, bss and stack {need} of {1 << data_bits} B")
    rels = []
    for rs in secs:
        if rs["type"] != SHT_REL or not data or rs["info"] != data["index"]:
            continue
        for i in range(rs["size"] // 8):
            r_off, r_info = struct.unpack_from("<II", rs["data"], i * 8)
            if r_info >> 8 >= len(syms):
                raise AppError(f"damaged ELF: {rs['name']}")
            sym = syms[r_info >> 8]
            if (r_info & 0xFF) in R_IGNORE:
                continue
            if (r_info & 0xFF) not in R_ABS or r_off & 3:
                raise AppError(f"relocation type {r_info & 0xFF} in .data not supported ({sym['name']})")
            off = r_off - link
            if off < 0 or off + 4 > len(dimg):
                raise AppError(f"out-of-range relocation in .data ({sym['name']})")
            v = struct.unpack_from("<I", dimg, off)[0]
            to_data = sym["shndx"] != text["index"]
            struct.pack_into("<I", dimg, off, v - (DATA_LINK if to_data else 0) & 0xFFFFFFFF)
            rels.append(REL_IN_DATA | (REL_TO_DATA if to_data else 0) | off)
    entry = [s for s in syms if s["name"] == "_start"]
    if not entry or entry[0]["shndx"] != text["index"] or entry[0]["value"] & 15 != 1:
        raise AppError("no _start in .text (link sdk/src/crt0.c)")
    body = code + bytes(dimg) + b"".join(struct.pack("<I", r) for r in sorted(rels))
    pbits = 0
    for p in perms:
        if p not in PERMS:
            raise AppError(f"unknown permission {p!r} (known: {', '.join(PERMS)})")
        pbits |= PERMS[p]
    return struct.pack(HEAD, MAPP_MAGIC, MAPP_VERSION, MAPP_TYPE_CONFINED, sdk_abi() if abi is None else abi,
                       (F_FULLSCREEN if fullscreen else 0) | code_bits << 8 | data_bits << 16, pbits, 0, len(code),
                       len(dimg), bss_size, stack, entry[0]["value"], len(rels), app_id.encode(), name.encode(),
                       hashlib.sha256(body).digest(), version_text(version).encode()) + body


def wasm_need(blob: bytes, heap: int) -> int:
    """The bytes of its memory a module uses: up to its __heap_base (wasm-ld --export=__heap_base), the VM's start block,
    and `heap` more. 0 (whole pages) when it doesn't say where its heap begins."""
    at, base, glob = 8, None, []

    def leb(p, signed=False):
        v = s = 0
        while True:
            b = blob[p]
            v |= (b & 0x7F) << s
            s += 7
            p += 1
            if not b & 0x80:
                return (v - (1 << s) if signed and b & 0x40 else v), p
    try:
        while at < len(blob):
            sec = blob[at]
            n, at = leb(at + 1)
            end, p = at + n, at
            if sec == 6:                        # globals, as wasm-ld writes them: i32.const
                k, p = leb(p)
                for _ in range(k):
                    op, p = blob[p + 2], p + 3
                    if op not in (0x41, 0x42):
                        return 0
                    v, p = leb(p, True)
                    glob.append(v)
                    p += 1
            elif sec == 7:
                k, p = leb(p)
                for _ in range(k):
                    ln, p = leb(p)
                    nm, kind = blob[p:p + ln], blob[p + ln]
                    idx, p = leb(p + ln + 1)
                    if nm == b"__heap_base" and kind == 3:
                        base = idx
            at = end
    except IndexError:
        return 0
    if base is None or base >= len(glob) or glob[base] <= 0:
        return 0
    return ((glob[base] + 7 & ~7) + 40 + heap + 7) & ~7


def build_wasm(blob: bytes, name: str, app_id: str, version: str = "1.0.0", perms=(), fullscreen: bool = False,
               abi: int | None = None, heap: int = 0) -> bytes:
    """A WebAssembly module for the VM (container type 2): the module itself, checked only for its header here (the
    VM checks the rest as it runs it)."""
    abi = sdk_abi() if abi is None else abi
    if blob[:8] != b"\0asm\x01\0\0\0":
        raise AppError("not a WebAssembly 1.0 module")
    if not re.fullmatch(r"[a-z][a-z0-9_-]*(\.[a-z0-9_-]+)+", app_id) or len(app_id) > ID_LEN:
        raise AppError(f"id {app_id!r}: want a reverse-DNS name (a-z 0-9 _ -, dotted), at most {ID_LEN} bytes")
    if not name or len(name.encode()) > NAME_LEN or not name.isascii() or not name.isprintable():
        raise AppError(f"name {name!r}: want 1-{NAME_LEN} printable ASCII characters")
    pbits = 0
    for p in perms:
        if p not in PERMS:
            raise AppError(f"unknown permission {p!r} (known: {', '.join(PERMS)})")
        pbits |= PERMS[p]
    if len(blob) > IMAGE_MAX:
        raise AppError(f"too big: {len(blob)} bytes (at most {IMAGE_MAX})")
    body = blob + b"\0" * (-len(blob) % 4)
    hdr = struct.pack(HEAD, MAPP_MAGIC, MAPP_VERSION, MAPP_TYPE_WASM, abi,
                      F_FULLSCREEN if fullscreen else 0, pbits, 0, len(body), 0, wasm_need(blob, heap), STACK_MIN,
                      len(blob), 0, app_id.encode(), name.encode(), hashlib.sha256(body).digest(), version_text(version).encode())
    return hdr + body


def main(argv=None):
    ap = argparse.ArgumentParser(description="ELF -> MUNIX app container (.mapp)")
    ap.add_argument("elf")
    ap.add_argument("--name", required=True, help=f"shown in the launcher, 1-{NAME_LEN} characters")
    ap.add_argument("--id", required=True, help="reverse-DNS app id, e.g. org.example.hello")
    ap.add_argument("--version", default="1.0.0")
    ap.add_argument("--perms", default="", help="comma-separated: " + ", ".join(PERMS))
    ap.add_argument("--stack", type=int, default=2048, help="stack bytes")
    ap.add_argument("--fullscreen", action="store_true")
    ap.add_argument("--pool", action="store_true",
                    help="the rest of the arena is no heap but a pool: memory by sys_mem_get(), which can go back")
    ap.add_argument("--wasm", action="store_true", help="the input is a WebAssembly module for the VM (type 2)")
    ap.add_argument("--heap", type=int, default=0,
                    help="--wasm: bytes behind __heap_base the module uses; the rest of its page isn't there")
    ap.add_argument("--confined", action="store_true", help="made by confine.py, linked by confined.ld (type 4)")
    ap.add_argument("--code-bits", type=int, default=15, help="--confined: its code window is 2^n bytes, as confine.py was told")
    ap.add_argument("--data-bits", type=int, default=15, help="--confined: the same for its data")
    ap.add_argument("--service", action="store_true",
                    help="a service of the system, loaded on demand (type 3; no permissions, not fullscreen)")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args(argv)
    with open(a.elf, "rb") as f:
        blob = f.read()
    try:
        perms = [p for p in a.perms.split(",") if p]
        if a.wasm:
            out = build_wasm(blob, a.name, a.id, a.version, perms, a.fullscreen, heap=a.heap)
        elif a.confined:
            out = build_confined(blob, a.name, a.id, a.version, perms, a.stack, a.fullscreen, a.code_bits, a.data_bits)
        else:
            out = build(blob, a.name, a.id, a.version, perms, a.stack, a.fullscreen, service=a.service, pool=a.pool)
    except AppError as e:
        print(f"mkapp: {a.elf}: {e}", file=sys.stderr)
        return 1
    with open(a.out, "wb") as f:
        f.write(out)
    code, data, bss, stack, entry, nrel = struct.unpack_from("<6I", out, 24)
    if a.wasm:
        print(f"mkapp: {a.out}: WebAssembly module {entry} B, memory {bss or 'whole pages'}")
    else:
        print(f"mkapp: {a.out}: code {code} B, data {data} B, bss {bss} B, stack {stack} B, {nrel} relocations")
    return 0


if __name__ == "__main__":
    sys.exit(main())
