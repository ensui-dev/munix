# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Unit tests for the provenance and licence checks (tools/gen.py: D-003,
D-003a, D-012, D-013) and the post-link check (tools/linkcheck.py)."""
import copy
import glob
import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import gen  # noqa: E402
import linkcheck  # noqa: E402

from test_gen import BOARD, PRODUCT, SOC  # noqa: E402


def own(name, layer="test", licence="GPL-2.0-only", **kw):
    m = {"name": name, "layer": layer, "origin": "own", "licence": licence, "sources": []}
    m.update(kw)
    return {"component": m}


def tp(name="foo", layer="codec-module", licence="BSD-3-Clause", **kw):
    m = {"name": name, "layer": layer, "origin": "third-party", "licence": licence,
         "upstream": "https://example.org/foo.git", "version": "v1.0", "decision": "D-099",
         "tests": "docs/tests/foo.md", "vendor_dir": f"third_party/{name}",
         "sources": ["src/a.c"], "include": ["include"]}
    m.update(kw)
    return {"component": m}


def write(path, text, mode="w"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, mode) as f:
        f.write(text)


class ManifestChecks(unittest.TestCase):
    """Pure manifest checks, through gen.resolve()."""

    def resolve(self, comps):
        return gen.resolve(copy.deepcopy(SOC), copy.deepcopy(BOARD), comps, copy.deepcopy(PRODUCT))

    def assertGenError(self, comps, needle):
        with self.assertRaises(gen.GenError) as cm:
            self.resolve(comps)
        self.assertTrue(any(needle in e for e in cm.exception.errors),
                        f"{needle!r} not in {cm.exception.errors}")

    def test_layer_sets_defined_once(self):
        for lay in ("kernel", "hal", "soc-driver", "device-driver", "board", "service", "coreb-exec"):
            self.assertIn(lay, gen.KERNEL_SIDE_LAYERS)
        for lay in ("codec-module", "app", "sdk"):
            self.assertNotIn(lay, gen.KERNEL_SIDE_LAYERS)
        self.assertEqual(set(gen.LAYER_CLASS), set(gen.LAYERS))

    def test_origin_required(self):
        c = own("a")
        del c["component"]["origin"]
        self.assertGenError([c], "origin must be")

    def test_origin_value(self):
        self.assertGenError([own("a", origin="borrowed")], "origin must be")

    def test_third_party_fields_required(self):
        for key in gen.THIRD_PARTY_KEYS:
            with self.subTest(key=key):
                c = tp()
                del c["component"][key]
                self.assertGenError([c], f"needs {key!r}" if key != "licence" else "no SPDX licence")

    def test_third_party_field_formats(self):
        self.assertGenError([tp(upstream="example.org/foo")], "is not a URL")
        self.assertGenError([tp(decision="13")], "is not a decision id")
        self.assertGenError([tp(vendor_dir="vendor/foo")], "must be third_party/<name>")
        self.assertGenError([tp(vendor_dir="third_party/foo/sub")], "must be third_party/<name>")
        self.assertGenError([tp(vendor_dir="third_party/..")], "must be third_party/<name>")

    def test_unknown_spdx_rejected(self):
        self.assertGenError([tp(licence="WTFPL")], "unknown SPDX licence id 'WTFPL'")
        self.assertGenError([own("a", licence="Apache2")], "unknown SPDX")

    def test_unsupported_expression_rejected(self):
        self.assertGenError([tp(licence="GPL-2.0-or-later WITH Classpath-exception-2.0")], "unsupported")
        self.assertGenError([tp(licence="(MIT OR ISC)")], "unsupported")
        self.assertGenError([tp(licence="GPL-2.0+")], "unsupported")

    def test_deprecated_gpl2_id_rejected_everywhere(self):
        for layer in gen.LAYERS:
            with self.subTest(layer=layer):
                self.assertGenError([tp(layer=layer, licence="GPL-2.0")], "rejected")
                self.assertGenError([own("a", layer=layer, licence="GPL-2.0")], "rejected")

    def test_third_party_gpl_rejected_on_kernel_side(self):
        # third-party GPL code would not carry the MUNIX module exception (D-003)
        for layer in sorted(gen.KERNEL_SIDE_LAYERS):
            for lic in ("GPL-2.0-only", "Apache-2.0"):
                with self.subTest(layer=layer, lic=lic):
                    self.assertGenError([tp(layer=layer, licence=lic)], "not allowed")

    def test_gpl2_only_and_apache_allowed_in_modules_and_apps(self):
        for layer in ("codec-module", "app"):
            for lic in ("GPL-2.0-only", "Apache-2.0"):
                with self.subTest(layer=layer, lic=lic):
                    self.assertEqual(gen.check_manifest_provenance(
                        tp(layer=layer, licence=lic)["component"]), [])

    def test_copyleft_rejected_on_kernel_side(self):
        for layer in sorted(gen.KERNEL_SIDE_LAYERS):
            for lic in ("GPL-3.0-only", "LGPL-2.1-or-later", "GPL-2.0-or-later"):
                with self.subTest(layer=layer, lic=lic):
                    self.assertGenError([tp(layer=layer, licence=lic)], "not allowed")

    def test_copyleft_allowed_in_codec_module(self):
        for lic in ("GPL-2.0-or-later", "GPL-3.0-or-later", "LGPL-3.0-only"):
            self.assertEqual(gen.check_manifest_provenance(tp(licence=lic)["component"]), [])

    def test_permissive_allowed_on_kernel_side(self):
        for lic in ("MIT", "BSD-2-Clause", "BSD-3-Clause", "ISC", "Zlib", "0BSD", "MIT-0"):
            with self.subTest(lic=lic):
                self.assertEqual(gen.check_manifest_provenance(tp(layer="kernel", licence=lic)["component"]), [])

    DATA = [{"files": ["t.bin"], "command": "tools/t.py third_party/foo/t.txt --out {out}/t.bin", "deps": ["third_party/foo/t.txt"]}]

    def data(self, product=None, **kw):
        """-> what resolve says to a data component whose file is stored"""
        c = tp(layer="data", licence="CC-BY-SA-4.0")
        c["component"] = {k: v for k, v in c["component"].items() if k not in ("sources", "include")} | kw.pop("meta", {})
        c["generated"] = copy.deepcopy(self.DATA)
        c.update(kw)
        p = copy.deepcopy(PRODUCT) | (product if product is not None else {"resource": [{"name": "t.bin", "generated": "foo:t.bin"}]})
        try:
            gen.resolve(copy.deepcopy(SOC), copy.deepcopy(BOARD), [own("a"), c], p)
        except gen.GenError as e:
            return e.errors
        return []

    def test_share_alike_only_for_data(self):
        self.assertEqual(self.data(), [])
        for layer in gen.LAYERS:
            for origin in gen.ORIGINS:
                with self.subTest(layer=layer, origin=origin):
                    errs, elected = gen.licence_check("CC-BY-SA-4.0", layer, origin)
                    self.assertEqual((bool(errs), elected), (False, ["CC-BY-SA-4.0"]) if (layer, origin) == ("data", "third-party") else (True, None))
        for lic in ("Apache-2.0", "GPL-2.0-only", "LGPL-2.1-only"):
            self.assertTrue(any("not allowed" in e for e in self.data(meta={"licence": lic})), lic)

    def test_data_is_no_code(self):
        for k, v in {"sources": ["a.c"], "include": ["."], "fast": ["a.c"], "helpers": ["a.c"], "uses": ["x"], "parks": ["x"], "requires": ["a"],
                     "ldscript": "x.ld", "unit": "u", "core": "a"}.items():
            self.assertTrue(any(f"data has no {k!r}" in e for e in self.data(meta={k: v})), k)
        for k in ("irq", "exception", "pin", "dma", "buffer"):
            self.assertTrue(any(f"data has no [{k}]" in e for e in gen.check_data({"component": {"name": "foo"}, k: [{}]}, "foo", [])), k)
        for k in ("piece", "module", "app", "options"):
            self.assertTrue(any(f"data has no [{k}]" in e for e in gen.check_data({"component": {"name": "foo"}, k: {}}, "foo", [])), k)
        for k in ("compile", "include"):
            self.assertTrue(any(f"has no {k!r}" in e for e in self.data(generated=[dict(self.DATA[0], **{k: ["t.bin"]})])), k)

    def test_data_nobody_stores(self):
        self.assertTrue(any("no [[resource]]" in e for e in self.data(product={})))

    def test_data_is_in_no_unit(self):
        # with an incompatible licence on purpose: only its being in no unit keeps it from being named
        d = tp(layer="data", licence="CC-BY-SA-4.0")
        self.assertEqual(gen.unit_of(d["component"]), "")
        self.assertEqual(gen.unit_of(dict(d["component"], unit="kernel image")), "")
        bad = gen.GPL2_ONLY_INCOMPATIBLE
        try:
            gen.GPL2_ONLY_INCOMPATIBLE = bad | {"CC-BY-SA-4.0"}
            self.assertEqual(gen.check_unit_compat([own("a"), d, own("b", layer="data")]), [])
        finally:
            gen.GPL2_ONLY_INCOMPATIBLE = bad

    def test_sdk_must_be_mit(self):
        self.assertGenError([own("s", layer="sdk", licence="Apache-2.0")], "not allowed")
        self.assertGenError([tp(layer="sdk", licence="BSD-3-Clause")], "not allowed")
        self.resolve([own("s", layer="sdk", licence="MIT")])

    def test_own_kernel_code_is_gpl2_only(self):
        self.assertGenError([own("k", layer="kernel", licence="MIT")], "not allowed for own code")
        self.assertGenError([own("k", layer="kernel", licence="Apache-2.0")], "not allowed for own code")
        self.resolve([own("k", layer="kernel")])

    def test_unit_compat_separate_units_ok(self):
        # an Apache-2.0 codec module next to the GPL-2.0-only kernel: separate programs
        self.resolve([own("k", layer="kernel"),
                      tp("aac", licence="Apache-2.0"),
                      own("aacglue", layer="codec-module", licence="Apache-2.0", unit="aac")])

    def test_unit_compat_gpl2_with_apache_in_one_unit(self):
        self.assertGenError([own("glue", layer="codec-module", unit="aac"),
                             tp("aac", licence="Apache-2.0")],
                            "GPL-2.0-only (glue) cannot be linked with aac (Apache-2.0)")

    def test_unit_compat_gpl2_with_gplv3_and_lgplv3(self):
        for lic in ("GPL-3.0-only", "GPL-3.0-or-later", "LGPL-3.0-only", "LGPL-3.0-or-later"):
            with self.subTest(lic=lic):
                self.assertGenError([own("m", layer="codec-module"),
                                     tp("lib", licence=lic, unit="m")], "cannot be linked")

    def test_unit_compat_gpl2_or_later_fine(self):
        self.resolve([own("m", layer="codec-module"),
                      tp("lib", licence="GPL-2.0-or-later", unit="m")])

    def test_or_expression_elects_allowed_alternative(self):
        errs, elected = gen.licence_check("GPL-2.0-only OR MIT", "kernel", "third-party")
        self.assertEqual((errs, elected), ([], ["MIT"]))
        errs, _ = gen.licence_check("MIT AND GPL-3.0-only", "kernel", "third-party")
        self.assertTrue(errs)
        self.assertGenError([tp(licence="MIT OR WTFPL")], "unknown SPDX")


class Tree:
    """A throw-away repo root with one vendored tree third_party/foo/."""

    def __init__(self, t):
        self.root = t
        self.vdir = os.path.join(t, "third_party", "foo")
        write(os.path.join(self.vdir, "src", "a.c"), "int a(void) { return 1; }\n")
        write(os.path.join(self.vdir, "include", "a.h"), "int a(void);\n")
        write(os.path.join(self.vdir, "LICENSE"), "BSD 3-Clause text\n")
        write(os.path.join(self.vdir, "NOTICE"), "foo upstream notice line\n")
        write(os.path.join(t, "docs", "tests", "foo.md"), "test evidence\n")
        os.makedirs(os.path.join(t, "own"), exist_ok=True)

    def entry(self, **kw):
        e = {"name": "foo", "decision": "D-099", "version": "v1.0",
             "sha256": gen.vendor_hash(self.vdir), "layers": ["codec-module", "kernel"]}
        e.update(kw)
        return {"foo": e}

    def check(self, comps, registry, dirs=None):
        dirs = dirs or [self.vdir if c["component"].get("origin") == "third-party"
                        else os.path.join(self.root, "own") for c in comps]
        return gen.check_provenance(comps, dirs, self.root, registry)


class RegistryChecks(unittest.TestCase):
    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.t = Tree(self._t.name)

    def tearDown(self):
        self._t.cleanup()

    def assertErr(self, errs, needle):
        self.assertTrue(any(needle in e for e in errs), f"{needle!r} not in {errs}")

    def test_clean_third_party_passes(self):
        self.assertEqual(self.t.check([tp()], self.t.entry()), [])
        self.assertEqual(self.t.check([tp(layer="kernel", licence="MIT")], self.t.entry()), [])

    def test_kernel_side_without_approval(self):
        for layer in sorted(gen.KERNEL_SIDE_LAYERS):
            with self.subTest(layer=layer):
                self.assertErr(self.t.check([tp(layer=layer, licence="MIT")], {}),
                               "without an approved exception")

    def test_module_without_registration(self):
        self.assertErr(self.t.check([tp()], {}), "not registered")

    def test_data_is_registered_and_read_by_its_own_rules_only(self):
        d = tp(layer="data", licence="CC-BY-SA-4.0", sources=[], include=[])
        reg = {"foo": dict(self.t.entry()["foo"], layers=["data"])}
        self.assertErr(self.t.check([d], {}), "not registered")
        self.assertEqual(self.t.check([dict(d, generated=ManifestChecks.DATA)], reg), [])
        other = lambda **g: self.t.check([d, dict(own("k"), generated=[{"files": ["x"], "command": "tools/t.py", **g}])], reg)  # noqa: E731
        self.assertEqual(other(deps=["third_party/foo2/t.txt"]), [])
        self.assertErr(other(deps=["third_party/foo/t.txt"]), "only its own rules")
        self.assertErr(other(command="tools/t.py third_party/foo/t.txt"), "only its own rules")
        for way in ("./third_party/foo/t.txt", "tools/../third_party/foo/t.txt", "third_party/foo", os.path.join(self.t.root, "third_party/foo/t.txt")):
            self.assertErr(other(deps=[way]), "only its own rules")

    def test_version_and_decision_mismatch(self):
        self.assertErr(self.t.check([tp(version="v1.1")], self.t.entry()), "version 'v1.1' does not match")
        self.assertErr(self.t.check([tp(decision="D-100")], self.t.entry()), "decision 'D-100' does not match")

    def test_layer_not_allowed(self):
        self.assertErr(self.t.check([tp(layer="service", licence="MIT")], self.t.entry()),
                       "layer 'service' not allowed")

    def test_edit_in_place_breaks_hash(self):
        reg = self.t.entry()
        write(os.path.join(self.t.vdir, "src", "a.c"), "int a(void) { return 2; }\n")
        self.assertErr(self.t.check([tp()], reg), "hash")

    def test_new_patch_breaks_hash_until_registered(self):
        reg = self.t.entry()
        write(os.path.join(self.t.vdir, "patches", "0001-x.patch"), "--- a\n+++ b\n")
        self.assertErr(self.t.check([tp()], reg), "patches/")
        self.assertEqual(self.t.check([tp()], self.t.entry()), [])

    def test_missing_test_notes(self):
        os.remove(os.path.join(self.t.root, "docs", "tests", "foo.md"))
        self.assertErr(self.t.check([tp()], self.t.entry()), "test-evidence notes")

    def test_source_outside_vendor_dir(self):
        self.assertErr(self.t.check([tp(sources=["../../own/x.c"])], self.t.entry()),
                       "outside vendor_dir")
        self.assertErr(self.t.check([tp(include=["../../own"])], self.t.entry()),
                       "outside vendor_dir")

    def test_own_component_with_vendored_source(self):
        self.assertErr(self.t.check([own("k", sources=["../third_party/foo/src/a.c"])], {}),
                       "inside third_party/")

    def test_missing_vendor_tree(self):
        shutil.rmtree(self.t.vdir)
        self.assertErr(self.t.check([tp()], {"foo": dict(name="foo", decision="D-099", version="v1.0",
                                                          sha256="0" * 64, layers=["codec-module"])}),
                       "does not exist")

    def test_registry_parsing(self):
        good = {"name": "foo", "decision": "D-099", "version": "v1", "sha256": "a" * 64,
                "layers": ["kernel"]}
        self.assertIn("foo", gen.parse_registry({"approved": [good]}))
        cases = [({k: v for k, v in good.items() if k != "version"}, "lacks 'version'"),
                 (dict(good, sha256="ABC"), "sha256 must be"),
                 (dict(good, decision="x"), "bad decision id"),
                 (dict(good, layers=["kernal"]), "unknown layer")]
        for e, needle in cases:
            with self.subTest(needle=needle):
                with self.assertRaises(gen.GenError) as cm:
                    gen.parse_registry({"approved": [e]})
                self.assertErr(cm.exception.errors, needle)
        with self.assertRaises(gen.GenError) as cm:
            gen.parse_registry({"approved": [good, good]})
        self.assertErr(cm.exception.errors, "listed twice")

    def test_repo_registry_loads(self):
        self.assertIsInstance(gen.load_registry(ROOT), dict)


class VendorHash(unittest.TestCase):
    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.t = self._t.name

    def tearDown(self):
        self._t.cleanup()

    def make(self, name, files):
        d = os.path.join(self.t, name)
        for rel, data in files:
            write(os.path.join(d, *rel.split("/")), data, "wb")
        return d

    FILES = [("b.c", b"b\n"), ("a/x.h", b"x\n"), ("a/y.h", b""), ("patches/0001.patch", b"p\n")]

    def test_format_is_pinned(self):
        d = self.make("t", self.FILES)
        h = hashlib.sha256(b"munix-vendor-tree-v1\0")
        for rel, data in sorted(self.FILES, key=lambda f: f[0].encode()):
            h.update(rel.encode() + b"\0" + str(len(data)).encode() + b"\0" + data)
        self.assertEqual(gen.vendor_hash(d), h.hexdigest())

    def test_independent_of_creation_order_mtime_and_mode(self):
        a = self.make("a", self.FILES)
        b = self.make("b", list(reversed(self.FILES)))
        os.utime(os.path.join(b, "b.c"), (0, 0))
        os.chmod(os.path.join(b, "b.c"), 0o755)
        self.assertEqual(gen.vendor_hash(a), gen.vendor_hash(b))
        self.assertEqual(gen.vendor_hash(a), gen.vendor_hash(a))

    def test_sensitive_to_content_names_and_new_files(self):
        base = gen.vendor_hash(self.make("a", self.FILES))
        self.assertNotEqual(base, gen.vendor_hash(self.make("b", [("b.c", b"B\n")] + self.FILES[1:])))
        self.assertNotEqual(base, gen.vendor_hash(self.make("c", [("c.c", b"b\n")] + self.FILES[1:])))
        self.assertNotEqual(base, gen.vendor_hash(self.make("d", self.FILES + [("e", b"")])))
        # moving bytes between path and contents must not collide
        self.assertNotEqual(gen.vendor_hash(self.make("e", [("ab", b"c")])),
                            gen.vendor_hash(self.make("f", [("a", b"bc")])))

    def test_vendorignore(self):
        a = self.make("a", self.FILES)
        b = self.make("b", self.FILES + [("build/out.o", b"junk"), ("x.orig", b"junk")])
        write(os.path.join(a, ".vendorignore"), "# ignored\nbuild/\n*.orig\n")
        write(os.path.join(b, ".vendorignore"), "# ignored\nbuild/\n*.orig\n")
        self.assertEqual(gen.vendor_hash(a), gen.vendor_hash(b))
        self.assertNotIn("build/out.o", gen.vendor_files(b))
        self.assertIn(".vendorignore", gen.vendor_files(b))

    def test_vendorignore_cannot_hide_patches(self):
        d = self.make("a", self.FILES)
        write(os.path.join(d, ".vendorignore"), "patches\n*.patch\n.vendorignore\n")
        self.assertIn("patches/0001.patch", gen.vendor_files(d))
        self.assertIn(".vendorignore", gen.vendor_files(d))

    @unittest.skipUnless(hasattr(os, "symlink"), "no symlinks")
    def test_symlink_rejected(self):
        d = self.make("a", self.FILES)
        os.symlink("b.c", os.path.join(d, "link.c"))
        with self.assertRaises(gen.GenError):
            gen.vendor_hash(d)

    def test_cli_prints_hash(self):
        d = self.make("a", self.FILES)
        buf = io.StringIO()
        with redirect_stdout(buf):
            self.assertEqual(gen.main(["--hash-vendor", d]), 0)
        self.assertEqual(buf.getvalue().strip(), gen.vendor_hash(d))

    @unittest.skipUnless(shutil.which("patch"), "no patch(1)")
    def test_apply_vendor(self):
        d = self.make("a", [("src/a.c", b"int a = 1;\n"),
                            ("patches/0001-a.patch",
                             b"--- a/src/a.c\n+++ b/src/a.c\n@@ -1 +1 @@\n-int a = 1;\n+int a = 2;\n")])
        before = gen.vendor_hash(d)
        out = os.path.join(self.t, "out")
        gen.apply_vendor(d, out)
        with open(os.path.join(out, "src", "a.c")) as f:
            self.assertEqual(f.read(), "int a = 2;\n")
        self.assertEqual(gen.vendor_hash(d), before)          # never edited in place
        self.assertFalse(os.path.exists(os.path.join(out, "patches")))
        with open(os.path.join(out, ".applied")) as f:
            self.assertEqual(f.read().strip(), before)
        write(os.path.join(d, "patches", "0002-bad.patch"),
              "--- a/src/a.c\n+++ b/src/a.c\n@@ -1 +1 @@\n-nothing\n+x\n")
        with self.assertRaises(gen.GenError):
            gen.apply_vendor(d, out)


class SdkPurity(unittest.TestCase):
    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.root = self._t.name
        self.kdir = os.path.join(self.root, "kernel")
        self.sdir = os.path.join(self.root, "sdk")
        write(os.path.join(self.kdir, "include", "kern.h"), "/* Apache */\n")
        write(os.path.join(self.root, "arch", "armv7m", "include", "armv7m.h"), "/* Apache */\n")
        write(os.path.join(self.sdir, "include", "sys.h"), '#include "own.h"\n')
        write(os.path.join(self.sdir, "include", "own.h"), "/* MIT */\n")
        self.kern = own("kern", layer="kernel", include=["include"], provides=["syscalls"])

    def tearDown(self):
        self._t.cleanup()

    def check(self, sdk_meta):
        sdk = own("libsys", layer="sdk", licence="MIT", include=["include"])
        sdk["component"].update(sdk_meta)
        return gen.check_provenance([self.kern, sdk], [self.kdir, self.sdir], self.root, {})

    def assertErr(self, errs, needle):
        self.assertTrue(any(needle in e for e in errs), f"{needle!r} not in {errs}")

    def test_clean_sdk(self):
        self.assertEqual(self.check({}), [])

    def test_include_dir_in_apache_component(self):
        self.assertErr(self.check({"include": ["include", "../kernel/include"]}), "SDK include dir")

    def test_requires_apache_provider(self):
        self.assertErr(self.check({"requires": ["syscalls"]}), "SDK requires 'syscalls'")

    def test_header_includes_kernel_header(self):
        write(os.path.join(self.sdir, "include", "bad.h"), "#include <kern.h>\n")
        self.assertErr(self.check({}), "includes 'kern.h' from kern")

    def test_header_includes_global_apache_header(self):
        write(os.path.join(self.sdir, "src", "x.c"), '#  include "armv7m.h"\n')
        self.assertErr(self.check({}), "includes 'armv7m.h'")

    def test_header_includes_generated_config(self):
        write(os.path.join(self.sdir, "include", "bad.h"), '#include "config.h"\n')
        self.assertErr(self.check({}), "generated GPL-2.0-only header")


class Outputs(unittest.TestCase):
    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.t = Tree(self._t.name)
        self.comps = [own("k", layer="kernel", sources=["k.c"]), tp()]
        self.dirs = [os.path.join(self.t.root, "own"), self.t.vdir]
        self.cfg = gen.resolve(copy.deepcopy(SOC), copy.deepcopy(BOARD), self.comps,
                               copy.deepcopy(PRODUCT))

    def tearDown(self):
        self._t.cleanup()

    def test_sources_mk_builds_third_party_from_patched_copy(self):
        mk = gen.emit_sources_mk(self.cfg, self.dirs, self.t.root,
                                 os.path.join(self.t.root, "build", "p", "vendor"))
        self.assertIn("GEN_SRCS := own/k.c build/p/vendor/foo/src/a.c\n", mk)
        self.assertIn("build/p/vendor/foo/include", mk)
        self.assertNotIn("third_party/foo/src/a.c\n", mk.split("GEN_VENDOR_STAMPS")[0])
        self.assertIn("GEN_VENDOR_STAMPS := build/p/vendor/foo/.applied\n", mk)
        self.assertIn("--apply-vendor third_party/foo build/p/vendor/foo", mk)
        self.assertIn("build/p/vendor/foo/.applied: third_party/foo/LICENSE", mk)

    def test_licence_report_and_notice(self):
        rep = gen.emit_licences(self.cfg)
        self.assertIn("https://example.org/foo.git @ v1.0, D-099", rep)
        self.assertIn("Licences in this image: BSD-3-Clause, GPL-2.0-only", rep)
        notice = gen.emit_notice(self.cfg, self.t.root)
        self.assertIn(gen.OWN_COPYRIGHT, notice)
        self.assertIn("k (kernel): GNU General Public License v2.0 only", notice)
        self.assertIn(gen.MODULE_EXCEPTION_FILE, notice)
        self.assertTrue(os.path.isfile(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(gen.__file__))), gen.MODULE_EXCEPTION_FILE)))
        self.assertIn("foo upstream notice line", notice)
        self.assertIn("third_party/foo/LICENSE", notice)

    def test_notice_missing_detects_gaps(self):
        self.assertEqual(gen.notice_missing(f"{gen.OWN_COPYRIGHT}\nGNU General Public License v2.0 only\n",
                                            [own("a")]), [])
        self.assertTrue(gen.notice_missing("GNU General Public License v2.0 only", [own("a")]))
        self.assertTrue(gen.notice_missing(f"{gen.OWN_COPYRIGHT}\nApache License 2.0\n", [own("a")]))
        self.assertTrue(gen.notice_missing(gen.OWN_COPYRIGHT, [own("s", layer="sdk", licence="MIT")]))


def repo_components():
    out = []
    for path in sorted(glob.glob(os.path.join(ROOT, "**", "component.toml"), recursive=True)):
        rel = os.path.relpath(path, ROOT)
        if rel.split(os.sep)[0] in ("build", "third_party", "research"):
            continue
        out.append((rel, gen.load_toml(path)))
    return out


class RepoManifests(unittest.TestCase):
    def test_every_component_declares_origin_and_licence(self):
        comps = repo_components()
        self.assertTrue(comps)
        for rel, c in comps:
            with self.subTest(rel=rel):
                self.assertEqual(gen.check_manifest_provenance(c["component"]), [])

    def test_repo_notice_covers_own_components(self):
        with open(os.path.join(ROOT, "NOTICE"), encoding="utf-8") as f:
            notice = f.read()
        self.assertEqual(gen.notice_missing(notice, [c for _, c in repo_components()]), [])
        # the SDK is MIT (D-003a) even before it has a component
        self.assertIn(gen.LICENCE_NAMES["MIT"], notice)

    def test_t0_product_provenance(self):
        soc, board, comps, product, dirs = gen.load_product(
            os.path.join(ROOT, "tests/images/t0/image.toml"), ROOT)
        self.assertEqual(gen.check_provenance(comps, dirs, ROOT, gen.load_registry(ROOT)), [])


MAP_HEAD = """Archive member included to satisfy reference by file (symbol)

