# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""A firmware in a folder of its own (project.mk, tools/new_project.py): what a name means, and an empty one that builds."""
import contextlib
import glob
import io
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import datafile  # noqa: E402
import gen  # noqa: E402
import host_test  # noqa: E402
import new_project  # noqa: E402


def put(base, name, text=""):
    p = os.path.join(base, name)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w", encoding="utf-8") as f:
        f.write(text)
    return p


PART = '[component]\nname = "{}"\nlayer = "{}"\norigin = "own"\nlicence = "{}"\nsources = [{}]\ninclude = ["include"]\n'


class Names(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.project = t.name
        self.munix = os.path.join(t.name, "munix")               # MUNIX lies inside the project
        put(self.munix, "kernel/task.c")
        put(self.munix, "tools/draw.py")
        put(self.project, "parts/own/own.c")

    def test_whose_is_a_path(self):
        def name(*p):
            return gen.logical(os.path.join(self.project, *p), self.munix, self.project)
        self.assertEqual(name("munix", "kernel", "task.c"), "kernel/task.c")      # never munix/kernel/task.c
        self.assertEqual(name("parts", "own", "own.c"), "parts/own/own.c")
        self.assertEqual(name("parts", "own", "..", "..", "munix", "kernel", "task.c"), "kernel/task.c")
        with self.assertRaises(gen.GenError):
            name("..", "elsewhere.c")

    def test_what_a_name_means(self):
        def place(n):
            return os.path.relpath(gen.locate(n, self.munix, self.project), self.project)
        self.assertEqual(place("kernel"), "munix/kernel")
        self.assertEqual(place("parts/own"), "parts/own")
        for n in ("../other", "/etc", "parts/../../x"):
            with self.assertRaises(gen.GenError, msg=n):
                place(n)
        put(self.project, "kernel/task.c")                       # now the name is taken twice
        with self.assertRaisesRegex(gen.GenError, "in the project and in MUNIX"):
            place("kernel/task.c")

    def test_commands(self):
        line = "tools/draw.py parts/own/own.c --out build/x.h --from kernel/task.c"
        self.assertEqual(gen.placed(line, self.munix), line)     # MUNIX's own build: as it is
        self.assertEqual(gen.placed(line, self.munix, self.project),
                         "$(M)tools/draw.py parts/own/own.c --out build/x.h --from $(M)kernel/task.c")


class DataFiles(unittest.TestCase):
    def test_project_first_then_munix(self):
        with tempfile.TemporaryDirectory() as t:
            munix, here = os.path.join(t, "munix"), os.getcwd()
            put(munix, "ui/a.marks"), put(munix, "ui/b.marks"), put(t, "ui/b.marks")
            self.addCleanup(os.chdir, here)
            os.chdir(t)
            self.assertEqual(datafile.find("ui/a.marks", munix), os.path.join(munix, "ui/a.marks"))
            said = io.StringIO()
            with contextlib.redirect_stderr(said):
                self.assertEqual(datafile.find("ui/b.marks", munix), "ui/b.marks")
            self.assertIn("the project's own", said.getvalue())
            with self.assertRaisesRegex(FileNotFoundError, "neither in .* nor in .*munix"):
                datafile.find("ui/c.marks", munix)
            os.chdir(here)


class Apps(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.root = t.name
        put(self.root, "ui/core/component.toml", PART.format("ui-core", "sdk", "MIT", '"a.c", "b.c"') +
            '[in_app]\nsources = ["a.c"]\ninclude = ["include"]\n')
        put(self.root, "services/image/component.toml", PART.format("image", "service", "GPL-2.0-only", '"jpeg.c"'))

    def app(self, licence="GPL-2.0-only", sources=("x.c",), **app):
        c = {"component": {"name": "x", "layer": "app", "licence": licence, "sources": list(sources)}, "app": app}
        d = os.path.join(self.root, "apps", "x")
        out = gen.expand_app(c, d, self.root)
        full = [os.path.relpath(os.path.join(d, x), self.root) for x in out["component"]["sources"]]
        return full, out

    def test_parts_and_start_files(self):
        srcs, out = self.app(parts=["ui/core", "services/image"])
        self.assertEqual(srcs, ["apps/x/x.c", "ui/core/a.c", "services/image/jpeg.c", "sdk/src/crt0.c", "sdk/src/libc.c"])
        self.assertEqual(out["component"]["ldscript"], "../../sdk/app.ld")
        self.assertNotIn("parts", out["app"])
        srcs, out = self.app(vm="wasm")
        self.assertEqual(srcs, ["apps/x/x.c", "sdk/src/libc.c"])
        self.assertNotIn("ldscript", out["component"])
        self.assertNotIn("ldscript", self.app(confined=True)[1]["component"])

    def test_named_by_hand_stays(self):
        srcs, _ = self.app(sources=["x.c", "../../sdk/src/libc.c"])
        self.assertEqual(srcs, ["apps/x/x.c", "sdk/src/libc.c"])

    def test_licence_of_a_part_counts(self):
        with self.assertRaisesRegex(gen.GenError, "can't be MIT"):
            self.app(licence="MIT", parts=["services/image"])

    def test_fast_files(self):
        fast = lambda out: [os.path.relpath(os.path.join(self.root, "apps", "x", f), self.root) for f in out["component"]["fast"]]
        part = PART.format("ui-core", "sdk", "MIT", '"a.c", "b.c"') + 'fast = ["a.c", "b.c"]\n'
        put(self.root, "ui/core/component.toml", part + '[in_app]\nsources = ["a.c"]\n')
        srcs, out = self.app(parts=["ui/core"])
        self.assertEqual(fast(out), ["ui/core/a.c"])                     # b.c isn't in the app
        self.assertIn("ui/core/a.c", srcs)
        self.assertEqual(self.app()[1]["component"]["fast"], [])
        self.assertEqual(gen.check_fast({"sources": ["x.c"], "fast": ["x.c"]}, "x"), [])
        self.assertEqual(len(gen.check_fast({"sources": ["x.c"], "fast": ["y.c"]}, "x")), 1)
        put(self.root, "ui/core/component.toml", part.replace('fast = ["a.c", "b.c"]', 'fast = ["c.c"]'))
        with self.assertRaisesRegex(gen.GenError, "ui-core: fast names files"):
            self.app(parts=["ui/core"])

    def test_parts_only_an_app_names_are_checked(self):
        put(self.root, "third_party/lib/component.toml", PART.format("lib", "app", "Zlib", '"lib.c"').replace('"own"', '"third-party"') +
            'vendor_dir = "third_party/lib"\nversion = "1"\ndecision = "D-003"\n')
        put(self.root, "third_party/lib/lib.c")
        _, out = self.app(parts=["ui/core", "third_party/lib"])
        core = gen.load_toml(os.path.join(self.root, "ui/core/component.toml"))
        comps, dirs = gen.with_app_parts([core, out], [os.path.join(self.root, "ui/core"), os.path.join(self.root, "apps/x")])
        self.assertEqual([c["component"]["name"] for c in comps], ["ui-core", "x", "lib"])      # ui/core once
        errors = gen.check_provenance(comps, dirs, self.root, {})
        self.assertTrue(any(e.startswith("lib: third-party component not registered") for e in errors), errors)
        put(self.root, "third_party/lib/patches/0001-x.patch")
        with self.assertRaisesRegex(gen.GenError, "patched vendored tree inside an app"):
            self.app(parts=["third_party/lib"])


class OwnLines(unittest.TestCase):
    def check(self, **p):
        return gen.check_own_lines({"product": p}, [{"component": {"name": "own", "layer": "product"}},
                                                    {"component": {"name": "kernel", "layer": "kernel"}}])

    def test_lines(self):
        self.assertEqual(self.check(), [])
        self.assertEqual(self.check(munix="0.0.1", main="own"), [])
        self.assertIn("or newer", self.check(munix="99.0.0")[0])
        self.assertIn("two or three numbers", self.check(munix="new")[0])
        self.assertEqual(self.check(munix="0.0", version="1.2"), [])
        self.assertIn("in quotes", self.check(munix=0.1)[0])
        self.assertIn("in quotes", self.check(version=1.10)[0])
        self.assertEqual(len(self.check(main="kernel") + self.check(main="gone")), 2)


@unittest.skipUnless(host_test.CC, "needs a host C compiler")
class Notices(unittest.TestCase):
    """build/<name>/NOTICE.generated of a firmware outside MUNIX: its parts under its own notice, MUNIX's under MUNIX's"""
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.project, self.munix = t.name, os.path.join(t.name, "munix")
        def part(name, licence):
            return {"component": {"name": name, "layer": "service", "origin": "own", "licence": licence}}
        self.comps = [part("kernel", "GPL-2.0-only"), part("blink", "ISC OR MIT")]
        self.dirs = [os.path.join(self.munix, "kernel"), os.path.join(self.project, "parts", "blink")]
        self.cfg = gen.Config({"product": {"name": "lamp"}}, {}, {}, self.comps, {})

    def text(self):
        return gen.emit_notice(self.cfg, self.munix, self.project, gen.of_project(self.comps, self.dirs, self.munix, self.project))

    def test_whose_parts(self):
        self.assertEqual(gen.of_project(self.comps, self.dirs, self.munix, self.project), self.comps[1:])
        self.assertEqual(gen.of_project(self.comps, self.dirs, self.munix), [])
        theirs, _, ours = self.text().partition("-" * 72)
        self.assertTrue(theirs.startswith("lamp: notices"))
        self.assertIn("Copyright (c) the lamp contributors", theirs)
        self.assertIn("blink (service): ISC License or MIT License", theirs)
        self.assertNotIn("MUNIX", theirs)
        self.assertIn(gen.OWN_COPYRIGHT, ours)
        self.assertIn("kernel (service)", ours)
        self.assertNotIn("blink", ours)

    def test_its_own_file(self):
        put(self.project, "NOTICE", "lamp\nCopyright (c) 2027 A. Maker\n")
        text = self.text()
        self.assertIn("\nlamp\nCopyright (c) 2027 A. Maker\n\nParts of lamp:\n", text)
        self.assertNotIn("the lamp contributors", text)

    def test_munix_own_image(self):
        text = gen.emit_notice(self.cfg, self.munix)
        self.assertTrue(text.startswith("MUNIX lamp: notices"))
        self.assertIn("blink (service)", text)


class PcTests(unittest.TestCase):
    def test_munix_own(self):
        for f in sorted(glob.glob(os.path.join(ROOT, "tests", "host", "*.toml"))):
            if "test" in gen.load_toml(f):
                with self.subTest(os.path.basename(f)):
                    self.assertTrue(host_test.run(f).startswith("ok "))

    def test_of_a_project(self):
        with tempfile.TemporaryDirectory() as t:
            put(t, "parts/own/component.toml", PART.format("own", "product", "MIT", '"own.c", "start.S"'))
            put(t, "parts/own/include/own.h", "int own(void);\n")
            put(t, "parts/own/own.c", '#include "own.h"\nint own(void) { return 7; }\n')
            test = put(t, "tests/host/own.toml", '[test]\nsources = ["own.c"]\nparts = ["parts/own", "soc/rknanod"]\nargs = ["{tmp}"]\n')
            main = '#include <stdint.h>\n#include "own.h"\n#include "munix/crc32.h"\nint main(int n, char **v) { (void)v; return n != 2 || own() != %d; }\n'
            put(t, "tests/host/own.c", main % 7)
            self.assertEqual(host_test.run(test, project=t), "")
            put(t, "tests/host/own.c", main % 8)                  # a test that fails says so
            with self.assertRaisesRegex(host_test.Failed, "ended with 1"):
                host_test.run(test, project=t)
            head = '[test]\nsources = ["own.c"]\nparts = ["parts/own", "soc/rknanod"]\nargs = ["x"]\n'
            put(t, "tests/host/own.c", main % 7 + "#ifdef BAD\nextern int gone(void); int (*volatile p)(void) = gone;\n#endif\n")
            put(t, "tests/host/own.toml", head + '[[run]]\nname = "one"\n[[run]]\nname = "two"\ndefines = ["GOOD"]\n')
            self.assertEqual(host_test.run(test, project=t), "")
            put(t, "tests/host/own.toml", head + '[[run]]\nname = "one"\n[[run]]\nname = "two"\ndefines = ["BAD"]\n')
            with self.assertRaisesRegex(host_test.Failed, "^run 'two': "):      # each run is its own build
                host_test.run(test, project=t)
            put(t, "tests/host/own.toml", '[test]\nsources = ["own.c"]\nparst = []\n')
            with self.assertRaisesRegex(host_test.Failed, "unknown parst"):
                host_test.run(test, project=t)


class NewProject(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.dir = os.path.join(t.name, "my-clock")

    def test_writes_over_nothing(self):
        put(self.dir, "README.md", "mine")
        with self.assertRaisesRegex(ValueError, "already there"):
            new_project.make(self.dir)
        self.assertEqual(os.listdir(self.dir), ["README.md"])
        for bad in ({"name": "My Clock"}, {"board": "nothing"}, {"licence": "MIT"}, {"licence": "GPL"}):
            with self.assertRaises(ValueError):
                new_project.make(self.dir + "2", **bad)

    @unittest.skipUnless(shutil.which("arm-none-eabi-gcc") and shutil.which("make"), "no arm-none-eabi-gcc or make")
    def test_builds(self):
        new_project.make(self.dir)
        os.symlink(ROOT, os.path.join(self.dir, "munix"))        # (only for this test: a project holds a real copy)
        env = {k: v for k, v in os.environ.items() if k not in ("MAKEFLAGS", "MAKELEVEL", "MFLAGS", "PRODUCT")}
        r = subprocess.run(["make", "-j2"], cwd=self.dir, env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        self.assertTrue(os.path.getsize(os.path.join(self.dir, "build", "my-clock", "MYCLOCK.IMG")) > 50000)
        with open(os.path.join(self.dir, "build", "my-clock", "gen", "sources.mk"), encoding="utf-8") as f:
            text = f.read()
        self.assertIn(" parts/my-clock/main.c", text)
        self.assertNotIn("munix/kernel/", text)
        with open(os.path.join(self.dir, "build", "my-clock", "NOTICE.generated"), encoding="utf-8") as f:
            theirs, _, ours = f.read().partition("-" * 72)
        self.assertIn("  my-clock (product): GNU", theirs)
        self.assertIn("  kernel (", ours)


if __name__ == "__main__":
    unittest.main()
