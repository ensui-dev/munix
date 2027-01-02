# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Joining ready-made parts (builder/link.py, ready.py, web.py). link() has to give what GNU ld gives: checked on small
programs here, and with BUILDER_BUILD=1 on the real firmwares, whose joined images must be the compiled ones.

    python3 -I -m unittest discover -s builder/tests
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "builder"))
import core  # noqa: E402
import link  # noqa: E402
import ready  # noqa: E402
import web  # noqa: E402

GCC = os.environ.get("CROSS", "arm-none-eabi-") + "gcc"
FLAGS = ["-mcpu=cortex-m3", "-mthumb", "-Os", "-ffreestanding", "-nostdlib", "-fno-common", "-ffunction-sections", "-fdata-sections"]
LD = """ENTRY(start)
MEMORY { CODE (rx) : ORIGIN = 0x1000, LENGTH = %s  DATA (rw) : ORIGIN = 0x9000, LENGTH = 0x800 }
top = 0x9800; /* a comment */
INCLUDE parts.ld
ASSERT(ADDR(.text) == 0x1000, "code at its place")
"""
PARTS = """SECTIONS {
  .text : { KEEP(*(.vec)) *(.text .text.*) *(.rodata .rodata.*) . = ALIGN(4); a_ = .; KEEP(*(SORT_BY_NAME(.part.*))) z_ = .; } > CODE
  .data : { *(.data .data.*) . = ALIGN(4); } > DATA
  .bss (NOLOAD) : { b0 = .; *(.bss .bss.*) *(COMMON) . = ALIGN(4); b1 = .; } > DATA
  /DISCARD/ : { *(.ARM.exidx*) *(.comment) *(.note*) }
}
"""
A = """extern int g(const char *); extern void maybe(void) __attribute__((weak)); extern int top[], b0[], b1[];
extern const char *const a_[], *const z_[]; int counter = 3; static int zeros[5]; static short odd = 7;
__attribute__((section(".vec"), used)) int *const vec[] = { top, (int *)g };
__attribute__((noinline)) static int unused_later(int x) { return x * 31 + g("never"); }
int not_reached(void) { return unused_later(4); }
int start(void) { int n = g("a tail") + g("tail") + g("whole") + odd++; if (maybe) maybe();
  for (const char *const *p = a_; p < z_; p++) n += g(*p); for (int *q = b0; q < b1; q++) n += *q; zeros[n & 3] = counter; return n; }
"""
B = """extern int counter; __attribute__((section(".part.b"), used)) static const char *const pb = "whole";
__attribute__((section(".part.a"), used)) static const char *const pa = "il"; const unsigned char one[3] = { 1, 2, 3 };
int g(const char *s) { int n = one[counter & 1]; while (*s) n += *s++; return n ? n : counter; }
"""


