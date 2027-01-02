# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The builder's core on a small made-up repository (no compiler), and on this one's manifests. With BUILDER_BUILD=1
also real builds: the choice compiled and joined must be the same file, and the parts' sizes must add up.

    python3 -I -m unittest discover -s builder/tests
"""
import hashlib
import os
import re
import shutil
import sys
import tempfile
import tomllib
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "builder"))
import core  # noqa: E402

OWN = 'origin = "own"\nlicence = "GPL-2.0-only"\n'
FILES = {
    "soc/x/soc.toml": '[soc]\nname = "x"\nirq_lines = 4\ngpio_banks = 1\n[[memory]]\nname = "R"\nbase = 0x1000\nsize = 0x9000\n',
    "boards/b/board.toml": '[board]\nname = "b"\nsoc = "x"\n',
    "a/component.toml": '[component]\nname = "alpha"\nlayer = "service"\nprovides = ["a"]\n' + OWN
                        + '[about]\ntitle = "Alpha"\ntext = "The first."\n',
    "z/component.toml": '[component]\nname = "zeta"\nlayer = "service"\nrequires = ["a"]\n' + OWN,
    "free/component.toml": '[component]\nname = "free"\nlayer = "service"\n' + OWN,
    "m/component.toml": '[component]\nname = "mod-m"\nlayer = "codec-module"\ncore = "b"\nldscript = "x.ld"\n'
                        'requires = ["tab"]\n' + OWN + '[module]\nname = "m"\nformats = ["MMMM"]\n',
    "t/component.toml": '[component]\nname = "tab"\nlayer = "codec-module"\ncore = "b"\nprovides = ["tab"]\n' + OWN,
    "ui/component.toml": '[component]\nname = "app-ui"\nlayer = "app"\nldscript = "x.ld"\n' + OWN
                         + '[app]\nfile = "ui"\nname = "UI"\nid = "org.t.ui"\n',
    "products/p/component.toml": '[component]\nname = "main"\nlayer = "product"\n' + OWN
                           + '[[buffer]]\nname = "arena"\nregion = "R"\nsize = 0x1000\n',
    "extra/component.toml": '[component]\nname = "main-extra"\nlayer = "product"\n' + OWN
                            + '[options.size]\ntype = "int"\ndefault = 1\ndoc = "A size."\n',
    "products/p/image.toml": '[product]\nname = "p"\nboard = "boards/b/board.toml"\nfirst_stage = "products/f/image.toml"\n'
                             'components = ["a", "z", "free", "m", "t", "ui", "products/p", "extra"]\n'
                             '[[resource]]\nname = "m.mmod"\nmodule = "m"\n'
                             '[[resource]]\nname = "ui.mapp"\napp = "ui"\narena = "arena"\n'
                             '[options]\n"main-extra.size" = 2\n',
    "products/f/image.toml": '[product]\nname = "f"\nboard = "boards/b/board.toml"\ncomponents = []\n',
}


VARIANT = {"kana/component.toml": '[component]\nname = "kana"\nlayer = "service"\nrequires = ["letters"]\n' + OWN,
           "letters/component.toml": '[component]\nname = "letters"\nlayer = "service"\nhelper = true\nprovides = ["letters"]\n' + OWN,
           "products/q/image.toml": '[product]\nvariant_of = "products/p/image.toml"\nname = "q"\nimage = "Q.IMG"\nvariation = "Kana"\n'
                                    'components = ["kana", "letters"]\n'}
PIECE = {"p/component.toml": '[component]\nname = "load"\nlayer = "service"\nhelper = true\nprovides = ["load"]\nsources = ["load.c"]\n' + OWN
         + '[piece]\nname = "load"\nentries = ["load_it"]\n',
         "free/component.toml": '[component]\nname = "free"\nlayer = "service"\nrequires = ["load"]\n' + OWN, "p/load.c": ""}


class Small(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.d)
        for n in ("gen", "datafile", "mkimage", "appfit", "mkmod", "hardware", "stackcheck"):
            os.makedirs(os.path.join(self.d, "tools"), exist_ok=True)
            shutil.copy(os.path.join(ROOT, "tools", n + ".py"), os.path.join(self.d, "tools"))
        shutil.copy(os.path.join(ROOT, "NOTICE"), self.d)
        for f, t in FILES.items():
            os.makedirs(os.path.dirname(os.path.join(self.d, f)), exist_ok=True)
            with open(os.path.join(self.d, f), "w") as o:
                o.write(t)
        self.b = core.Builder(self.d)

    def refused(self, *without, **kw):
        with self.assertRaises(core.Refused) as e:
            self.b.resolve(core.Choice("p", without=list(without), **kw))
        return e.exception.reasons

    def test_piece(self):
        """the system's code in the store (munix/piece.h) is stored with the part that calls it, and goes with it"""
        for f, t in PIECE.items():
            os.makedirs(os.path.dirname(os.path.join(self.d, f)), exist_ok=True)
            with open(os.path.join(self.d, f), "w") as o:
                o.write(t)
        p = os.path.join(self.d, "products/p/image.toml")
        with open(p) as f:
            t = f.read().replace('"free", ', '"free", "p", ').replace("[options]", '[[resource]]\nname = "load.bin"\npiece = "load"\n[options]')
        with open(p, "w") as f:
            f.write(t)
        r = self.b.resolve(core.Choice("p"), full=False)
        self.assertIn(("load.bin", "piece", "build/x/pieces/load.piece"), self.b._store(self.b._vars(r, "x"), "x"))
        r = self.b.resolve(core.Choice("p", without=["free"]), full=False)
        self.assertEqual({q.name for q in r.removed}, {"free", "load"})
        self.assertEqual([x["name"] for x in r.product["resource"]], ["m.mmod", "ui.mapp"])

    def test_variant(self):
        """a firmware made from another one (variant_of): without all that it adds, it is that one again"""
        for f, t in VARIANT.items():
            os.makedirs(os.path.dirname(os.path.join(self.d, f)), exist_ok=True)
            with open(os.path.join(self.d, f), "w") as o:
                o.write(t)
        named = lambda r: [r.product["product"].get(k) for k in ("name", "image", "variation")]  # noqa: E731
        r = self.b.resolve(core.Choice("q"), full=False)
        self.assertEqual(named(r), ["q", "Q.IMG", "Kana"])
        self.assertEqual(self.b.added("products/q/image.toml", r.parts), ("products/p/image.toml", {"kana", "letters"}))
        self.assertEqual(named(self.b.resolve(core.Choice("q", without=["free"]), full=False)), ["q", "Q.IMG", "Kana"])
        r = self.b.resolve(core.Choice("q", "t", ["kana"]), full=False)
        self.assertEqual({p.name for p in r.removed}, {"kana", "letters"})
        self.assertEqual(r.product, self.b.resolve(core.Choice("p", "t"), full=False).product)
        self.assertTrue(r.remade)                # (its figures aren't the variant's)
        with self.assertRaisesRegex(core.Refused, "own program"):
            self.b.resolve(core.Choice("q", without=["main"]), full=False)

    def with_hardware(self, helper=False):
        """the made-up board gets a clock: zeta needs its driver"""
        for f, t in (("soc/x/soc.toml", '[[block]]\nid = "clock"\nbase = 1\nalways = true\ndriver = "tick"\n'),
                     ("tick/component.toml", '[component]\nname = "tick"\nlayer = "soc-driver"\nprovides = ["tick"]\ndrives = ["clock"]\n'
                      + OWN + ("helper = true\n" if helper else "") + '[about]\ntitle = "Clock driver"\ntext = "Ticks."\n')):
            os.makedirs(os.path.dirname(os.path.join(self.d, f)), exist_ok=True)
            with open(os.path.join(self.d, f), "a") as o:
                o.write(t)
        for f, a, b in (("z/component.toml", '["a"]', '["a", "tick"]'), ("products/p/image.toml", '"a", "z"', '"a", "z", "tick"')):
            with open(os.path.join(self.d, f)) as o:
                t = o.read()
            with open(os.path.join(self.d, f), "w") as o:
                o.write(t.replace(a, b))
        self.b = core.Builder(self.d)

    def test_a_driver_goes_along_and_is_named(self):
        """the build's check then knows that it was left out on purpose"""
        self.with_hardware(helper=True)
        r = self.b.resolve(core.Choice("p", without=["zeta"]))
        self.assertEqual(sorted(p.name for p in r.removed), ["tick", "zeta"])
        self.assertEqual(r.product["product"]["left_out"], ["tick"])

    def test_a_driver_that_holds_something_still_stays(self):
        self.with_hardware()
        with open(os.path.join(self.d, "soc/x/soc.toml"), "a") as o:
            o.write('[[block]]\nid = "bell"\nbase = 2\nmaster = true\nnone = "nobody rings it"\nkind = "unused"\nsafe = "held"\nheld_by = "tick"\n')
        self.b = core.Builder(self.d)
        self.assertEqual(self.refused("tick", "zeta"),
                         ["Clock driver can't be left out: it keeps a part of this device still that nothing else takes care of (bell)."])

    def test_the_compiler_itself_counts(self):
        """two compilers that say the same of themselves, but aren't the same"""
        old = os.environ.get("CROSS")
        self.addCleanup(lambda: os.environ.pop("CROSS") if old is None else os.environ.__setitem__("CROSS", old))
        seen = []
        with tempfile.TemporaryDirectory() as d:
            for n in "ab":
                with open(os.path.join(d, n + "-gcc"), "w") as f:
                    f.write(f'#!/bin/sh\ncase "$1" in --version) echo 1;; *) echo {d}/prog;; esac\n')
                os.chmod(os.path.join(d, n + "-gcc"), 0o755)
                with open(os.path.join(d, "prog"), "w") as f:
                    f.write(n)
                os.environ["CROSS"] = os.path.join(d, n + "-")
                seen.append(core.Builder(self.d).source_id())
        self.assertNotEqual(*seen)

    def test_firmwares_without_first_stages(self):
        self.assertEqual(list(self.b.bases()), ["products/p/image.toml"])

    def test_leaving_nothing_out_changes_nothing(self):
        r = self.b.resolve(core.Choice("p"))
        self.assertEqual(r.product, self.b.gen.load_toml(os.path.join(self.d, "products/p/image.toml")))

    def test_needed_part_is_refused_in_plain_words(self):
        self.assertEqual(self.refused("alpha"), ["Alpha can't be left out: zeta needs it."])
        self.assertEqual([p.name for p in self.b.resolve(core.Choice("p", without=["alpha", "zeta"])).removed],
                         ["alpha", "zeta"])

    def test_module_takes_its_file_and_its_own_pieces_along(self):
        r = self.b.resolve(core.Choice("p", without=["mod-m"]))
        self.assertEqual({p.name for p in r.removed}, {"mod-m", "tab"})
        self.assertEqual([x["name"] for x in r.product["resource"]], ["ui.mapp"])
        self.assertEqual(len(r.warnings), 1)
        self.assertTrue(self.b.joinable(r))

    def test_helpers_go_with_their_last_user(self):
        def put(d, name, more):
            os.makedirs(os.path.join(self.d, d))
            with open(os.path.join(self.d, d, "component.toml"), "w") as f:
                f.write(f'[component]\nname = "{name}"\nlayer = "service"\n{more}{OWN}')
        put("h1", "help-1", 'helper = true\nrequires = ["help-2"]\n')
        put("h2", "help-2", "helper = true\n")
        put("h3", "help-3", "helper = true\n")             # nothing requires it: on the list on purpose
        put("u1", "user-1", 'requires = ["help-1"]\n')
        put("u2", "user-2", 'requires = ["help-1"]\n')
        f = os.path.join(self.d, "products/p/image.toml")
        with open(f) as o:
            t = o.read()
        with open(f, "w") as o:
            o.write(t.replace('"extra"]', '"extra", "h1", "h2", "h3", "u1", "u2"]'))
        gone = lambda *w: {p.name for p in self.b.resolve(core.Choice("p", without=list(w))).removed}  # noqa: E731
        self.assertEqual({p.name for p in self.b.resolve(core.Choice("p")).parts if p.follows},
                         {"help-1", "help-2", "help-3", "tab"})
        self.assertEqual(gone(), set())
        self.assertEqual(gone("user-1"), {"user-1"})
        self.assertEqual(gone("user-1", "user-2"), {"user-1", "user-2", "help-1", "help-2"})

    def test_app_the_firmware_starts_stays(self):
        self.assertIn("starts it itself", self.refused("app-ui")[0])

    def test_the_firmwares_own_program_stays(self):
        self.assertEqual(self.refused("main"), ["main can't be left out: it is this firmware's own program."])

    def test_a_part_of_the_firmwares_own_takes_its_options_along(self):
        r = self.b.resolve(core.Choice("p", without=["main-extra"]))
        self.assertEqual([p.name for p in r.removed], ["main-extra"])
        self.assertEqual(r.product.get("options"), {})

    def test_a_part_says_what_else_changes_without_it(self):
        with open(os.path.join(self.d, "extra/component.toml"), "a") as f:
            f.write('[without]\nstored = ["ui.mapp"]\nui = { large_text = false }\n')
        r = self.b.resolve(core.Choice("p", without=["main-extra"]))
        self.assertEqual([x["name"] for x in r.product["resource"]], ["m.mmod"])
        self.assertEqual(r.product["ui"], {"large_text": False})
        self.assertTrue(r.remade)
        r.cfg.image = {"code_base": 0, "code_limit": 9, "data_base": 0, "data_limit": 9, "slot_size": 9}
        self.assertEqual({x.state for x in self.b.limits(r)}, {core.UNKNOWN})      # never an estimate that may be wrong
        self.assertFalse(self.b.resolve(core.Choice("p", without=["free"])).remade)

    def test_too_large_in_plain_words(self):
        ld = "ld: region `CODE' overflowed by 10724 bytes"
        self.assertEqual(self.b._overflow([ld, "make: *** [Makefile:1: build/x/x.elf] Error 1"], "x"), {"program code": 10724})
        # an app's own regions, or a second failure, is not the firmware's limit
        self.assertEqual(self.b._overflow([ld, "make: *** [Makefile:1: build/x/apps/ui.elf] Error 1"], "x"), {})
        self.assertEqual(self.b._overflow([ld, "make: *** [Makefile:1: build/x/x.elf] Error 1", "make: *** [m: y] Error 1"], "x"), {})
        self.assertEqual(core.TooLarge({"program code": 10724}).reasons, ["It doesn't fit: 10.5 KB too much program code."])

    def test_what_else_makes_room(self):
        os.makedirs(os.path.join(self.d, "build/c"))
        open(os.path.join(self.d, "build/c/c.map"), "w").close()
        cost = {"free": (3000, 10), "zeta": (2000, 500), "main-extra": (900, 0)}
        self.b.linked = lambda build, parts: self.assertEqual(build, "c") or {p.name: cost.get(p.name, (0, 0)) for p in parts}
        r = self.b.resolve(core.Choice("p", "c", ["mod-m"]))
        one = self.b._advice(r, {"program code": 1500})
        self.assertEqual([x.split(":")[0].strip() for x in one[1:]], ["zeta", "free"])       # the smallest that is enough first
        self.assertEqual(self.b._advice(r, {"program code": 4500})[1:], ["  free and zeta: frees 4.9 KB program code"])
        self.assertIn("isn't enough", self.b._advice(r, {"program code": 99999})[0])
        os.remove(os.path.join(self.d, "build/c/c.map"))
        self.assertEqual(self.b._advice(r, {"program code": 1}), [])                          # no figures, no advice

    def test_linked_part_changes_the_base(self):
        self.assertFalse(self.b.joinable(self.b.resolve(core.Choice("p", without=["free"]))))

    def test_unknown_names(self):
        self.assertEqual(self.refused("nope"), ["nope is not in this firmware, so it can't be left out."])
        for bad in ("p", "../x", "A", "a b", "x" * 25):
            self.assertTrue(self.refused(name=bad), bad)
        with self.assertRaises(core.Refused):
            self.b.resolve(core.Choice("q"))

    def test_optional(self):
        o = self.b.optional("p")
        self.assertEqual({n for n, why in o.items() if why is None}, {"zeta", "free", "mod-m", "main-extra"})

    def test_choice_file(self):
        f = os.path.join(self.d, "c.toml")
        core.save_choice(f, core.Choice("products/p/image.toml", "mine", ["zeta", "free"]))
        c = core.load_choice(f)
        self.assertEqual((c.base, c.name, c.without), ("products/p/image.toml", "mine", ["free", "zeta"]))
        for bad in ("[x]\n", '[choice]\nbase = "p"\nwith = []\n', '[choice]\nbase = "p"\nwithout = "a"\n'):
            with open(f, "w") as o:
                o.write(bad)
            with self.assertRaises(core.Refused):
                core.load_choice(f)

    def test_toml_round_trip(self):
        d = {"a": {"s": 'q"\\\n\u00e9', "n": 5, "t": True, "l": ["x", 1], "d": {"hero": "0:.", "x y": ""}},
             "r": [{"n": 1}, {"n": 2}]}
        self.assertEqual(tomllib.loads(core.to_toml(d)), d)

    def test_figures_are_unknown_before_a_build(self):
        r = self.b.resolve(core.Choice("p"))
        r.cfg.image.update(code_base=0, code_limit=10, data_base=0, data_limit=10, slot_size=10)
        self.assertEqual({x.state for x in self.b.limits(r)}, {core.UNKNOWN})


