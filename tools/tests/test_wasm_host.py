# SPDX-License-Identifier: MIT
# Copyright (c) the MUNIX contributors
"""The WebAssembly interpreter (apps/wasmvm/wasm.c, M11b) on the host, under ASan + UBSan.

tools/tests/data/wasm_ops.c is built twice: natively (the reference) and with clang for wasm32 (MVP features
only). Every exported function must return the same value through the interpreter as natively. Then the traps
(division by zero, overflow, out-of-bounds loads and stores, unreachable, deep recursion, a null and a mistyped
function pointer), memory.grow / size, floats refused, and a few thousand mutated modules, which may fail to load
or trap but must never make the interpreter touch memory outside its own (the sanitizers would stop it).
"""
import os
import random
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HOSTCC = shutil.which("cc") or shutil.which("gcc")
CLANG = shutil.which("clang")
WASMLD = shutil.which("wasm-ld")
OPS = os.path.join(ROOT, "tools/tests/data/wasm_ops.c")

# (function, args, result bits): args are i32 unless the function takes i64
CASES = [
    ("fib", [0], 32), ("fib", [1], 32), ("fib", [15], 32),
    ("mul64", [123456789123, -987654321], 64), ("mul64", [-5, 7], 64),
    ("div64", [-1000000000007, 13], 64), ("div64", [77, 0], 64), ("div64", [-(2 ** 63), -1 + 2], 64),
    ("udiv32", [4000000000, 7], 32), ("udiv32", [5, 0], 32),
    ("bits", [0], 32), ("bits", [1], 32), ("bits", [0x80000000], 32), ("bits", [0x0F0F00F0], 32),
    ("bits64", [0], 64), ("bits64", [0x00F0000000000F00], 64), ("bits64", [2 ** 64 - 1], 64),
    ("sext", [0x1F0], 32), ("sext", [0x7FFF8080], 32), ("sext", [-200], 32),
    *[("sw", [i], 32) for i in range(-1, 12)],
    ("mem", [3], 32), ("mem", [-77], 32),
    ("glob", [4], 32),
    ("indirect", [0, 5], 32), ("indirect", [1, 9], 32), ("indirect", [2, -3], 32),
    ("loops", [0], 32), ("loops", [50], 32), ("loops", [400], 32),
    ("pick", [3, 9], 32), ("pick", [-4, -9], 32),
    ("shifts64", [-123456789012345, 13], 64), ("shifts64", [0x7123456789ABCDEF, 77], 64),
    ("rot", [0x80000001, 1], 32), ("rot", [0x12345678, 36], 32),
]
I64_ARGS = {"mul64", "div64", "bits64", "shifts64"}


def mask(v, bits):
    return v & ((1 << bits) - 1)


