# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""tools/joined.py: which names of a group stay visible, and the check that stops a build when one is missing."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import joined  # noqa: E402

CC = shutil.which("arm-none-eabi-gcc")
FLAGS = ["-mcpu=cortex-m3", "-mthumb", "-Os", "-ffreestanding", "-nostdlib", "-Wall", "-Wextra", "-Werror", "-I."]


class Names(unittest.TestCase):
    def test_headers(self):
        names = joined.header_names("""
            int only_declared(void);   /* in_a_comment */
            extern int also_declared;
            #define CALL(x) in_macro((x), \\
                                     in_second_line)
            static inline int f(void) { return in_body(); }
            static const int k = at_start;
        """)
        self.assertLessEqual({"in_macro", "in_second_line", "in_body", "at_start"}, names)
        self.assertFalse({"only_declared", "also_declared", "in_a_comment"} & names)

    def test_elsewhere(self):
        group = {"products/p/main.c", "services/a.c"}
        self.assertFalse(joined.elsewhere("products/p", group))
        self.assertFalse(joined.elsewhere("products", group))
        self.assertTrue(joined.elsewhere("products/other", group))
        self.assertTrue(joined.elsewhere("soc/x/first", group))
        self.assertFalse(joined.elsewhere("soc/x/clk", group))


@unittest.skipUnless(CC, "needs arm-none-eabi-gcc")
class Group(unittest.TestCase):
    """Two files as a group, a third outside."""
    FILES = {
        "services/a.c": "int b_twice(int x);\nint a_used(int x);\nint a_alone(void);\n"
                        "int a_used(int x) { return b_twice(x) + 1; }\nint a_alone(void) { return 3; }\n",
        "services/b.c": "int b_twice(int x);\nint b_twice(int x) { return 2 * x; }\nint b_table[2] = { 1, 2 };\n",
        "kernel/k.c": "int a_used(int x);\nextern int b_table[2];\nint k(void);\nint k(void) { return a_used(4) + b_table[1]; }\n",
    }

    def setUp(self):
        self.old, self.dir = os.getcwd(), tempfile.mkdtemp()
        os.chdir(self.dir)
        for name, text in self.FILES.items():
            os.makedirs(os.path.dirname(name), exist_ok=True)
            with open(name, "w") as f:
                f.write(text)

    def tearDown(self):
        os.chdir(self.old)
        shutil.rmtree(self.dir)

    def cc(self, *a):
        subprocess.run([CC, *FLAGS, *a], check=True)

    def build(self):
        group = ["services/a.c", "services/b.c"]
        joined.main(["uses", "--out", "uses", *group])
        for s in group:
            self.cc("-c", s, "-o", s + ".o")
            joined.main(["wrap", "--src", s, "--obj", s + ".o", "--uses", "uses", "--nm", "arm-none-eabi-nm", "--out", s + ".w.c"])
            self.cc("-flto", "-frandom-seed=" + s, "-iquote", ".", "-c", s + ".w.c", "-o", s + ".w.o")
        self.cc("-flto=1", "-flto-partition=one", "-fwhole-program", "-fno-use-linker-plugin", "-flinker-output=nolto-rel",
                "-frandom-seed=j", "-r", "-o", "j.o", *(s + ".w.o" for s in group))

    def check(self, text):
        with open("kernel/x.c", "w") as f:
            f.write(text)
        self.cc("-c", "kernel/x.c", "-o", "x.o")
        err = sys.stderr
        try:
            with open(os.devnull, "w") as sys.stderr:
                return joined.main(["check", "--nm", "arm-none-eabi-nm", "--object", "j.o", "--alone", "services/a.c.o", "services/b.c.o",
                                    "--", "x.o"])
        finally:
            sys.stderr = err

    def test_visible(self):
        self.build()
        self.assertEqual({n for n, t in joined.symbols("arm-none-eabi-nm", ["j.o"]) if t not in "Uw"}, {"a_used", "b_table"})
        secs = subprocess.run(["arm-none-eabi-objdump", "-h", "j.o"], check=True, capture_output=True, text=True).stdout
        self.assertNotIn(".gnu.lto", secs)

    def test_check(self):
        self.build()
        self.assertEqual(self.check("int a_used(int x);\nint x(void);\nint x(void) { return a_used(1); }\n"), 0)
        self.assertEqual(self.check("int b_twice(int x);\nint x(void);\nint x(void) { return b_twice(1); }\n"), 1)
        self.assertEqual(self.check("__attribute__((weak)) int a_alone(void);\nint x(void);\nint x(void) { return a_alone ? 1 : 0; }\n"), 1)
        self.assertEqual(self.check("int a_alone(void);\nint a_alone(void) { return 9; }\n"), 1)     # a second one of the same name


if __name__ == "__main__":
    unittest.main()