class Project(unittest.TestCase):
    """a firmware in a folder of its own, with MUNIX inside it"""
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.home, self.munix = t.name, os.path.join(t.name, "munix")
        for n in ("gen", "datafile", "mkimage", "appfit", "mkmod", "hardware", "stackcheck"):
            os.makedirs(os.path.join(self.munix, "tools"), exist_ok=True)
            shutil.copy(os.path.join(ROOT, "tools", n + ".py"), os.path.join(self.munix, "tools"))
        shutil.copy(os.path.join(ROOT, "NOTICE"), self.munix)
        for f, text in FILES.items():
            self.put("munix/" + f, text)
        self.put("munix/.git", "gitdir: ../.git/modules/munix\n")
        self.put("image.toml", '[product]\nname = "a-name-of-20-letters"\nmain = "own"\nboard = "boards/b/board.toml"\n'
                               'components = ["a", "z", "parts/own", "parts/docs"]\n')
        self.put("parts/own/component.toml", '[component]\nname = "own"\nlayer = "product"\nrequires = ["a"]\n' + OWN)
        self.put("parts/docs/component.toml", '[component]\nname = "docs"\nlayer = "service"\n' + OWN)
        self.b = core.Builder(self.munix, self.home)

    def put(self, name, text):
        p = os.path.join(self.home, name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)

    def why(self, *without, **kw):
        with self.assertRaises(core.Refused) as e:
            self.b.resolve(core.Choice("image.toml", without=list(without), **kw))
        return e.exception.reasons

    def test_only_its_own_firmware(self):
        self.assertEqual(list(self.b.bases()), ["image.toml"])
        self.assertEqual(self.b.find_base(), "image.toml")
        self.assertEqual(self.b.build_name("image.toml"), os.path.basename(self.home))      # as the Makefile calls it
        with self.assertRaises(core.Refused):
            self.b.find_base("p")                 # MUNIX's own
        self.put("products/two/image.toml", '[product]\nname = "two"\n')
        with self.assertRaises(core.Refused) as e:
            self.b.find_base()
        self.assertEqual(e.exception.reasons, ["Say which firmware. There are: a-name-of-20-letters, two"])

    def test_parts_of_both(self):
        r = self.b.resolve(core.Choice("image.toml", without=["zeta", "docs"]))
        self.assertEqual([(p.name, p.dir) for p in r.parts], [("alpha", "a"), ("own", "parts/own")])
        self.assertEqual(r.choice.name, "a-name-of-20-lett-custom")     # the longest name fits the image's header
        self.assertEqual(self.why("own"), ["own can't be left out: it is this firmware's own program."])
        self.assertEqual(self.why("alpha"), ["Alpha can't be left out: zeta needs it.", "Alpha can't be left out: own needs it."])
        self.assertIn("belongs to a firmware", self.why(name="p")[0])  # a folder below build/ that one of MUNIX's can need

    def test_a_name_taken_twice(self):
        self.put("a/component.toml", "")
        self.assertIn("is in the project and in MUNIX", self.why()[0])

    def test_what_a_build_is_made_of(self):
        """a change in either folder counts, a part called docs too; what git and make keep there doesn't"""
        now = lambda: core.Builder(self.munix, self.home).source_id()  # noqa: E731
        first = now()
        for n in ("build/x", "munix/build/x", ".git/HEAD", "munix/.git"):
            self.put(n, "changed")
            self.assertEqual(now(), first, n)
        for n in ("parts/docs/x.c", "image.toml", "munix/a/x.c"):
            self.put(n, "changed")
            self.assertNotEqual(now(), first, n)
            first = now()