@unittest.skipUnless(shutil.which(GCC), "needs the compiler")
class Small(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.d)
        self.put("a.c", A)
        self.put("b.c", B)
        self.put("parts.ld", PARTS)
        self.put("x.ld", LD % "0x4000")

    def put(self, n, text):
        with open(os.path.join(self.d, n), "w") as f:
            f.write(text)

    def gcc(self, *a):
        return subprocess.run([GCC, *FLAGS, *a], cwd=self.d, capture_output=True, text=True)

    def read(self, n):
        with open(os.path.join(self.d, n), "rb") as f:
            return f.read()

    def objects(self, *names):
        for n in names:
            r = self.gcc("-c", n + ".c", "-o", n + ".o")
            self.assertEqual(r.returncode, 0, r.stderr)
        return [n + ".o" for n in names]

    def test_same_as_gnu_ld(self):
        m = core.Builder(ROOT).mkimage
        for order in ("ab", "ba"):
            objs = self.objects(*order)
            r = self.gcc("-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments", "-T", "x.ld", *objs, "-o", "ref")
            self.assertEqual(r.returncode, 0, r.stderr)
            got = link.link("x.ld", objs, self.read)
            for f in (m.read_elf_sections, m.read_elf_functions, m.read_elf_data_ranges):
                self.assertEqual(f(got.elf()), f(self.read("ref")), (order, f.__name__))
            self.assertNotIn("not_reached", [s[0] for s in got.symbols])

    def test_stack_as_from_the_linked_program(self):
        """what the parts say, put together, is what tools/stackcheck.py reads from GNU ld's program"""
        sc = core.Builder(ROOT).stackcheck
        self.put("k.c", """int g(const char *); extern void maybe(int) __attribute__((weak)); extern int over(int *);
            static __attribute__((noinline)) int deep(int n) { volatile int a[40]; a[n] = n; return a[n & 3] + g("x"); }
            __attribute__((weak, noinline)) int weak_one(int *p) { volatile int a[90]; a[*p] = 1; return a[1]; }
            int k_syscall(int n) { int a[4] = { n }; if (maybe) maybe(n); return deep(n) + weak_one(a) + over(a) + a[1]; }
            int start(void) { return k_syscall(3); }""")
        self.put("o.c", "int tail(int *); int over(int *p) { p[1]++; return tail(p); }\n__attribute__((noinline)) int tail(int *p) { return *p; } int counter;")
        self.put("w.c", "int weak_one(int *p) { return *p; }")
        self.put("p.c", "typedef int (*F)(int *); F way; int weak_one(int *p) { return way(p) + 1; }")
        self.put("x.ld", (LD % "0x4000").replace("INCLUDE parts.ld", PARTS))
        seen = set()
        for names in ("kob", "kobw", "kobp"):
            objs = self.objects(*names)
            r = self.gcc("-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments", "-T", "x.ld", *objs, "-o", "ref")
            self.assertEqual(r.returncode, 0, r.stderr)
            dump = subprocess.run([GCC[:-3] + "objdump", "-d", "ref"], cwd=self.d, capture_output=True, text=True).stdout
            facts = {o: ready.stack(sc, os.path.join(self.d, o)) for o in objs}
            out = link.link("x.ld", objs, self.read)
            known, missing = ready.joined(out, facts)
            self.assertEqual(missing, [])
            a = sc.parser().parse_args(["--lst", "", "--words", "400", "--canary", "16"])
            got = sc.system_call(known, a)
            self.assertEqual(got, sc.system_call(sc.facts(sc.parse(dump)), a), names)
            self.assertEqual(got[0], names != "kobp", got)
            seen.add(got[1])
            del facts["o.o"]
            self.assertEqual(ready.joined(out, facts)[1], ["over", "tail"])
        self.assertEqual(len(seen), 3)

    def test_too_large(self):
        self.put("x.ld", LD % "0x40")
        objs = self.objects("a", "b")
        r = self.gcc("-nostartfiles", "-Wl,--gc-sections", "-T", "x.ld", *objs, "-o", "ref")
        with self.assertRaises(link.Overflow) as e:
            link.link("x.ld", objs, self.read)
        self.assertIn(f"region `CODE' overflowed by {e.exception.over['CODE']} bytes", r.stderr)

    def test_gap_as_gnu_ld(self):
        """soc/rknanod/ld/sections.ld: a gap up to an address that a part states, only when the part is there and the gap is needed"""
        gap = "once_ = ABSOLUTE(.); . = (DEFINED(edge) ? once_ < edge : 0) ? ALIGN(0x100) : .; often_ = .; *(.text .text.*)"
        self.put("x.ld", (LD % "0x4000").replace("ORIGIN = 0x1000", "ORIGIN = 0x1004").replace("== 0x1000", "== 0x1004"))
        self.put("parts.ld", PARTS.replace("*(.text .text.*)", "*(.text.g) " + gap))
        m, seen = core.Builder(ROOT).mkimage, []
        for edge in (0x1100, 0x1004, None):
            self.put("e.c", f'__asm__(".global edge\\n.set edge, {edge}");')
            objs = self.objects("a", "b", *(["e"] if edge else []))
            r = self.gcc("-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments", "-T", "x.ld", *objs, "-o", "ref")
            self.assertEqual(r.returncode, 0, r.stderr)
            got = link.link("x.ld", objs, self.read)
            for f in (m.read_elf_sections, m.read_elf_functions):
                self.assertEqual(f(got.elf()), f(self.read("ref")), (edge, f.__name__))
            seen.append({s[0]: s[1] for s in got.symbols}["often_"])
        self.assertEqual(seen[0], 0x1100)
        self.assertLess(seen[1], 0x1100)
        self.assertEqual(seen[1], seen[2])

    def test_asserts_as_gnu_ld(self):
        """inside SECTIONS, with the objects' own symbols, and one that may not be there"""
        self.put("e.c", '__asm__(".global edge\\n.set edge, 0x1004");')
        for text, edge, want in (("a_ >= (DEFINED(edge) ? edge : a_)", True, True), ("a_ < (DEFINED(edge) ? edge : a_)", True, False),
                                 ("a_ == (DEFINED(edge) ? edge : a_)", False, True), ("DEFINED(edge) ? edge == 0x1004 : 0", True, True),
                                 ("DEFINED(edge) ? edge == 0x1004 : 0", False, False), ("(a_ + 4) > a_", False, True), ("DEFINED(not_reached)", False, None)):
            self.put("parts.ld", PARTS.replace("  /DISCARD/", f'  ASSERT({text}, "as it should be")\n  /DISCARD/'))
            objs = self.objects("a", "b", *(["e"] if edge else []))
            r = self.gcc("-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments", "-T", "x.ld", *objs, "-o", "ref")
            if want is None:
                want = r.returncode == 0         # (whatever ld says of one that was left out)
            self.assertEqual(r.returncode == 0, want, (text, r.stderr))
            if want:
                self.assertEqual(core.Builder(ROOT).mkimage.read_elf_sections(link.link("x.ld", objs, self.read).elf()),
                                 core.Builder(ROOT).mkimage.read_elf_sections(self.read("ref")))
            else:
                with self.assertRaisesRegex(link.LinkError, "as it should be", msg=text):
                    link.link("x.ld", objs, self.read)

    def test_refused_not_guessed(self):
        objs = self.objects("a", "b")
        with self.assertRaisesRegex(link.LinkError, "nothing defines g"):
            link.link("x.ld", objs[:1], self.read)
        with self.assertRaisesRegex(link.LinkError, "defined twice"):
            link.link("x.ld", objs + objs[1:], self.read)
        for bad in ("PROVIDE(x = 1);", "SECTIONS { .text : { *(EXCLUDE_FILE(*a.o) .text) } > CODE }", "SECTIONS { .text : AT(0) { *(.text) } > CODE }",
                    "SECTIONS { .text : { BYTE(1) } > CODE }"):
            self.put("bad.ld", (LD % "0x4000").split("INCLUDE")[0] + bad)
            with self.assertRaises(link.LinkError, msg=bad):
                link.link("bad.ld", objs, self.read)
        self.put("x.ld", (LD % "0x4000").replace("== 0x1000", "== 0x1004"))
        with self.assertRaisesRegex(link.LinkError, "code at its place"):
            link.link("x.ld", objs, self.read)

