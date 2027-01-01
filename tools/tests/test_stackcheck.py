# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""tools/stackcheck.py on small pieces of disassembly: what it adds up, and that it says no when it can't tell."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
AROUND = 7 + 9 + 8 - 8                           # the words around the call (see the tool)


def lst(*funcs):
    """(name, instructions) as objdump -d prints them; @name = that function's address, + = the instruction after the next"""
    out, first = [], {}
    for n, (name, _) in enumerate(funcs):
        first.setdefault(name, 0x1000 + 0x100 * n)
    for n, (name, body) in enumerate(funcs):
        at = 0x1000 + 0x100 * n
        out.append(f"{at:08x} <{name}>:")
        for i, line in enumerate(body):
            op, _, ops = line.partition(" ")
            for f, a in first.items():
                ops = ops.replace(f"@{f}", f"{a:x} <{f}>")
            if ops.endswith("+"):
                ops = ops[:-1] + f"{at + 2 * i + 4:x} <{name}+0x{2 * i + 4:x}>"
            out.append(f" {at + 2 * i:x}:\tbf00      \t{op}\t{ops}")
        out.append("")
    return "\n".join(out)


class StackCheck(unittest.TestCase):
    def run_it(self, text, *more):
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "a.lst")
            with open(p, "w") as f:
                f.write(text)
            r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "tools/stackcheck.py"), "--lst", p, "-v", *more],
                               capture_output=True, text=True)
            return r.returncode, r.stdout + r.stderr

    def room(self, text, words, *more):
        return self.run_it(text, "--words", str(words + 16), "--canary", "16", *more)

    def exact(self, text, words, *more):
        """fits in exactly so many words, and not in one less"""
        code, out = self.room(text, AROUND + words, *more)
        self.assertEqual(code, 0, out)
        self.assertEqual(self.room(text, AROUND + words - 1, *more)[0], 1, out)

    def test_sums(self):
        leaf = ("leaf", ["push {r4, r5, r6, r7, lr}", "sub sp, #12", "add sp, #12", "pop {r4, r5, r6, r7, pc}"])
        self.exact(lst(("k_syscall", ["push {r4-r6, lr}", "bl @leaf", "pop {r4-r6, pc}"]), leaf), 12)
        self.exact(lst(("k_syscall", ["push {r4-r6, lr}", "ldmia.w sp!, {r4-r6, lr}", "b.w @leaf"]), leaf), 8)
        self.exact(lst(("k_syscall", ["stmdb sp!, {r4-r11, lr}", "sub.w sp, sp, #16", "bx lr"])), 13)
        self.exact(lst(("k_syscall", ["str.w lr, [sp, #-4]!", "stmia.w sp, {r0, r1}", "ldr.w pc, [sp], #4"])), 1)
        self.exact(lst(("k_syscall", ["cbz r0, +", "bx lr", "push {r4, lr}", "pop {r4, pc}"])), 2)
        self.exact(lst(("k_syscall", ["push {r4, lr}", "tbb [pc, r0]", "push {r0, r1}", "pop {r0, r1}", "pop {r4, pc}"])), 4)

    def test_two_of_one_name(self):
        small, big = ("same", ["bx lr"]), ("same", ["push {r4-r11}", "pop {r4-r11}", "bx lr"])
        self.exact(lst(("k_syscall", ["bl @same", "bx lr"]), small, big), 0)
        self.exact(lst(("k_syscall", ["bl @same", "bx lr"]), big, small), 8)

    def test_no_when_it_cant_tell(self):
        for body, why in ((["blx r3", "bx lr"], "register"), (["bx r3"], "register"), (["mov sp, r3", "bx lr"], "sp set"),
                          (["sub sp, r3", "bx lr"], "register"), (["bl @k_syscall", "bx lr"], "itself")):
            code, out = self.room(lst(("k_syscall", body)), 1000)
            self.assertEqual(code, 1, body)
            self.assertIn(why, out)

    def test_only_what_a_call_reaches_counts(self):
        self.exact(lst(("k_syscall", ["push {r4, lr}", "pop {r4, pc}"]), ("start", ["mov sp, r3", "bx lr"])), 2)
        code, out = self.room(lst(("k_syscall", ["bl @start", "bx lr"]), ("start", ["mov sp, r3", "bx lr"])), 1000)
        self.assertEqual(code, 1)
        self.assertIn("sp set", out)

    def test_the_rule_comes_from_the_kernels_header(self):
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import gen
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(gen.emit_stack_rule(tmp), "")
            os.makedirs(os.path.join(tmp, "kernel/include/munix"))
            for text, want in (("#define K_CALL_WORDS 80u  /* x */\n#define K_CANARY_WORDS 16u\n", "--words 80 --canary 16 "), ("#define K_CALL_WORDS 80u\n", None)):
                with open(os.path.join(tmp, "kernel/include/munix/kernel.h"), "w") as f:
                    f.write(text)
                if want:
                    self.assertIn("GEN_STACK_RULE := " + want, gen.emit_stack_rule(tmp))
                else:
                    self.assertRaises(gen.GenError, gen.emit_stack_rule, tmp)
        self.assertIn("GEN_STACK_RULE := --words ", gen.emit_stack_rule(ROOT))

    def test_through(self):
        t = lst(("k_syscall", ["push {r4, lr}", "blx r3", "pop {r4, pc}"]), ("one", ["push {r4-r7}", "pop {r4-r7}", "bx lr"]))
        self.exact(t, 6, "--through", "k_syscall=one,not_here")

    def test_no_user_tasks(self):
        self.assertEqual(self.room(lst(("main", ["blx r3"])), 0)[0], 0)

    def test_app(self):
        with tempfile.TemporaryDirectory() as tmp:
            app = os.path.join(tmp, "a.mapp")
            for stack, want in ((1024, 0), (1016, 1)):           # 80 words of it are the calls'
                with open(app, "wb") as f:
                    f.write(bytes(24) + struct.pack("<4I", 0, 0, 0, stack) + bytes(24))
                code, out = self.run_it(lst(("app_main", ["sub.w sp, sp, #704", "add.w sp, sp, #704", "bx lr"])), "--words", "80",
                                        "--app", app)
                self.assertEqual(code, want, out)


if __name__ == "__main__":
    unittest.main()