class ThisRepository(unittest.TestCase):
    def test_a_driver_left_out_is_named(self):
        """so that the build's hardware rule takes it for a choice, not for one that was forgotten"""
        b = core.Builder(ROOT)
        for base in b.bases():
            self.assertNotIn("left_out", b.resolve(core.Choice(base), full=False).product["product"])
            for name, why in b.optional(base).items():
                if why is None:
                    r = b.resolve(core.Choice(base, "driver-test", [name]), full=False)
                    self.assertEqual(r.product["product"].get("left_out", []), sorted(p.name for p in r.removed if p.meta.get("drives")))

    def test_every_firmware_resolves_whole(self):
        b = core.Builder(ROOT)
        self.assertTrue(b.bases())
        for base in b.bases():
            r = b.resolve(core.Choice(base))
            self.assertEqual(r.product, b.gen.load_toml(os.path.join(ROOT, base)))

    def test_app_fits_are_asked_as_the_build_asks(self):
        """every app that names its arena: the entry gen.py writes for it is understood, with the memory it borrows"""
        self.assertEqual(core.fit_args("x.mapp:x:3968"), ("x", ["3968", "--name", "x.mapp"]))
        self.assertEqual(core.fit_args("x.mapp:x:3968:2:128"), ("x", ["3968", "--name", "x.mapp", "--pool", "2", "--guard", "128"]))
        b = core.Builder(ROOT)
        fits = [e for base in b.bases() for e in b._vars(b.resolve(core.Choice(base)), "x")["GEN_RES_FITS"].split()]
        self.assertTrue(fits)
        for e in fits:
            self.assertEqual(core.fit_args(e)[0], e.split(":")[1])

    def test_no_product_board_or_part_is_named(self):
        b = core.Builder(ROOT)
        text = ""
        for n in ("core.py", "munix-builder.py"):
            with open(os.path.join(ROOT, "builder", n)) as f:
                text += f.read()
        for base in b.bases():
            product = b.gen.load_toml(os.path.join(ROOT, base))
            for n in [product["product"]["name"]] + [p.name for p in b.parts(product) if "-" in p.name and p.name not in b.gen.LAYERS]:
                self.assertNotIn(n, text)