/usr/lib/gcc/arm-none-eabi/16.2.0/thumb/v7-m/nofp/libgcc.a(_udivsi3.o)
                              build/p/obj/a.c.o (__aeabi_uidiv)

Merging object attributes

"""
MAP_BODY = """Memory Configuration

Name             Origin             Length             Attributes
CODE             0x03050000         0x00038000         xr

Linker script and memory map

LOAD build/p/obj/a.c.o
LOAD build/p/obj/b.c.o
                0x03000000                        __stack_base = 0x3000000

.text           0x03050000      0x100
 *(.text .text.*)
 .text.f        0x03050000       0x20 build/p/obj/a.c.o
 .text.a_rather_long_section_name
                0x03050020       0x20 build/p/obj/b.c.o
                0x03050020                g
 *fill*         0x03050040        0x2
 .rodata.s.str1.1
                0x03050042        0x0 build/p/obj/b.c.o
                                  0x8 (size before relaxing)
 .glue_7        0x03050044        0x0 linker stubs
LOAD linker stubs
OUTPUT(build/p/p.elf elf32-littlearm)
"""
OBJS = ["build/p/obj/a.c.o", "build/p/obj/b.c.o"]


class LinkCheck(unittest.TestCase):
    def test_clean_map(self):
        self.assertEqual(linkcheck.check(MAP_BODY, OBJS), [])
        self.assertEqual(linkcheck.map_inputs(MAP_BODY), set(OBJS) | {"linker stubs"})

    def test_archive_member_rejected(self):
        bad = linkcheck.check(MAP_HEAD + MAP_BODY, OBJS)
        self.assertTrue(any("libgcc.a(_udivsi3.o)" in b for b in bad), bad)

    def test_archive_load_rejected(self):
        bad = linkcheck.check(MAP_BODY.replace("LOAD linker stubs", "LOAD /x/libc.a"), OBJS)
        self.assertTrue(any("archive /x/libc.a" in b for b in bad), bad)

    def test_startup_file_rejected(self):
        bad = linkcheck.check(MAP_BODY.replace("LOAD build/p/obj/b.c.o", "LOAD /x/crt0.o\nLOAD build/p/obj/b.c.o"),
                              OBJS)
        self.assertTrue(any("/x/crt0.o" in b for b in bad), bad)

    def test_undeclared_object_rejected(self):
        self.assertTrue(linkcheck.check(MAP_BODY, OBJS[:1]))

    def test_cli(self):
        with tempfile.TemporaryDirectory() as t:
            m = os.path.join(t, "p.map")
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                write(m, MAP_HEAD + MAP_BODY)
                self.assertEqual(linkcheck.main(["--map", m] + OBJS), 1)
                write(m, MAP_BODY)
                self.assertEqual(linkcheck.main(["--map", m] + OBJS), 0)
                write(m, "not a map")
                self.assertEqual(linkcheck.main(["--map", m] + OBJS), 2)

    def test_optimised_together(self):
        body = MAP_BODY.replace("LOAD build/p/obj/b.c.o", "LOAD build/p/x.ltrans0.ltrans.o\nLOAD build/p/obj/a.c.o.debug.temp.o\n"
                                "LOAD build/p/obj/b.c.o")
        self.assertEqual(linkcheck.check(body, OBJS, lto="build/p/x."), [])
        self.assertEqual(len(linkcheck.check(body, OBJS)), 2)
        self.assertEqual(len(linkcheck.check(body, OBJS, lto="build/p/y.")), 1)
        self.assertTrue(linkcheck.check(body.replace("obj/a.c.o.debug", "obj/z.c.o.debug"), OBJS, lto="build/p/x."))

    def test_room_for_the_code(self):
        body = MAP_BODY + \
            "\n                0x03087f00                        __text_end = .\n"
        self.assertEqual(linkcheck.code_room(body), 0x100)
        self.assertIsNone(linkcheck.code_room(MAP_BODY))
        with tempfile.TemporaryDirectory() as t:
            m = os.path.join(t, "p.map")
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                write(m, body)
                self.assertEqual(linkcheck.main(["--map", m, "--spare", "256"] + OBJS), 0)
                self.assertEqual(linkcheck.main(["--map", m, "--spare", "257"] + OBJS), 1)
                write(m, MAP_BODY)
                self.assertEqual(linkcheck.main(["--map", m, "--spare", "1"] + OBJS), 2)

    def test_linker_scripts_stay_plain(self):
        """The builder joins compiled parts with its own small linker (builder/link.py), which doesn't know these."""
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        for d, _, names in os.walk(os.path.join(root, "soc")):
            for n in names:
                if n.endswith(".ld"):
                    with open(os.path.join(d, n), encoding="utf-8") as f:
                        text = re.sub(r"/\*.*?\*/", "", f.read(), flags=re.S)
                    self.assertNotRegex(text, r"\b(ORIGIN|LENGTH)\s*\(", n)

    @unittest.skipUnless(shutil.which("arm-none-eabi-gcc"), "no arm-none-eabi-gcc")
    def test_real_libgcc_pull_is_caught(self):
        with tempfile.TemporaryDirectory() as t:
            src, obj = os.path.join(t, "a.c"), os.path.join(t, "a.o")
            write(src, "unsigned long long f(unsigned long long a, unsigned long long b)"
                       " { return a / b; }\nvoid _start(void) { f(1, 2); }\n")
            cc = ["arm-none-eabi-gcc", "-mcpu=cortex-m3", "-mthumb", "-Os"]
            subprocess.run(cc + ["-c", src, "-o", obj], check=True)
            m = os.path.join(t, "a.map")
            subprocess.run(cc + ["-nostdlib", "-nostartfiles", "-Wl,-Map," + m, obj, "-lgcc",
                                 "-o", os.path.join(t, "a.elf")], check=True, capture_output=True)
            with open(m) as f:
                text = f.read()
            bad = linkcheck.check(text, [obj])
            self.assertTrue(any("libgcc.a(" in b for b in bad), bad)


if __name__ == "__main__":
    unittest.main()