class Pick(unittest.TestCase):
    """a piece compiled for other settings is never used"""
    def test_settings(self):
        m, rest = ready.settings("/* c */\n#define A 1\n#define LIST { \\\n  1, 2 }\nenum { X };\n")
        self.assertEqual(m, {"A": "1", "LIST": "{ 1, 2 }"})
        self.assertNotEqual(rest, ready.settings("enum { Y };\n")[1])

    def test_pick(self):
        r = ready.Ready.__new__(ready.Ready)
        r.index = {"firmwares": {"f": {"objects": {"a.c": [{"set": {"A": "1", "GONE": None}, "rest": "r", "made": {"GEN/t.c": "h"}, "file": "one"},
                                                           {"set": {"A": "2"}, "rest": "", "made": {}, "file": "two"}]}}}}
        pick = lambda m, rest="r", made=None: r.pick("f", "objects", "a.c", (m, rest, made or {"GEN/t.c": "h"}))  # noqa: E731
        self.assertEqual(pick({"A": "1", "B": "9"}), "one")
        self.assertEqual(pick({"A": "2"}, "other"), "two")
        for m, rest, made in (({"A": "3"}, "r", None), ({"A": "1", "GONE": "1"}, "r", None), ({"A": "1"}, "other", None), ({"A": "1"}, "r", {"GEN/t.c": "x"})):
            self.assertIsNone(pick(m, rest, made))