@unittest.skipUnless(HOSTCC and CLANG and WASMLD, "needs a host C compiler, clang and wasm-ld")
class WasmHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="munix-wasm-")
        cls.exe = os.path.join(cls.tmp, "test_wasm")
        subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I" + os.path.join(ROOT, "apps/wasmvm"),
                        os.path.join(ROOT, "apps/wasmvm/wasm.c"), os.path.join(ROOT, "tests/host/test_wasm.c"),
                        "-o", cls.exe], check=True)
        cls.wasm = cls.build_wasm(OPS, "ops")
        # the native reference: the same file and a driver that calls each case
        drv = os.path.join(cls.tmp, "drv.c")
        with open(drv, "w") as f:
            f.write('#include <stdio.h>\n#include <stdint.h>\n#include "' + OPS + '"\nint main(void){\n')
            for fn, args, bits in CASES:
                a = ", ".join(f"(int64_t){x}LL" if fn in I64_ARGS else f"(int32_t){mask(x, 32)}U" for x in args)
                f.write(f'printf("%llu\\n",(unsigned long long)(uint{bits}_t){fn}({a}));\n')
            f.write("return 0;}\n")
        ref = os.path.join(cls.tmp, "ref")
        subprocess.run([HOSTCC, "-std=gnu11", "-O1", "-fwrapv", "-w", drv, "-o", ref], check=True)
        out = subprocess.run([ref], capture_output=True, text=True, check=True).stdout.split()
        cls.expected = [int(x) for x in out]

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    @classmethod
    def build_wasm(cls, src, name, extra=()):
        obj = os.path.join(cls.tmp, name + ".o")
        out = os.path.join(cls.tmp, name + ".wasm")
        subprocess.run([CLANG, "--target=wasm32", "-mcpu=mvp", "-O2", "-nostdlib", "-ffreestanding", *extra,
                        "-c", src, "-o", obj], check=True)
        subprocess.run([WASMLD, "--no-entry", "-z", "stack-size=16384", "--initial-memory=65536",
                        "--max-memory=131072", obj, "-o", out], check=True)
        return out

    def call(self, fn, args, wasm=None):
        a = [str(x if fn in I64_ARGS else mask(x, 32)) for x in args]
        r = subprocess.run([self.exe, wasm or self.wasm, fn, *a], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.split()

    def test_results_match_native(self):
        for (fn, args, bits), want in zip(CASES, self.expected):
            out = self.call(fn, args)
            self.assertEqual(out[0], "ok", f"{fn}{args}: {out}")
            self.assertEqual(mask(int(out[1]), bits), want, f"{fn}{args}")

    def test_traps(self):
        cases = [("t_div0", [5, 0], "-22"), ("t_ovf", [-2 ** 31, -1], "-23"), ("t_oob", [65536 - 2], "-21"),
                 ("t_oob", [0xFFFFFFF0], "-21"), ("t_oob_w", [70000], "-21"), ("t_unreach", [], "-20"),
                 ("t_deep", [1], "-24"), ("t_null", [1], "-25"), ("t_sig", [], "-26")]
        for fn, args, code in cases:
            out = self.call(fn, args)
            self.assertEqual(out[:2], ["err", code], f"{fn}: {out}")
        self.assertEqual(self.call("t_oob", [65536 - 4]), ["ok", "0"])     # the last word is still inside

    def test_budget(self):
        """a number of instructions: counted exactly, and never taken for "no limit" when it is used up (also at whole 2^20)"""
        def run(fuel, arg):
            r = subprocess.run([self.exe, self.wasm, "fib", str(arg)], capture_output=True, text=True, timeout=120,
                               env=dict(os.environ, WASM_FUEL=str(fuel)))
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            w = r.stdout.split()
            return int(w[1]), int(w[3]), w[4:6]
        for arg, least in ((10, 1000), (26, 3 << 20)):
            steps, left, end = run(0, arg)                       # no limit
            self.assertGreater(steps, least)
            self.assertEqual((left, end[0]), (0, "ok"))
            self.assertEqual(run(steps + 1, arg), (steps, 1, end))
            for fuel in (1, steps // 2, steps, *((1 << 20, 2 << 20, (1 << 20) + 1) if arg == 26 else ())):
                self.assertEqual(run(fuel, arg), (fuel, 0, ["err", "-30"]), fuel)

    def test_work_area(self):
        """every size of the work area: the module loads and gives its results, or is refused as too big; nothing between"""
        seen = set()
        for n in list(range(4080, 4120)) + list(range(4120, 9000, 97)) + [20480, 65536]:
            r = subprocess.run([self.exe, self.wasm, "fib", "12"], capture_output=True, text=True, timeout=60,
                               env=dict(os.environ, WASM_WORK=str(n)))
            self.assertEqual(r.returncode, 0, f"{n}: {r.stdout}{r.stderr}")
            out = r.stdout.split()
            self.assertIn(out[:2], (["ok", "144"], ["load", "-4"]), f"{n}: {out}")
            self.assertFalse(out[0] == "load" and "ok" in seen, f"{n}: refused, a smaller one was enough")
            seen.add(out[0])
        self.assertEqual(seen, {"ok", "load"})

    LOANS = """
#define IMP(n) __attribute__((import_module("munix"), import_name(n)))
IMP("lend") int lend(unsigned at, unsigned n); IMP("take") void take(void);
#define X(n) __attribute__((export_name(n)))
#define AT 0x3020000u
X("sum") int sum(int n) { volatile unsigned char *p = (void *)lend(AT, 1024); int s = 0; for (int i = 0; i < n; i++) p[i] = i;
                   for (int i = 0; i < n; i++) s += p[i]; return s; }
X("edge") int edge(int off) { lend(AT, 1024); return *(volatile int *)(AT + off); }
X("gone") int gone(void) { lend(AT, 1024); *(volatile int *)AT = 5; take(); return *(volatile int *)AT; }
X("own") int own(int off) { return *(volatile int *)off; }
X("pages") int pages(int n) { return n < 0 ? __builtin_wasm_memory_size(0) : __builtin_wasm_memory_grow(0, n); }
"""

    def test_lent_memory(self):
        """a piece the host lends, at its own address: whole, nothing around it, nothing once it is taken back"""
        w = self.build_wasm(self.LOANS_SRC(), "loans", ("-Wno-int-to-pointer-cast",))
        self.assertEqual(self.call("sum", [1024], w), ["ok", str(sum(i & 255 for i in range(1024)))])
        self.assertEqual(self.call("sum", [1025], w)[:2], ["err", "-21"])
        for off, ok in ((0, 1), (1020, 1), (1021, 0), (1024, 0), (-1, 0), (-4, 0)):
            self.assertEqual(self.call("edge", [off], w)[0], "ok" if ok else "err", off)
        self.assertEqual(self.call("gone", [], w)[:2], ["err", "-21"])

    def LOANS_SRC(self):
        p = os.path.join(self.tmp, "loans.c")
        with open(p, "w") as f:
            f.write(self.LOANS)
        return p

    def test_part_of_a_page(self):
        """a module of one page in less: what is there works to its last byte, the rest is out of bounds; it can't grow"""
        w = self.build_wasm(self.LOANS_SRC(), "loans2", ("-Wno-int-to-pointer-cast",))

        def run(fn, arg, mem):
            r = subprocess.run([self.exe, w, fn, str(mask(arg, 32))], capture_output=True, text=True, timeout=60,
                               env=dict(os.environ, WASM_MEM=str(mem)))
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return r.stdout.split()[:2]
        for mem in (20000, 20480, 65528):
            self.assertEqual(run("own", mem - 4, mem), ["ok", "0"])
            self.assertEqual(run("own", mem - 3, mem), ["err", "-21"])
            self.assertEqual(run("pages", -1, mem), ["ok", "1"])
            self.assertEqual(run("pages", 0, mem), ["ok", "1"])
            self.assertEqual(run("pages", 1, mem), ["ok", "4294967295"])
        self.assertEqual(run("pages", 1, 131072), ["ok", "1"])

    def test_memory_grow(self):
        self.assertEqual(self.call("size", []), ["ok", "1"])
        self.assertEqual(self.call("grow", [1]), ["ok", "1"])               # the harness gives 2 pages
        self.assertEqual(self.call("grow", [5]), ["ok", str(2 ** 32 - 1)])  # beyond: -1

    def test_refusals(self):
        fsrc = os.path.join(self.tmp, "f.c")
        with open(fsrc, "w") as f:
            f.write('__attribute__((export_name("f"))) float f(float x) { return x * 2.5f; }\n')
        out = self.call("f", [1], self.build_wasm(fsrc, "float"))
        self.assertEqual(out[:2], ["load", "-3"])
        isrc = os.path.join(self.tmp, "i.c")
        with open(isrc, "w") as f:
            f.write('__attribute__((import_module("munix"), import_name("nosuch"))) int nosuch(int);\n'
                    '__attribute__((export_name("g"))) int g(int x) { return nosuch(x); }\n')
        out = self.call("g", [1], self.build_wasm(isrc, "imp"))
        self.assertEqual(out[:2], ["load", "-5"])
        self.assertEqual(self.call("nope", [1])[:2], ["err", "-6"])
        junk = os.path.join(self.tmp, "junk.wasm")
        with open(junk, "wb") as f:
            f.write(b"\0asm\2\0\0\0")
        self.assertEqual(self.call("fib", [1], junk)[:2], ["load", "-1"])

    def const_module(self, op, result, leb):
        """a module with one export "c": () -> result, its body one const instruction with this immediate"""
        def sec(i, body):
            return bytes([i, len(body)]) + body
        body = bytes([0, op]) + leb + b"\x0b"
        mod = (b"\0asm\1\0\0\0" + sec(1, bytes([1, 0x60, 0, 1, result])) + sec(3, b"\1\0") +
               sec(5, b"\1\1\1\2") + sec(7, b"\1\1c\0\0") + sec(10, bytes([1, len(body)]) + body))
        p = os.path.join(self.tmp, f"c{op:x}_{leb.hex()}.wasm")
        with open(p, "wb") as f:
            f.write(mod)
        r = subprocess.run([self.exe, p, "c"], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)           # UBSan aborts on a bad shift
        return r.stdout.split()

    def test_leb128_limits(self):
        # the spec's bounds (binary format, Integers): ceil(N / 7) bytes, the last byte's spare bits zero or the sign
        i64, i32 = (0x42, 0x7E), (0x41, 0x7F)
        ok = [(i64, b"\xff" * 9 + b"\x00", 2 ** 63 - 1), (i64, b"\xff" * 9 + b"\x7f", 2 ** 64 - 1),
              (i64, b"\x80" * 9 + b"\x7f", 2 ** 64 - 2 ** 63), (i32, b"\xff" * 4 + b"\x07", 2 ** 31 - 1),
              (i32, b"\xff" * 4 + b"\x7f", 2 ** 64 - 1), (i32, b"\x80" * 4 + b"\x78", 2 ** 64 - 2 ** 31)]
        for (op, res), leb, want in ok:
            out = self.const_module(op, res, leb)
            self.assertEqual(out[0], "ok", leb.hex())
            self.assertEqual(mask(int(out[1]), 64 if op == 0x42 else 32), mask(want, 64 if op == 0x42 else 32))
        bad = [(i64, b"\xff" * 10 + b"\x00"),      # 11 bytes (the shift-70 case)
               (i64, b"\xff" * 9 + b"\x02"),       # spare bits neither zero nor the sign
               (i64, b"\x80" * 9 + b"\x40"),
               (i32, b"\xff" * 5 + b"\x00"),       # 6 bytes
               (i32, b"\xff" * 4 + b"\x08"),       # bit 31 set, the spare bits not
               (i32, b"\x80" * 4 + b"\x70")]       # the spare bits set, bit 31 not
        for (op, res), leb in bad:
            out = self.const_module(op, res, leb)
            self.assertNotEqual(out[0], "ok", leb.hex())

    def test_mutated_modules(self):
        with open(self.wasm, "rb") as f:
            good = f.read()
        rnd = random.Random(11)
        files = []
        for i in range(1500):
            b = bytearray(good)
            for _ in range(rnd.choice((1, 1, 2, 4, 16))):
                k = rnd.randrange(8, len(b))
                b[k] = rnd.randrange(256) if rnd.random() < 0.7 else b[k] ^ (1 << rnd.randrange(8))
            if rnd.random() < 0.1:
                b = b[:rnd.randrange(8, len(b))]
            p = os.path.join(self.tmp, f"m{i}.wasm")
            with open(p, "wb") as f:
                f.write(bytes(b))
            files.append(p)
        for k in range(0, len(files), 300):
            r = subprocess.run([self.exe, "--load", *files[k:k + 300]], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            self.assertEqual(len(r.stdout.split()), len(files[k:k + 300]))

    # ---- modules made to get out (M-112): each one wrote behind an array before
    @staticmethod
    def leb(n):
        out = b""
        while True:
            out += bytes([n & 0x7F | (0x80 if n > 0x7F else 0)])
            n >>= 7
            if not n:
                return out

    def module(self, name, *secs):
        p = os.path.join(self.tmp, name + ".wasm")
        with open(p, "wb") as f:
            f.write(b"\0asm\1\0\0\0" + b"".join(bytes([i]) + self.leb(len(b)) + b for i, b in secs))
        return p

    def body(self, code):
        return self.leb(len(code) + 1) + b"\0" + code

    TYPES = (1, b"\x03\x60\0\0\x60\x01\x7f\0\x60\0\x01\x7e")   # 0: ()  1: (i32)  2: () -> i64
    IMPORT = (2, b"\x01\x05munix\x04exit\0\x01")

    def refused(self, *secs):
        out = self.call("f", [], self.module("bad", *secs))
        self.assertEqual(out[0], "load", out)

    def test_sections_once_and_in_order(self):
        funcs = (3, self.leb(512) + bytes(512))
        code = (10, self.leb(512) + self.body(b"\x0b") * 512)
        self.refused(self.TYPES, funcs, self.IMPORT, code)
        self.refused(self.TYPES, funcs, code, code)
        self.refused(self.TYPES, self.TYPES)
        self.refused(self.TYPES, self.IMPORT, self.TYPES)
        ok = self.module("ok", (0, b"\x01a"), self.TYPES, (0, b"\x01b"), funcs, (7, b"\x01\x01f\0\0"), code, (0, b"\x01c"))
        self.assertEqual(self.call("f", [], ok)[0], "ok")            # custom sections may stand anywhere

    def test_function_count_does_not_wrap(self):
        self.refused(self.TYPES, self.IMPORT, (3, self.leb(0xFFFFFFFF) + bytes(3000)))

    def full_stack(self, code):
        """a function that fills the value stack, then code; a second one returns what its caller left there"""
        fill = (b"\x42" + b"\xff" * 9 + b"\x00") * 2048               # i64.const 2^63 - 1
        return self.call("f", [], self.module(
            "full", self.TYPES, (3, b"\x02\x02\x02"), (7, b"\x01\x01f\0\0"),
            (10, b"\x02" + self.body(fill + code + b"\x0b") + self.body(b"\x0f\x0b"))))

    def test_results_need_room(self):
        self.assertEqual(self.full_stack(b"\x02\x7e\x0b" * 200)[:2], ["err", "-24"])             # end of a block
        self.assertEqual(self.full_stack(b"\x02\x7e\x0c\0\x0b" * 200)[:2], ["err", "-24"])       # br out of it
        self.assertEqual(self.full_stack(b"\x10\x01" * 3)[:2], ["err", "-24"])                    # return
        self.assertEqual(self.full_stack(b"")[0], "ok")

    def test_shuffled_sections(self):
        """whole sections moved, repeated and dropped, and counts replaced: mutations of single bytes hardly get there"""
        with open(self.wasm, "rb") as f:
            b = f.read()
        secs, p = [], 8
        while p < len(b):
            i, n, shift, p = b[p], 0, 0, p + 1
            while True:
                c, p = b[p], p + 1
                n, shift = n | (c & 0x7F) << shift, shift + 7
                if not c & 0x80:
                    break
            secs.append((i, b[p:p + n]))
            p += n
        rnd, files = random.Random(112), []
        for k in range(600):
            s = list(secs)
            for _ in range(rnd.randint(1, 3)):
                i, how = rnd.randrange(len(s)), rnd.randrange(4)
                if how == 0:
                    s.insert(rnd.randrange(len(s) + 1), s.pop(i))
                elif how == 1:
                    s.insert(rnd.randrange(len(s) + 1), s[i])
                elif how == 2 and len(s) > 1:
                    s.pop(i)
                else:
                    s[i] = (s[i][0], self.leb(rnd.choice([0, 1, 511, 512, 513, 2 ** 31, 2 ** 32 - rnd.randint(1, 40)])) + s[i][1][1:])
            files.append(self.module(f"s{k}", *s))
        for k in range(0, len(files), 300):
            r = subprocess.run([self.exe, "--load", *files[k:k + 300]], capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            self.assertEqual(len(r.stdout.split()), 300)


if __name__ == "__main__":
    unittest.main()
