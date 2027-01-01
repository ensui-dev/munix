# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Proofs with CBMC (tests/proofs): where a checked app may lie, which instructions it may have, and where its code can go.
They hold for every input, not for examples. Each runs once more with a claim that must fail (REACH), so that none passes
because nothing gets through. Skipped without cbmc (CBMC=path) or the Arm compiler."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CBMC = os.environ.get("CBMC") or shutil.which("cbmc")
GCC = shutil.which("arm-none-eabi-gcc")
INC = ["kernel/confine", "kernel", "kernel/user", "arch/armv7m", "arch/armv7m/user"]
WALK = 16                                       # bytes of code in the walk's proof; 32 takes over a minute


def walk_source():
    """The walk of appcheck(), its two lookups replaced by any answer."""
    with open(os.path.join(ROOT, "kernel/confine/src/appcheck.c")) as f:
        s = f.read()
    with open(os.path.join(ROOT, "tests/proofs/appcheck_walk.c")) as f:
        proof = f.read()
    walk = s[s.index("int appcheck("):]
    for call in ("look_wide(h << 16 | code[p / 2u + 1u], a, &to)", "look_narrow(h, &to)"):
        assert walk.count(call) == 1, call
        walk = walk.replace(call, "look(p, &to)")
    return proof.replace("/*ENUM*/", s[s.index("enum { ANY,"):s.index("struct wide")]).replace("/*APPCHECK*/", walk)


@unittest.skipUnless(CBMC and GCC, "needs cbmc and arm-none-eabi-gcc")
class Proofs(unittest.TestCase):
    def prove(self, source, *defs, unwind=None, text=None):
        for reach in (False, True):
            with tempfile.TemporaryDirectory() as tmp:
                path = os.path.join(ROOT, "tests/proofs", source)
                if text is not None:
                    path = os.path.join(tmp, source)
                    with open(path, "w") as f:
                        f.write(text)
                open(os.path.join(tmp, "config.h"), "w").close()
                out = os.path.join(tmp, "a.i")
                r = subprocess.run([GCC, "-E", "-P", "-std=gnu11", "-ffreestanding", "-mcpu=cortex-m3", "-mthumb", *defs,
                                    *(["-DREACH"] if reach else []), *(f"-I{d}/include" for d in INC), f"-I{tmp}", path, "-o", out],
                                   cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                r = subprocess.run([CBMC, "--arch", "arm", "--no-pointer-check", *(["--unwind", str(unwind)] if unwind else []), out],
                                   capture_output=True, text=True, timeout=600)
            failed = [x for x in r.stdout.splitlines() if x.endswith(": FAILURE")]
            if reach:
                self.assertTrue(failed and all("REACH" in x for x in failed), r.stdout[-2000:])
            else:
                self.assertIn("VERIFICATION SUCCESSFUL", r.stdout, "\n".join(failed) or r.stdout[-2000:] + r.stderr)

    def test_where_a_checked_app_may_lie(self):
        self.prove("confine.c")

    def test_instructions_16_bits(self):
        self.prove("appcheck_table.c", "-DNARROW", unwind=70)

    def test_instructions_32_bits(self):
        self.prove("appcheck_table.c", "-DWIDE", unwind=70)

    def test_where_the_code_can_go(self):
        self.prove("appcheck_walk.c", f"-DBYTES={WALK}u", unwind=WALK // 2 + 2, text=walk_source())


if __name__ == "__main__":
    unittest.main()