class Choosable(unittest.TestCase):
    """which parts the page offers, on a made-up firmware: who needs whom is all that counts"""
    def offered(self, wants, names, base=()):
        class Fake:
            @staticmethod
            def resolve(choice, full=True):
                out = set(choice.without)
                for part, needed in {**wants, "base": base}.items():
                    if part not in out and out & set(needed):
                        raise core.Refused([part])
        alone = {n for n in names if web._goes(Fake, "x", [n])}
        return web.choosable(Fake, "x", names, alone)

    def test_needed_by_several(self):
        can, needs = self.offered({"lists": ["songs"], "search": ["songs"]}, ["songs", "lists", "search", "sound"])
        self.assertEqual(can, {"songs", "lists", "search", "sound"})
        self.assertEqual(needs, {"lists": ["songs"], "search": ["songs"]})

    def test_one_behind_the_other(self):
        can, needs = self.offered({"a": ["b"], "b": ["c"]}, ["a", "b", "c"])
        self.assertEqual(can, {"a", "b", "c"})
        self.assertEqual({k: sorted(v) for k, v in needs.items()}, {"a": ["b", "c"], "b": ["c"]})

    def test_needs_only_its_own(self):
        can, needs = self.offered({"watch": ["helper"], "lists": ["songs"]}, ["helper", "songs", "watch", "lists"])
        self.assertEqual((can, needs), ({"helper", "songs", "watch", "lists"}, {"watch": ["helper"], "lists": ["songs"]}))

    def test_needed_by_the_firmware(self):
        can, needs = self.offered({"a": ["b"]}, ["a", "b"], base=["b"])
        self.assertEqual((can, needs), ({"a"}, {}))


class Joined(unittest.TestCase):
    """[product] joined: several sources in one object"""
    def test_linked_objects(self):
        v = {"GEN_SRCS": "a.c build/x/gen/t.c s/b.c s/c.c d.S"}
        alone = ready.linked(v, "x")
        self.assertEqual(alone["build/x/obj/build/x/gen/t.c.o"], ("GEN/t.c", ["build/x/gen/t.c"]))
        got = ready.linked(v | {"GEN_JOINED_SRCS": "s/b.c s/c.c"}, "x")
        self.assertEqual(list(got), [o for o in alone if "/s/" not in o] + ["build/x/joined/joined.o"])   # the Makefile's order
        key, srcs = got["build/x/joined/joined.o"]
        self.assertEqual(srcs, ["s/b.c", "s/c.c"])
        self.assertNotEqual(key, ready.linked(v | {"GEN_JOINED_SRCS": "s/b.c"}, "x")["build/x/joined/joined.o"][0])

    def test_a_joined_part_stays(self):
        b = core.Builder(ROOT)
        for base in b.bases():
            for n in b.gen.load_toml(b.path(base))["product"].get("joined", []):
                with self.assertRaisesRegex(core.Refused, "can't be left out"):
                    b.resolve(core.Choice(base, "check", [n]), full=False)


