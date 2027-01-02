# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""App container and loader (M10b): sdk/tools/mkapp.py on a real app ELF, services/apps on the host.

Builds tools/tests/data/reloc_app.c with the ARM toolchain against the SDK (crt0, app.ld), packs it with mkapp,
places it with the loader compiled for the host (ASan + UBSan), and checks every relocated pointer, the layout,
the zeroed areas and the start block; then the refusals (hash, magic, ABI, size, relocation, entry, stack) and
mkapp's own (MOVW / MOVT code, bad id or name). SHA-256 is checked against hashlib.
"""
import hashlib
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "sdk", "tools"))
import mkapp  # noqa: E402

ARM = "arm-none-eabi-gcc"
HOSTCC = shutil.which("cc") or shutil.which("gcc")
ARMFLAGS = ["-mcpu=cortex-m3", "-mthumb", "-Os", "-std=c11", "-ffreestanding", "-nostdlib", "-fno-common",
            "-ffunction-sections", "-fdata-sections", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]
SYS_ABI = mkapp.sdk_abi()
ARENA = 0x4000
HDR = 160


def ok_rc(out):
    return int(out.split()[1])


@unittest.skipUnless(shutil.which(ARM) and HOSTCC, "needs arm-none-eabi-gcc and a host C compiler")
class AppsHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="munix-apps-")
        cls.harness = os.path.join(cls.tmp, "test_app_loader")
        subprocess.run([HOSTCC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I" + os.path.join(ROOT, "services/apps/include"),
                        "-I" + os.path.join(ROOT, "sdk/include"),
                        os.path.join(ROOT, "services/apps/app_loader.c"), os.path.join(ROOT, "services/apps/sha256.c"),
                        os.path.join(ROOT, "tests/host/test_app_loader.c"), "-o", cls.harness], check=True)
        cls.elf = cls.arm_app(os.path.join(ROOT, "tools/tests/data/reloc_app.c"), "reloc")
        with open(cls.elf, "rb") as f:
            cls.elf_blob = f.read()
        cls.mapp = mkapp.build(cls.elf_blob, "Reloc test", "org.munix.test.reloc", "1.2.3", ["display"], 1024)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    @classmethod
    def arm_app(cls, src, name, extra=()):
        objs = []
        for s in (src, os.path.join(ROOT, "sdk/src/crt0.c"), os.path.join(ROOT, "sdk/src/libc.c")):
            o = os.path.join(cls.tmp, f"{name}-{os.path.basename(s)}.o")
            subprocess.run([ARM, *ARMFLAGS, *extra, "-I" + os.path.join(ROOT, "sdk/include"), "-c", s, "-o", o],
                           check=True)
            objs.append(o)
        elf = os.path.join(cls.tmp, name + ".elf")
        subprocess.run([ARM, "-mcpu=cortex-m3", "-mthumb", "-nostdlib", "-nostartfiles", "-Wl,--gc-sections",
                        "-Wl,--emit-relocs", "-Wl,--no-warn-rwx-segments", "-T", os.path.join(ROOT, "sdk/app.ld"),
                        *objs, "-o", elf], check=True)
        return elf

    def place(self, blob, arena=ARENA, abi=SYS_ABI, trusted=False):
        f = os.path.join(self.tmp, "in.mapp")
        o = os.path.join(self.tmp, "arena.bin")
        with open(f, "wb") as fh:
            fh.write(blob)
        r = subprocess.run([self.harness, "placet" if trusted else "place", f, str(arena), str(abi), o],
                           capture_output=True, text=True,
                           check=True)
        info = {}
        for line in r.stdout.splitlines()[1:]:
            k, *v = line.split()
            info[k] = [int(x) for x in v] if len(v) > 1 else int(v[0])
        with open(o, "rb") as fh:
            return ok_rc(r.stdout), info, fh.read()

    @staticmethod
    def rehash(blob):
        b = bytearray(blob)
        b[96:128] = hashlib.sha256(bytes(b[HDR:])).digest()
        return bytes(b)

    # ---- SHA-256 ------------------------------------------------------------------------------------------
    def test_sha256(self):
        rnd = random.Random(7)
        for n in (0, 1, 55, 56, 57, 63, 64, 65, 119, 120, 1000, 65536 + 17):
            data = bytes(rnd.randrange(256) for _ in range(n))
            p = os.path.join(self.tmp, "sha.bin")
            with open(p, "wb") as f:
                f.write(data)
            out = subprocess.run([self.harness, "sha", p], capture_output=True, text=True, check=True).stdout.strip()
            self.assertEqual(out, hashlib.sha256(data).hexdigest(), f"length {n}")

    # ---- a good app -----------------------------------------------------------------------------------------
    def test_layout_and_relocations(self):
        rc, info, mem = self.place(self.mapp)
        self.assertEqual(rc, 0)
        h = struct.unpack_from("<IHHIIIIIIIIII", self.mapp, 0)
        code_size, data_size, bss_size, stack_size, entry = h[7], h[8], h[9], h[10], h[11]
        self.assertEqual(info["code"], HDR)
        self.assertEqual(info["data"], HDR + code_size)
        self.assertEqual(info["entry"], HDR + entry)
        self.assertEqual(info["entry"] & 1, 1)
        bss_end = HDR + code_size + data_size + bss_size
        self.assertEqual(info["start"], (bss_end + 7) & ~7)
        self.assertEqual(info["stack"], ARENA - stack_size)
        self.assertEqual(info["stack_words"], stack_size // 4)
        self.assertEqual(info["region"], ARENA)
        sb = info["startsize"]                   # 32 bytes on the device; wider pointers on the host
        self.assertEqual(info["heap"], [info["start"] + sb, info["stack"] - info["start"] - sb])
        self.assertEqual(info["region_fields"], [0, ARENA])
        self.assertEqual(info["perms"], 1)
        self.assertEqual(info["abi"], SYS_ABI)

        _secs, syms = mkapp.read_elf(self.elf_blob)
        sym = {s["name"]: s["value"] for s in syms if s["name"]}
        base = info["base_lo32"]
        code, data = info["code"], info["data"]

        def word(off):
            return struct.unpack_from("<I", mem, off)[0]

        def at(name):                            # arena offset of a symbol
            v = sym[name]
            return data + v - 0x40000000 if v >= 0x40000000 else code + v

        def addr(v):                             # run-time address of a link-time value
            return (base + (data + v - 0x40000000 if v >= 0x40000000 else code + v)) & 0xFFFFFFFF

        self.assertEqual(word(at("code_ptr_in_rodata")), addr(sym["helper"]))
        self.assertEqual(sym["helper"] & 1, 1, "Thumb bit kept")
        self.assertEqual(word(at("data_ptr_in_rodata")), addr(sym["counter"]))
        self.assertEqual(word(at("code_ptr_in_data")), addr(sym["helper"]))
        self.assertEqual(word(at("data_ptr_in_data")), addr(sym["zeroed"] + 8))
        self.assertEqual(word(at("counter")), 5)
        g = word(at("greeting")) - base
        self.assertEqual(mem[g:g + 6], b"HELLO\0")
        # the bss (over the relocation words), heap and stack are zero; only the start block's fields are set
        tail = bytearray(mem[data + data_size:])
        st = info["start"] - (data + data_size)
        tail[st:st + sb] = b"\0" * sb
        self.assertEqual(bytes(tail), b"\0" * len(tail))

    def test_fits_exactly(self):
        h = struct.unpack_from("<IHHIIIIIIIIII", self.mapp, 0)
        sb = self.place(self.mapp)[1]["startsize"]
        need = (HDR + h[7] + h[8] + h[9] + 7 & ~7) + sb + h[10]
        need = max(need, len(self.mapp))
        self.assertEqual(self.place(self.mapp, need)[0], 0)
        self.assertEqual(self.place(self.mapp, need - 8)[0], -4)

    # ---- refusals -------------------------------------------------------------------------------------------
    def test_refusals(self):
        m = self.mapp
        flip = bytearray(m)
        flip[HDR + 5] ^= 1
        self.assertEqual(self.place(bytes(flip))[0], -3, "hash")
        # trusted (design review K5: the caller verified these bytes): no hash, the rest of the checks as before
        self.assertEqual(self.place(bytes(flip), trusted=True)[0], 0, "trusted: no hash")
        self.assertEqual(self.place(m[:-4], trusted=True)[0], -1, "trusted: still checked for size")
        bad = bytearray(m)
        bad[0] ^= 1
        self.assertEqual(self.place(bytes(bad))[0], -1, "magic")
        self.assertEqual(self.place(m[:-4])[0], -1, "truncated")
        self.assertEqual(self.place(m[:100])[0], -1, "shorter than a header")
        self.assertEqual(self.place(m, abi=0x00020000)[0], -2, "another major")
        self.assertEqual(self.place(m, abi=SYS_ABI - 1)[0], -2, "built for a newer minor")
        self.assertEqual(self.place(m, abi=SYS_ABI + 5)[0], 0, "an older minor runs")
        self.assertEqual(self.place(m, 512)[0], -4, "arena smaller than the file")

        def patched(off, fmt, v, hash_fix=True):
            b = bytearray(m)
            struct.pack_into(fmt, b, off, v)
            return self.rehash(bytes(b)) if hash_fix else bytes(b)
        code_size, data_size, nrel = struct.unpack_from("<II", m, 24) + (struct.unpack_from("<I", m, 44)[0],)
        rel0 = HDR + code_size + data_size
        self.assertGreater(nrel, 0)
        self.assertEqual(self.place(patched(rel0, "<I", code_size))[0], -5, "relocation past the code image")
        self.assertEqual(self.place(patched(rel0, "<I", 0x80000000 | data_size))[0], -5, "past the data image")
        self.assertEqual(self.place(patched(rel0, "<I", 2))[0], -5, "unaligned relocation")
        self.assertEqual(self.place(patched(40, "<I", 2, False))[0], -1, "entry without the Thumb bit")
        self.assertEqual(self.place(patched(40, "<I", code_size + 1, False))[0], -1, "entry outside the code")
        self.assertEqual(self.place(patched(36, "<I", 512, False))[0], -1, "stack below the minimum")
        self.assertEqual(self.place(patched(44, "<I", nrel + 1, False))[0], -1, "sizes disagree with the file")
        self.assertEqual(self.place(patched(4, "<H", 1, False))[0], -1, "container version")

    # ---- a module for the VM (container type 2) -------------------------------------------------------------------
    def check(self, blob, abi=SYS_ABI):
        f = os.path.join(self.tmp, "c.mapp")
        with open(f, "wb") as fh:
            fh.write(blob)
        r = subprocess.run([self.harness, "check", f, str(abi)], capture_output=True, text=True, check=True)
        lines = r.stdout.split("\n")
        return int(lines[0].split()[1]), {l.split()[0]: int(l.split()[1]) for l in lines[1:] if l.strip()}

    def test_wasm_container(self):
        module = b"\0asm\x01\0\0\0" + bytes([1, 4, 1, 0x60, 0, 0])          # one type, 14 bytes
        m = mkapp.build_wasm(module, "Mod", "org.munix.test.mod", "1.0.0", ["display"])
        self.assertEqual(struct.unpack_from("<HH", m, 4), (2, 2))              # version 2, type 2
        rc, info = self.check(m)
        self.assertEqual((rc, info["type"], info["entry"]), (0, 2, len(module)))
        self.assertEqual(m[160:160 + len(module)], module)
        self.assertEqual(len(m) - 160, 16, "padded to 4 bytes")
        bad = bytearray(m)
        bad[162] ^= 1
        self.assertEqual(self.check(bytes(bad))[0], -3, "hash")
        self.assertEqual(self.check(m, SYS_ABI - 1)[0], -2, "ABI")
        bad = bytearray(m)
        struct.pack_into("<I", bad, 40, 1)                                     # exact length below the padding
        self.assertEqual(self.check(self.rehash(bytes(bad)))[0], -1)
        self.assertEqual(self.place(m)[0], -1, "app_place runs native apps only")
        self.assertEqual(self.check(self.mapp)[0], 0, "a native app passes app_check too")
        with self.assertRaisesRegex(mkapp.AppError, "WebAssembly"):
            mkapp.build_wasm(b"\0asm\x02\0\0\0", "M", "org.munix.x")

    # ---- mkapp -----------------------------------------------------------------------------------------------
    def test_mkapp_rejects(self):
        elf = self.arm_app(os.path.join(ROOT, "tools/tests/data/reloc_app.c"), "pure", ("-mpure-code",))
        with open(elf, "rb") as f:
            blob = f.read()
        with self.assertRaisesRegex(mkapp.AppError, "relocation type"):
            mkapp.build(blob, "Pure", "org.munix.test.pure")
        for bad_id in ("hello", "Org.munix.x", "org.munix." + "x" * 30, "org..x"):
            with self.assertRaises(mkapp.AppError, msg=bad_id):
                mkapp.build(self.elf_blob, "X", bad_id)
        for bad_name in ("", "x" * 17, "caf\u00e9"):
            with self.assertRaises(mkapp.AppError, msg=repr(bad_name)):
                mkapp.build(self.elf_blob, bad_name, "org.munix.x")
        with self.assertRaisesRegex(mkapp.AppError, "permission"):
            mkapp.build(self.elf_blob, "X", "org.munix.x", perms=["network"])
        with self.assertRaisesRegex(mkapp.AppError, "stack"):
            mkapp.build(self.elf_blob, "X", "org.munix.x", stack=1000)

    def test_mkapp_damaged(self):
        """whatever is wrong with the file: AppError or a container, never another exception, never a part of it"""
        blob = self.elf_blob
        secs, _syms = mkapp.read_elf(blob)
        shoff, = struct.unpack_from("<I", blob, 32)
        text = next(s for s in secs if s["name"] == ".text")
        symtab = next(s for s in secs if s["type"] == mkapp.SHT_SYMTAB)

        def changed(at, fmt, v):
            b = bytearray(blob)
            struct.pack_into(fmt, b, at, v)
            return bytes(b)
        bad = [blob[:n] for n in (0, 4, 10, 40, 52, len(blob) // 2, len(blob) - 1)]
        bad += [changed(32, "<I", len(blob)), changed(46, "<H", 0), changed(48, "<H", 0xFFFF), changed(50, "<H", len(secs)),
                changed(shoff + 40 * text["index"], "<I", 0x7FFFFFFF), changed(shoff + 40 * text["index"] + 20, "<I", 0x7FFFFFF0),
                changed(shoff + 40 * symtab["index"] + 20, "<I", symtab["size"] - 1),
                changed(shoff + 40 * symtab["index"] + 24, "<I", 999)]
        for i, b in enumerate(bad):
            with self.assertRaises(mkapp.AppError, msg=i):
                mkapp.build(b, "X", "org.munix.x")
        rnd = random.Random(1)
        good = 0
        for _ in range(3000):
            b = bytearray(blob)
            for _ in range(rnd.randint(1, 3)):
                at = rnd.randrange(16, 52) if rnd.random() < 0.3 else shoff + rnd.randrange(40 * len(secs))
                b[at] = rnd.randrange(256)
            for make in (mkapp.build, mkapp.build_confined):
                try:
                    make(bytes(b), "X", "org.munix.x")
                    good += 1
                except mkapp.AppError:
                    pass
        self.assertGreater(good, 0)

    def test_mkapp_header(self):
        m = self.mapp
        (magic, ver, typ, abi, flags, perms, spare) = struct.unpack_from("<IHHIIII", m, 0)
        self.assertEqual((magic, ver, typ, abi, flags, perms, spare),
                         (0x5050414D, 2, 1, SYS_ABI, 0, 1, 0))
        self.assertEqual(m[48:80].rstrip(b"\0"), b"org.munix.test.reloc")
        self.assertEqual(m[80:96].rstrip(b"\0"), b"Reloc test")
        self.assertEqual(m[96:128], hashlib.sha256(m[HDR:]).digest())
        self.assertEqual(m[128:160].rstrip(b"\0"), b"1.2.3")
        self.assertEqual(mkapp.build(self.elf_blob, "Reloc test", "org.munix.test.reloc", "1.2.3", ["display"], 1024),
                         m, "reproducible")

    def test_mkapp_abi13_perms(self):
        m = mkapp.build(self.elf_blob, "All", "org.munix.test.all",
                        perms=["display", "input", "player", "music", "settings", "system"])
        self.assertEqual(struct.unpack_from("<IHHIIIIIIIIII", m, 0)[5], 0x3F)   # MAPP_P_DISPLAY .. MAPP_P_SYSTEM

    def test_mkapp_data_bss_gap(self):
        # .bss aligned past the end of .data: the gap goes into the data image as zeros, the bss follows it
        elf = self.arm_app(os.path.join(ROOT, "tools/tests/data/gap_app.c"), "gap")
        with open(elf, "rb") as f:
            blob = f.read()
        m = mkapp.build(blob, "Gap", "org.munix.test.gap")
        h = struct.unpack_from("<IHHIIIIIIIIII", m, 0)
        code_size, data_size, bss_size = h[7], h[8], h[9]
        self.assertEqual(data_size, 8)                          # 4 bytes of data + the 4-byte gap
        self.assertEqual(bss_size, 16)
        self.assertEqual(m[HDR + code_size + 4:HDR + code_size + 8], bytes(4))
        rc, info, _mem = self.place(m)
        self.assertEqual(rc, 0)

if __name__ == "__main__":
    unittest.main()