def addresses(data):
    """web addresses in a file, as plain and as 16-bit text: a site can move, a firmware on a device keeps what it says"""
    pat = rb"(?i)https?:/|www\.|[a-z0-9-]{3,}\.(?:dev|com|org|net)\b"
    wide = b"\n".join(m[0][::2] for m in re.finditer(rb"(?:[\x20-\x7e]\0){6,}", data))
    return sorted({m[0] for d in (data, wide) for m in re.finditer(pat, d)})


class NoAddress(unittest.TestCase):
    def test_found(self):
        self.assertEqual(addresses(b"\1\2see https://example.org/x\0"), [b"example.org", b"https:/"])
        self.assertEqual(addresses("\u4e00 at example.org \u4e00".encode("utf-16-le")), [b"example.org"])
        self.assertEqual(addresses(b"Search online for MUNIX apps. SONG.FLAC, main.c"), [])


@unittest.skipUnless(os.environ.get("BUILDER_BUILD"), "real builds only with BUILDER_BUILD=1")
class Real(unittest.TestCase):
    @staticmethod
    def sha(path):
        with open(path, "rb") as f:
            return hashlib.sha256(f.read()).hexdigest()

    def test_a_folder_of_its_own(self):
        """an empty firmware beside MUNIX: the builder and a plain `make` give the same file, and a part of it can go"""
        import subprocess
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import new_project
        with tempfile.TemporaryDirectory(dir=os.path.dirname(ROOT)) as top:
            d = os.path.join(top, "small")
            new_project.make(d)
            os.remove(os.path.join(d, "Makefile"))        # (its one line names munix/, and here MUNIX lies elsewhere)
            os.makedirs(os.path.join(d, "parts", "extra"))
            with open(os.path.join(d, "parts", "extra", "component.toml"), "w") as f:
                f.write('[component]\nname = "extra"\nlayer = "service"\nsources = ["extra.c"]\n' + OWN)
            with open(os.path.join(d, "parts", "extra", "extra.c"), "w") as f:
                f.write('const char extra_text[] = "extra";\n')
            with open(os.path.join(d, "image.toml")) as f:
                text = f.read()
            with open(os.path.join(d, "image.toml"), "w") as f:
                f.write(text.replace('"parts/small"]', '"parts/small", "parts/extra"]'))
            b = core.Builder(ROOT, d)
            b.build_base("small")
            image = b.path("build", "small", "SMALL.IMG")
            linked = lambda n: "LOAD build/" + n + "/obj/parts/extra/extra.c.o" in open(b.path("build", n, n + ".map")).read()  # noqa: E731
            self.assertTrue(linked("small"))
            first = self.sha(image)
            os.remove(image)
            subprocess.run(["make", "-f", os.path.join(ROOT, "project.mk")], cwd=d, check=True, capture_output=True)
            self.assertEqual(self.sha(image), first)
            r = b.resolve(core.Choice("small", without=["extra"]))
            self.assertTrue(os.path.isfile(b.build(r)))
            self.assertFalse(linked("small-custom"))
            self.assertTrue(all(x.state == core.MEASURED for x in b.limits(r)[:3]))

    def test_joined_is_compiled(self):
        b = core.Builder(ROOT)
        for base in b.bases():
            name = os.path.basename(os.path.dirname(base))
            if not b.is_built(name):
                b.build_base(base)
            r = b.resolve(core.Choice(base))
            fig = {x.name: x for x in b.limits(r)}
            linked = b.linked(name, r.parts)
            for i, n in enumerate(("program code", "permanent memory")):
                self.assertLessEqual(abs(sum(x[i] for x in linked.values()) + b.together(name)[i] - fig[n].used), fig[n].used // 50, (base, n))
            for part in [n for n, why in b.optional(base).items() if why is None]:
                r = b.resolve(core.Choice(base, "builder-test", [part]))
                if not b.joinable(r):
                    continue
                before = [(x.name, x.used) for x in b.limits(r)]
                with tempfile.TemporaryDirectory() as d:
                    j = self.sha(b.join(r, os.path.join(d, "j")))
                image = b.build(r)               # (each into the same folder: an image left from the last one shows)
                c = self.sha(image)
                with open(image, "rb") as f:
                    self.assertEqual(addresses(f.read()), [], part)
                self.assertEqual(j, c, part)
                self.assertEqual(before, [(x.name, x.used) for x in b.limits(r)], part)


if __name__ == "__main__":
    unittest.main()