@unittest.skipUnless(os.environ.get("BUILDER_BUILD"), "real builds only with BUILDER_BUILD=1")
class Real(unittest.TestCase):
    """every firmware, and each part that can be left out: joined from the pack, with no compiler to be found, and compiled"""
    def test_joined_is_compiled(self):
        os.environ.setdefault("SOURCE_DATE_EPOCH", "1795564800")
        b = core.Builder(ROOT)
        path = os.environ["PATH"]
        with tempfile.TemporaryDirectory() as d:
            ready.pack(b, list(b.bases()), d)
            w = core.Builder(os.path.join(d, ready.MUNIX))
            said, check = [], w._joined
            w._joined = lambda *a: said.append(check(*a))
            for base in b.bases():
                may = b.optional(base)
                # (codecs are files of their own: test_builder.py)
                free = [p.name for p in b.resolve(core.Choice(base)).parts if not p.follows and may[p.name] is None and p.layer != "codec-module"]
                for without in [[]] + [[p] for p in free] + [free]:
                    with self.subTest(base=base, without=without):
                        got = []
                        for x in (b, w):         # (one folder for all: what the last choice left behind shows)
                            os.environ["PATH"] = path if x is b else ""
                            try:
                                with open(x.build(x.resolve(core.Choice(base, "ready-test", without))), "rb") as f:
                                    got.append(hashlib.sha256(f.read()).hexdigest())
                            except core.TooLarge as e:
                                got.append(e.reasons)
                            finally:
                                os.environ["PATH"] = path
                        self.assertEqual(*got)
                        if isinstance(got[0], str):      # the notices and the stack check say the same of both, to the word
                            notices = []
                            for x in (b, w):
                                with open(x.path("build/ready-test/NOTICE.generated"), encoding="utf-8") as f:
                                    notices.append(f.read())
                            self.assertEqual(*notices)
                            with open(b.path("build/ready-test/ready-test.lst")) as f:
                                known = b.stackcheck.facts(b.stackcheck.parse(f.read()))
                            r = b.resolve(core.Choice(base, "ready-test", without))
                            rule = b._vars(r, "ready-test")["GEN_STACK_RULE"].split()
                            self.assertEqual(said[-1], b.stackcheck.system_call(known, b.stackcheck.parser().parse_args(["--lst", "", *rule]))[1])
            sizes = web.figures(w, "stopwatch")
            self.assertEqual(sizes["rows"][""][0], {x.name: x.used for x in b.limits(b.resolve(core.Choice("stopwatch")))}["program code"])


    def test_folders_of_their_own(self):
        """two firmwares outside MUNIX in one pack, each with a part called extra: the parts stay apart, and every choice joined
        from the pack, with no compiler to be found, is the file that compiling it gives"""
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import new_project
        os.environ.setdefault("SOURCE_DATE_EPOCH", "1795564800")
        path = os.environ["PATH"]
        self.addCleanup(os.environ.__setitem__, "PATH", path)
        with tempfile.TemporaryDirectory(dir=os.path.dirname(ROOT)) as top:
            homes = [os.path.join(top, n) for n in ("one", "two")]
            for n, d in enumerate(homes):
                new_project.make(d)
                os.remove(os.path.join(d, "Makefile"))
                os.makedirs(os.path.join(d, "parts", "extra"))
                for f, text in (("component.toml", '[component]\nname = "extra"\nlayer = "service"\norigin = "own"\nlicence = "GPL-2.0-only"\n'
                                                   'sources = ["extra.c", "more.S"]\ninclude = ["."]\nrequires = ["kernel"]\n'),
                                ("extra.h", f"#define EXTRA {n + 1}\n"),
                                ("extra.c", '#include "extra.h"\n#include "munix/kernel.h"\nconst char extra_text[EXTRA * 64] = "extra";\n'),
                                ("more.S", '#include "extra.h"\n.section .text.more\n.word EXTRA\n')):
                    with open(os.path.join(d, "parts", "extra", f), "w") as o:
                        o.write(text)
                with open(os.path.join(d, "image.toml")) as o:
                    text = o.read()
                own = f'"parts/{os.path.basename(d)}"'
                with open(os.path.join(d, "image.toml"), "w") as o:
                    o.write(text.replace(own + "]", own + ', "parts/extra"]'))
            # the second one draws its letters from a file of its own, where MUNIX has none of that name
            os.makedirs(os.path.join(homes[1], "look"))
            shutil.copyfile(os.path.join(ROOT, "ui", "fonts", "munix-sans.strokes"), os.path.join(homes[1], "look", "own.strokes"))
            with open(os.path.join(ROOT, "ui", "theme", "tokens.toml")) as o:
                text = o.read()
            self.assertIn('source = "ui/fonts/munix-sans.strokes"', text)
            with open(os.path.join(homes[1], "look", "tokens.toml"), "w") as o:
                o.write(text.replace('source = "ui/fonts/munix-sans.strokes"', 'source = "look/own.strokes"'))
            with open(os.path.join(homes[1], "image.toml")) as o:
                text = o.read()
            with open(os.path.join(homes[1], "image.toml"), "w") as o:
                o.write(text.replace('"ui/theme/tokens.toml"', '"look/tokens.toml"'))
            out = os.path.join(top, "pack")
            index = ready.pack(core.Builder(ROOT), [], out, projects=homes)
            keys = ["projects/one/image.toml", "projects/two/image.toml"]
            self.assertEqual(list(index["firmwares"]), keys)
            one, two = (index["firmwares"][k]["objects"]["parts/extra/extra.c"] for k in keys)
            self.assertNotEqual(one[0]["file"], two[0]["file"])
            self.assertTrue(os.path.isfile(os.path.join(out, "projects", "two", "parts", "extra", "component.toml")))
            self.assertFalse(os.path.exists(os.path.join(out, "munix", "parts")))
            self.assertTrue(os.path.isfile(os.path.join(out, "projects", "two", "look", "own.strokes")))
            w = core.Builder(os.path.join(out, "munix"))
            for d, key in zip(homes, keys):
                b = core.Builder(ROOT, d)
                for without in ([], ["extra"]):
                    with self.subTest(key=key, without=without):
                        with open(b.build(b.resolve(core.Choice("image.toml", without=without))), "rb") as o:
                            want = o.read()
                        os.environ["PATH"] = ""
                        try:
                            got = web.image(w, key, without)
                        finally:
                            os.environ["PATH"] = path
                        with open(got["path"], "rb") as o:
                            self.assertEqual(o.read(), want)


if __name__ == "__main__":
    unittest.main()
