# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""sdk/tools/confine.py: what it reads as a comment, the code nobody calls, whole blocks of 16 bytes, that the compiler
comes to an end with its flags, and that the kernel's checker takes what comes out, a system call included. Skipped without
arm-none-eabi-gcc."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CC = shutil.which("arm-none-eabi-gcc")
TOOL = [sys.executable, "-I", os.path.join(ROOT, "sdk/tools/confine.py")]
HOSTCC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
CHECK = r"""
#include <stdio.h>
#include "munix/appcheck.h"
#include "munix/confine.h"
int main(int n, char **v)
{
    static uint16_t code[16384];
    FILE *f = n == 2 ? fopen(v[1], "rb") : 0;
    uint32_t size = f ? (uint32_t)fread(code, 1, sizeof code, f) : 0, at = 0;
    static uint32_t map[1024];
    struct appcheck a = { 15, 15, K_CONFINED_SLOP, map };          /* confine.py's defaults */
    int r = size ? appcheck(code, size, &a, &at) : -99;
    printf("%d at %x of %x\n", r, (unsigned)at, (unsigned)size);
    return r != 0;
}
"""
SRC = r"""
#include "munix/sys.h"
const char text[] = "a@b \"q@\" c";                 /* an @ in a string is no comment */
int unused(int a) { return a * 7; }
static int part(int a) { return a > 3 ? a * 3 : a + 1; }
int used(int a) { int t = 0; for (int i = 0; i < a; i++) t += part(i) + text[i & 7]; return t; }
struct io { int (*rd)(void *ctx, unsigned s, unsigned n, void *to); void *ctx; };
int through(struct io *o, unsigned s, unsigned n, void *to) { return o->rd(o->ctx, s, n, to); }     /* gcc 16.2 hung here */
__attribute__((section(".text.start"))) int _start(int a) { sys_yield(); return used(a); }
"""


@unittest.skipUnless(CC, "no arm-none-eabi-gcc")
class ConfineTool(unittest.TestCase):
    def build(self, tmp, opt, *link):
        p = os.path.join(tmp, "a")
        with open(p + ".c", "w") as f:
            f.write(SRC)
        flags = subprocess.run(TOOL + ["--flags"], capture_output=True, text=True, check=True).stdout.split()
        flags = [opt if x == "-O2" else x for x in flags]
        subprocess.run([CC] + flags + ["-DMUNIX_APP", "-ffreestanding", "-I" + os.path.join(ROOT, "sdk/include"), "-S", p + ".c", "-o", p + ".s"], check=True, timeout=60)
        r = subprocess.run(TOOL + [p + ".s", "-o", p + ".c.s"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        subprocess.run([CC, "-mcpu=cortex-m3", "-mthumb", "-Wa,--fatal-warnings", "-c", p + ".c.s", "-o", p + ".o"], check=True)
        subprocess.run([CC, "-mcpu=cortex-m3", "-mthumb", "-nostdlib", "-Wl,--emit-relocs", "-Wl,--no-warn-rwx-segments", "-T",
                        os.path.join(ROOT, "sdk/confined.ld"), p + ".o", "-o", p + ".elf"] + list(link), check=True)
        return p

    @unittest.skipUnless(HOSTCC, "needs a host C compiler")
    def test_the_checker_takes_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            c, exe, code = (os.path.join(tmp, x) for x in ("check.c", "check", "code.bin"))
            with open(c, "w") as f:
                f.write(CHECK)
            subprocess.run([HOSTCC, "-std=c11", "-Ikernel/confine/include", "-Ikernel/include", c, "kernel/confine/src/appcheck.c",
                            "-o", exe], cwd=ROOT, check=True)
            for opt in ("-O2", "-Os"):
                p = self.build(tmp, opt, "-Wl,--gc-sections")
                self.assertIn(" svc", subprocess.run(["arm-none-eabi-objdump", "-d", p + ".elf"], capture_output=True, text=True,
                                                     check=True).stdout.replace("\t", " "))
                subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".text", p + ".elf", code], check=True)
                r = subprocess.run([exe, code], capture_output=True, text=True, timeout=60)
                self.assertEqual(r.returncode, 0, f"{opt}: {r.stdout}{r.stderr}")

    def sections(self, path):
        out = subprocess.run(["arm-none-eabi-size", "-A", path], capture_output=True, text=True, check=True).stdout
        return {w[0]: int(w[1]) for w in (x.split() for x in out.splitlines()) if len(w) == 3 and w[1].isdigit()}

    def test_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            for opt in ("-O2", "-Os"):
                p = self.build(tmp, opt)
                for name, size in self.sections(p + ".o").items():
                    if name.startswith(".text"):
                        self.assertEqual(size % 16, 0, f"{opt} {name}")
                whole = self.sections(p + ".elf")[".text"]
                p = self.build(tmp, opt, "-Wl,--gc-sections")
                less = self.sections(p + ".elf")[".text"]
                self.assertLess(less, whole)                     # unused() and through() are gone
                self.assertEqual(less % 16, 0)
                with open(p + ".elf", "rb") as f:
                    self.assertIn(b'a@b "q@" c\0', f.read())


if __name__ == "__main__":
    unittest.main()
