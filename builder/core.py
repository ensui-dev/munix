# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The MUNIX builder's core: what a firmware is made of, what can be left out, what each limit has left, the image.

The command line (munix-builder.py) shows what this file answers; an app is to use the same functions. No rule of the
build is written here a second time: tools/gen.py checks a choice, tools/mkimage.py and tools/appfit.py make and
measure the image. No product, board or part is named here: they are found through their manifests.

A choice is a small text file (TOML):
    [choice]
    name = "my-player"                             # also the name of the build folder
    base = "products/<product>/image.toml"         # what it starts from
    without = ["<component>", ...]                 # what is left out of it

Every figure carries its state: "measured" (read from a finished build of exactly this source), "estimated" or
"unknown". Only the Python standard library is used.
"""
from __future__ import annotations

import contextlib
import dataclasses
import hashlib
import importlib.util
import io
import itertools
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib
from dataclasses import dataclass, field

import link
import ready

MEASURED, ESTIMATED, UNKNOWN = "measured", "estimated", "unknown"
NAME = re.compile(r"[a-z][a-z0-9-]{0,23}")       # with "MUNIX " it fits the image header's model field
STAMP = ".builder-stamp.json"
JOBS = min(4, os.cpu_count() or 1)              # compilers at once: quick, and the computer stays usable
SKIP_DIRS = {"build", ".git", "__pycache__", "docs", "builder"}
SKIP_OWN = {"build", ".git", "__pycache__"}       # in a project: its parts may be called what they like


class Refused(Exception):
    """A choice that cannot work, or a build that failed: the reasons, one plain sentence each."""

    def __init__(self, reasons):
        self.reasons = list(reasons)
        super().__init__("\n".join(self.reasons))


class TooLarge(Refused):
    """over: {limit's name: bytes too much}"""
    def __init__(self, over, advice=()):
        super().__init__([f"It doesn't fit: {n / 1024:.1f} KB too much {what}." for what, n in over.items()] + list(advice))
        self.over = over


@dataclass
class Part:
    name: str
    dir: str                                     # its name in the build: from MUNIX's folder, or the project's
    manifest: dict
    title: str = ""
    text: str = ""

    @property
    def meta(self):
        return self.manifest["component"]

    @property
    def layer(self):
        return self.meta.get("layer", "?")

    @property
    def follows(self):
        """It comes and goes with the parts that require it: a helper (component.toml: helper = true) or a piece of
        modules (gen.py: a codec-module without [module]). Nobody has to choose it; its cost is shown all the same."""
        return self.meta.get("helper") is True or self.layer == "codec-module" and "module" not in self.manifest


@dataclass
class Limit:
    name: str
    used: int | None
    total: int
    state: str
    note: str = ""

    @property
    def left(self):
        return None if self.used is None else self.total - self.used


@dataclass
class Choice:
    base: str
    name: str = ""
    without: list = field(default_factory=list)


@dataclass
class Resolved:
    """a choice that passed every check"""
    choice: Choice
    product: dict
    parts: list                                  # Part, in the build's order
    removed: list                                # Part: what was asked, plus the pieces only they used
    cfg: object
    dirs: list
    warnings: list = field(default_factory=list)
    remade: bool = False                         # the build makes other fonts or tables for it ([without])


def _tool(root, name):
    key = f"munix_tool_{name}"
    path = os.path.join(root, "tools", name + ".py")
    if key in sys.modules and getattr(sys.modules[key], "__file__", "") == path:
        return sys.modules[key]
    spec = importlib.util.spec_from_file_location(key, path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[key] = mod                       # dataclasses look their module up
    for n, m in list(sys.modules.items()):       # a tool that this one imports: not the one of another folder, loaded before
        f = getattr(m, "__file__", None) or ""
        if os.path.exists(os.path.join(root, "tools", n + ".py")) and os.path.basename(os.path.dirname(f)) == "tools" \
                and os.path.dirname(f) != os.path.join(root, "tools"):
            del sys.modules[n]
    spec.loader.exec_module(mod)
    return mod


def fit_args(entry):
    """One entry of GEN_RES_FITS, "name:app:bytes" or "name:app:bytes:pool:guard" (tools/gen.py): the app, and what
    tools/appfit.py is asked about it. The Makefile's RES_FIT_CMDS asks the same."""
    name, app, room, *pool = entry.split(":")
    args = [room, "--name", name]
    if pool:
        kib, guard = pool
        args += ["--pool", kib, "--guard", guard]
    return app, args


# ---- a small TOML writer: what a product manifest holds -----------------------------------------------------------

def _value(v):
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, int):
        return str(v)
    if isinstance(v, str):
        return json.dumps(v, ensure_ascii=False).replace("\x7f", "\\u007f")
    if isinstance(v, list):
        return "[" + ", ".join(_value(x) for x in v) + "]"
    if isinstance(v, dict):
        return "{ " + ", ".join(f"{json.dumps(k)} = {_value(x)}" for k, x in v.items()) + " }"
    raise TypeError(f"cannot write {type(v).__name__} to a manifest")


def to_toml(data):
    """tables of values and arrays of tables, one level deep; deeper tables are written inline"""
    out = []
    for key, tab in data.items():
        many = isinstance(tab, list)
        for t in tab if many else [tab]:
            if not isinstance(t, dict):
                raise TypeError(f"{key}: only tables at the top of a manifest")
            out.append(f"[[{key}]]" if many else f"[{key}]")
            out += [f"{json.dumps(k)} = {_value(v)}" for k, v in t.items()]
            out.append("")
    return "\n".join(out)


def load_choice(path):
    with open(path, "rb") as f:
        c = tomllib.load(f).get("choice")
    if not isinstance(c, dict) or not isinstance(c.get("base"), str):
        raise Refused([f"{path} is not a builder choice: it has no [choice] with a base"])
    unknown = set(c) - {"name", "base", "without"}
    if unknown:
        raise Refused([f"{path}: this builder does not know {', '.join(sorted(unknown))}"])
    without = c.get("without", [])
    if not isinstance(without, list) or not all(isinstance(x, str) for x in without):
        raise Refused([f"{path}: without must be a list of part names"])
    return Choice(base=c["base"], name=str(c.get("name", "")), without=without)


def save_choice(path, choice):
    with open(path, "w", encoding="utf-8") as f:
        f.write(to_toml({"choice": {"name": choice.name, "base": choice.base, "without": sorted(choice.without)}}))


class Builder:
    def __init__(self, root, project=None):
        """root: MUNIX. project: the folder of a firmware that lies outside it (docs/new-firmware.md)."""
        self.root = os.path.abspath(root)
        self.project = os.path.abspath(project) if project else None
        self.home = self.project or self.root      # where make runs: the firmware's image.toml, and build/
        self.gen = _tool(self.root, "gen")
        self.mkimage = _tool(self.root, "mkimage")
        self.appfit = _tool(self.root, "appfit")
        self.mkmod = _tool(self.root, "mkmod")
        self.hardware = _tool(self.root, "hardware")
        self.stackcheck = _tool(self.root, "stackcheck")
        self._source, self._headers = None, {}
        # compiled parts beside the manifests: join them, compile nothing (a pack has its projects beside MUNIX)
        packed = not self.project or os.path.dirname(self.project) == os.path.join(os.path.dirname(self.root), ready.PROJECTS)
        self.ready = ready.Ready.at(self.root) if packed else None

    def path(self, *p):
        """a file of the firmware's own folder, or one the build makes"""
        return os.path.join(self.home, *p)

    def file(self, name):
        """the file or folder behind a name in the build: MUNIX's or the project's (tools/gen.py locate)"""
        if os.path.normpath(name).split(os.sep)[0] == "build":
            return self.path(name)
        try:
            return self.gen.locate(name, self.root, self.project)
        except self.gen.GenError as e:
            raise Refused(e.errors) from None

    def build_name(self, image):
        """the folder below build/ that an image.toml gets (the Makefile's NAME)"""
        return os.path.basename(os.path.dirname(image)) or os.path.basename(self.home)

    def key(self, base):
        """an image.toml as ready-made parts and the browser page call it, where several projects can lie beside MUNIX's own"""
        return f"{ready.PROJECTS}/{self.build_name(base)}/{base}" if self.project else base

    def at(self, key):
        """-> (the builder for it, its image.toml there): key() the other way round, in a folder of ready-made parts"""
        top, _, rest = key.partition("/")
        name, _, base = rest.partition("/")
        return (Builder(self.root, os.path.join(os.path.dirname(self.root), top, name)), base) if top == ready.PROJECTS and base and not self.project else (self, key)

    def image(self, base):
        """an image.toml as one complete description, a variant too (tools/gen.py's load_image)"""
        try:
            return self.gen.load_image(self.path(base), self.root, self.project)
        except self.gen.GenError as e:
            raise Refused(e.errors) from None

    def added(self, base, parts):
        """(the firmware that this one is a variant of, the names of the parts it adds), or (None, set())"""
        parent, dirs = self.gen.variant_adds(self.path(base)) or (None, [])
        return parent, {p.name for p in parts if p.dir in dirs}

    def _load(self, image):
        """tools/gen.py's load_product for an image.toml"""
        try:
            return self.gen.load_product(image, self.root, self.project)
        except self.gen.GenError as e:
            raise Refused(e.errors) from None

    # ---- what there is --------------------------------------------------------------------------------------------

    def bases(self):
        """the firmwares a choice can start from: products/*/image.toml, less the ones another one uses as its first
        stage; in a project also the image.toml at its top"""
        found, first = {}, set()
        top = self.path("products")
        names = [f"products/{d}/image.toml" for d in sorted(os.listdir(top))] if os.path.isdir(top) else []
        for rel in (["image.toml"] if self.project else []) + names:
            if os.path.isfile(self.path(rel)):
                p = self.image(rel).get("product", {})
                found[rel] = p
                first.add(p.get("first_stage"))
        return {k: v for k, v in found.items() if k not in first}

    def find_base(self, name=None):
        """name: as its image.toml or the folder is called; without one, the only firmware there is"""
        bases = self.bases()
        if name is None and len(bases) == 1:
            return next(iter(bases))
        for rel, p in bases.items():
            if name and name in (rel, p.get("name"), os.path.dirname(rel)):
                return rel
        raise Refused([(f"There is no firmware called {name}." if name else "Say which firmware.") + " There are: "
                       + (", ".join(p.get("name", k) for k, p in bases.items()) or "none")])

    def is_main(self, part, product, base):
        """the firmware's own program: [product] main names it; an image.toml without that line has it in its own folder, or
        in that of the firmware it is a variant of"""
        main = product["product"].get("main")
        folders = {os.path.dirname(x) for x in (base, (self.gen.variant_adds(self.path(base)) or ("",))[0]) if x}
        return part.name == main if main else part.layer == "product" and part.dir.rstrip("/") in folders

    def parts(self, product):
        out = []
        for d in product.get("product", {}).get("components", []):
            m = self.gen.load_toml(os.path.join(self.file(d), "component.toml"))
            about = m.get("about", {})
            name = m["component"]["name"]
            out.append(Part(name, d, m, str(about.get("title", name)), str(about.get("text", ""))))
        return out

    # ---- a choice ------------------------------------------------------------------------------------------------

    def resolve(self, choice, full=True):
        """Apply a choice and check it with the build's own rules. full: provenance and licences too."""
        base = self.find_base(choice.base)
        product = self.image(base)
        choice = Choice(base, choice.name or product["product"]["name"][:17] + "-custom", list(dict.fromkeys(choice.without)))
        reasons = []
        if not NAME.fullmatch(choice.name):
            reasons.append(f"The name {choice.name!r} won't do: 1 to 24 characters a-z, 0-9 and -, a letter first.")
        elif choice.name in {self.build_name(b) for b in self._image_dirs()}:
            reasons.append(f"The name {choice.name} belongs to a firmware that is there already: choose another.")
        parts = self.parts(product)
        known = {p.name: p for p in parts}
        for n in choice.without:
            if n not in known:
                reasons.append(f"{n} is not in this firmware, so it can't be left out.")
            elif self.is_main(known[n], product, base):
                reasons.append(f"{known[n].title} can't be left out: it is this firmware's own program.")
            elif n in product["product"].get("joined", []):
                reasons.append(f"{known[n].title} can't be left out: this firmware always has it.")
        if reasons:
            raise Refused(reasons)
        gone = self._orphans(choice.without, parts)
        kept = [p for p in parts if p.name not in gone]
        removed = [p for p in parts if p.name in gone]
        product["product"]["components"] = [p.dir for p in kept]
        parent, adds = self.added(base, parts)
        as_parent = bool(adds) and adds <= gone
        if as_parent:                            # nothing of what makes it the variant: then it is the other firmware
            other = self.gen.load_toml(self.file(parent))["product"]
            for k in ("name", "image", "variation"):
                product["product"].pop(k, None)
                if k in other:
                    product["product"][k] = other[k]
        drivers = sorted(p.name for p in removed if p.meta.get("drives"))
        if drivers:                              # (tools/hardware.py: a driver that is missing by choice, not forgotten)
            product["product"]["left_out"] = drivers
        product["resource"], dropped = self._resources(product.get("resource", []), removed)
        product["resource"], remade = self._without(product, removed)
        if not product["resource"]:
            del product["resource"]
        if "options" in product:                 # gen.py refuses an option of a part that isn't there
            product["options"] = {k: v for k, v in product["options"].items()
                                  if not any(k.startswith(p.name + ".") for p in removed)}
        for r in dropped:                        # an app the firmware itself places in memory is one it starts
            app = next((p for p in removed if p.manifest.get("app", {}).get("file") == r.get("app")), None)
            if "arena" in r and app and not app.manifest["app"].get("service"):
                reasons.append(f"{app.title} can't be left out: this firmware starts it itself and shows nothing without it.")
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "image.toml")
            with open(f, "w", encoding="utf-8") as o:
                o.write(to_toml(product))
            soc, board, comps, prod, dirs = self._load(f)
        cfg = None
        try:
            cfg = self.gen.resolve(soc, board, comps, prod)
            errs = self._hardware(soc, board, comps, prod, dirs)[0]
            if full:
                every, where = self.gen.with_app_parts(comps, dirs)     # (parts that only an app names count too)
                errs += self.gen.check_own_lines(prod, comps)
                errs += [e for c in every[len(comps):] for e in self.gen.check_manifest_provenance(c["component"])]
                errs += self.gen.check_provenance(every, where, self.root, self.gen.load_registry(self.root))
                theirs = self.gen.of_project(every, where, self.root, self.project)
                with open(os.path.join(self.root, "NOTICE"), encoding="utf-8") as o:
                    errs += self.gen.notice_missing(o.read(), [c for c in every if c not in theirs])
            if errs:
                raise self.gen.GenError(errs)
        except self.gen.GenError as e:
            reasons += self._plain(e.errors, kept, removed)
        if reasons:
            raise Refused(reasons)
        warnings = []
        if any(p.layer == "codec-module" and "module" in p.manifest for p in removed) and \
                not any(p.layer == "codec-module" and "module" in p.manifest for p in kept):
            warnings.append("No audio format is left: this firmware can't play any file.")
        return Resolved(choice, prod, kept, removed, cfg, dirs, warnings, remade or as_parent)

    def _image_dirs(self):
        out = list(self.bases())
        for home in {self.home, self.root}:      # (a project's first stage can be one of MUNIX's)
            for top in ("products", "tests/images"):
                if os.path.isdir(os.path.join(home, top)):
                    out += [f"{top}/{d}/image.toml" for d in os.listdir(os.path.join(home, top))]
        return out

    def headers(self, comps, dirs):
        """{component: the hardware headers its own files include}, for the layers the build's check looks at"""
        if self.ready:
            return self.ready.index.get("headers", {}).get(os.path.basename(self.project) if self.project else "", {})
        for c, d in zip(comps, dirs):
            n = c["component"]["name"]
            if c["component"].get("layer") in self.hardware.ABOVE and n not in self._headers:
                self._headers[n] = sorted(self.hardware.includes(d))
        return self._headers

    def _hardware(self, soc, board, comps, prod, dirs):
        """-> (errors, devices.txt): every part of the hardware has its driver, as tools/gen.py's own run asks it"""
        return self.hardware.check(soc, board, comps, dirs, prod, self.gen.load_debt(self.root), self.headers(comps, dirs))

    @staticmethod
    def _orphans(gone, parts):
        """The parts left out and what goes along: each part that only follows others (Part.follows), when one left out
        required it and none left does. One that nothing required in the first place stays: the firmware's list has it on
        purpose."""
        gone = set(gone)
        while True:
            asked = {r for p in parts if p.name in gone for r in p.meta.get("requires", [])}
            needed = {r for p in parts if p.name not in gone for r in p.meta.get("requires", [])}
            more = {p.name for p in parts if p.name not in gone
                    and p.follows for names in [set(p.meta.get("provides", []) + [p.name])] if asked & names and not needed & names}
            if not more:
                return gone
            gone |= more

    @staticmethod
    def _resources(res, removed):
        apps = {p.manifest["app"]["file"] for p in removed if "app" in p.manifest}
        mods = {p.manifest["module"]["name"] for p in removed if "module" in p.manifest}
        pieces = {p.manifest["piece"]["name"] for p in removed if "piece" in p.manifest}
        names = {p.name for p in removed}
        keep, drop = [], []
        for r in res:
            out = r.get("app") in apps or r.get("module") in mods or r.get("piece") in pieces or \
                str(r.get("generated", "")).partition(":")[0] in names
            (drop if out else keep).append(r)
        return keep, drop

    @staticmethod
    def _without(product, removed):
        """What the parts left out say changes with them ([without] in component.toml): -> the files still stored, and
        whether the build makes something else then, so that no figure is known before it."""
        res, ui = product["resource"], {}
        for p in removed:
            w = p.manifest.get("without", {})
            res = [r for r in res if r.get("name") not in w.get("stored", [])]
            ui |= w.get("ui", {})
        if ui:
            product["ui"] = product.get("ui", {}) | ui
        return res, bool(ui) or len(res) != len(product["resource"])

    @staticmethod
    def _plain(errors, kept, removed):
        title = {p.name: p.title for p in kept + removed}
        gives = {}
        for p in removed:
            for n in p.meta.get("provides", []) + [p.name]:
                gives[n] = p
        out = []
        for e in errors:
            m = re.fullmatch(r"(\S+): requires '([^']+)', which no component provides", e)
            p = gives.get(m.group(2)) if m else None
            d = re.fullmatch(r".*: no (\S+), which holds '(.+)' still", e)
            if d and d.group(1) in gives:
                line = f"{gives[d.group(1)].title} can't be left out: it keeps a part of this device still that nothing else takes care of ({d.group(2)})."
            elif p:
                line = f"{p.title} can't be left out: {title.get(m.group(1), m.group(1))} needs it."
            else:
                line = f"The build's check says: {e}"
            if line not in out:
                out.append(line)
        return out

    def optional(self, base):
        """{part name: None when it can be left out on its own, else the reasons} (checked, not built)"""
        product = self.image(self.find_base(base))
        parts = self.parts(product)
        out = {}
        for p in parts:
            try:
                self.resolve(Choice(base, "check", [p.name]), full=False)
                out[p.name] = None
            except Refused as e:
                out[p.name] = e.reasons
        return out

    # ---- builds --------------------------------------------------------------------------------------------------

    def source_id(self):
        """one hash over every file a build can read, and the compiler's version"""
        if self.ready:
            return self.ready.source
        if self._source is None:
            h = hashlib.sha256()
            for top, skip in [(self.root, SKIP_DIRS)] + ([(self.project, SKIP_OWN)] if self.project else []):
                h.update(b"\0")
                for d, dirs, files in os.walk(top):
                    dirs[:] = sorted(x for x in dirs if x not in skip and os.path.join(d, x) != (self.project and self.root))
                    for n in sorted(files):
                        f = os.path.join(d, n)     # (.git is a file where MUNIX is a submodule)
                        if n == ".git" or os.path.islink(f) or not os.path.isfile(f):
                            continue
                        with open(f, "rb") as o:
                            data = o.read()
                        h.update(f"{os.path.relpath(f, top)}\0{len(data)}\0".encode() + data)
            try:
                gcc = os.environ.get("CROSS", "arm-none-eabi-") + "gcc"
                h.update(subprocess.run([gcc, "--version"], capture_output=True).stdout)
                for n in ("cc1", "as", "ld"):    # (one built anew can have the same version)
                    p = subprocess.run([gcc, "-print-prog-name=" + n], capture_output=True, text=True).stdout.strip()
                    with open(shutil.which(p) or p, "rb") as o:
                        h.update(hashlib.file_digest(o, "sha256").digest())
            except OSError:
                h.update(b"no compiler")
            self._source = h.hexdigest()
        return self._source

    def is_built(self, name):
        try:
            with open(self.path("build", name, STAMP)) as f:
                return json.load(f).get("source") == self.source_id()
        except (OSError, ValueError):
            return False

    def make(self, product, *more):
        """the command that builds an image.toml, for the folder self.home"""
        rules = [] if os.path.isfile(self.path("Makefile")) else ["-f", os.path.relpath(os.path.join(self.root, "project.mk"), self.home)]
        return ["make", *rules, *more, f"-j{JOBS}", f"PRODUCT={product}"]

    def _make(self, product, name):
        if self.ready:
            return self._assemble(product, name)
        self._source = None                      # the source may have changed since it was last looked at
        stamp = self.path("build", name, STAMP)
        img = self.path("build", name, self.image(product)["product"].get("image", "IMAGE.IMG"))
        for f in (stamp, img):                   # make keeps an old image when only the list of stored parts changed
            if os.path.exists(f):
                os.remove(f)
        before = self.source_id()
        try:
            r = subprocess.run(self.make(product), cwd=self.home, capture_output=True, text=True)
        except OSError as e:
            raise Refused([f"make could not be started: {e.strerror}"])
        if r.returncode:
            text = (r.stdout + r.stderr).splitlines()
            why = [ln for ln in text if re.search(r"error|undefined reference|overflow|\d+ over", ln, re.I)
                   and not ln.startswith("arm-none-eabi-")]
            over = self._overflow(text, name)
            if over:
                raise TooLarge(over)
            raise Refused(["The image could not be built. The build says:"] + (why or text)[:8])
        self._source = None
        if self.source_id() == before:           # else a file changed meanwhile: the build belongs to neither source
            with open(stamp, "w") as f:
                json.dump({"source": before}, f)

    def script(self, product, cfg, used=lambda p: None):
        """-> (path, read(path)) of the firmware's linker script as the build generates it, with what it includes"""
        sections = f"soc/{cfg.soc['soc']['name']}/ld/" + os.path.basename(product["product"].get("sections", "sections.ld"))
        made = {"image.ld": self.gen.emit_linker(cfg, sections).encode()}
        used(sections)

        def read(p):
            if p in made:
                return made[p]
            with open(self.file(p), "rb") as f:
                return f.read()
        return "image.ld", read

    def _assemble(self, product, name):
        """What `make` does, from ready-made parts: build/<name>/ gets the program, its map and the files it stores."""
        soc, board, comps, prod, dirs = self._load(self.path(product))
        cfg = self.gen.resolve(soc, board, comps, prod)
        errs, devices = self._hardware(soc, board, comps, prod, dirs)
        if errs:
            raise Refused(self._plain(errs, [], []))
        gen = f"build/{name}/gen"
        mk = self._sources_mk(cfg, dirs, self.path("build", name, "vendor"), self.path(gen))
        known = self.bases()
        named = [b for b, p in known.items() if p["name"] == prod["product"]["name"]]
        named += [b for b in known if (self.gen.variant_adds(self.path(b)) or (None,))[0] in named]
        base = next((k for k in map(self.key, named) if k in self.ready.index["firmwares"]), None)
        now = self.ready.what_now(base, self.gen.emit_config_h(cfg), mk, gen, prod) if base else None
        if now is None:
            raise Refused(["There are no ready-made parts for this firmware: it has to be compiled."])
        v, missing = ready.variables(mk), []

        def get(kind, key):
            f = self.ready.pick(base, kind, key, now)
            if f is None:
                missing.append(key)
            return f
        path = {o: get("objects", key) for o, (key, _) in ready.linked(v, name).items()}
        files = {f"build/{name}/apps/{a}.mapp": get("apps", a) for a in v["GEN_APPS"].split()}
        files |= {f"build/{name}/modules/{m}.mmod": get("modules", m) for m in v["GEN_MODULES"].split()}
        files |= {f"build/{name}/pieces/{p}.piece": get("pieces", p) for p in v["GEN_PIECES"].split()}
        files |= {p: get("data", p.replace(gen + "/", "GEN/")) for p in (g.partition(":")[2] for g in v["GEN_RES_GENS"].split())}
        if missing:
            raise Refused(["This choice needs parts that nobody has compiled in this form: " + ", ".join(missing) + "."])
        first = self.ready.index["firmwares"][base]["first"]
        if first:
            files[first[0]] = first[1]
        stamp = self.path("build", name, STAMP)
        if os.path.exists(stamp):                # (what is there from now on belongs to this choice, finished or not)
            os.remove(stamp)
        files[f"build/{name}/NOTICE.generated"] = None
        script, read = self.script(prod, cfg)
        try:
            out, over = link.link(script, list(path), lambda p: self.ready.read(path[p]) if p in path else read(p)), None
        except link.Overflow as e:
            out, over = e.linked, {w: e.over[r] for r, w in self.REGIONS if r in e.over}
        except link.LinkError as e:
            raise Refused(["The parts could not be joined:", str(e)]) from None
        for p, data in [(p, self.ready.read(f) if f else self.notice(cfg, dirs).encode()) for p, f in files.items()] + [(f"build/{name}/{name}.map", out.map().encode())] \
                + ([] if over else [(f"build/{name}/{name}.elf", out.elf())]):
            os.makedirs(os.path.dirname(self.path(p)), exist_ok=True)
            with open(self.path(p), "wb") as o:
                o.write(data)
        if over:
            raise TooLarge(over)
        self._joined(out, path, v, devices)
        for r in v["GEN_RES_FITS"].split():      # an app that names its arena has to fit there (the Makefile's RES_FIT_CMDS)
            app, args = fit_args(r)
            said = io.StringIO()
            with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
                code = self.appfit.main([self.path("build", name, "apps", app + ".mapp"), *args])
            if code:
                raise Refused(said.getvalue().splitlines())
        with open(stamp, "w") as f:
            json.dump({"source": self.ready.source}, f)

    def notice(self, cfg, dirs):
        """whose work is in the image and under what licence: the text the build writes to NOTICE.generated (tools/gen.py)"""
        every, where = self.gen.with_app_parts(cfg.components, dirs)
        return self.gen.emit_notice(dataclasses.replace(cfg, components=every), self.root, self.project,
                                    self.gen.of_project(every, where, self.root, self.project))

    def _joined(self, out, path, v, devices):
        """the checks the Makefile makes on a linked program: the stack a system call needs, and the interrupts"""
        facts = self.ready.index.get("stack", {})
        known, missing = ready.joined(out, {o: facts.get(f, {}) for o, f in path.items()})
        if missing:
            raise Refused(["These parts don't say how much stack they use: " + ", ".join(missing[:8]) + "."])
        rule = shlex.split(v.get("GEN_STACK_RULE", ""))
        if not rule:
            raise Refused(["Nothing says how much stack a system call may use."])
        ok, text = self.stackcheck.system_call(known, self.stackcheck.parser().parse_args(["--lst", "", *rule]))
        errs = self.hardware.check_elf("".join(f"{a & ~1:08x} {'W' if i >> 4 == link.WEAK else 'T'} {n}\n" for n, a, _, i, _ in out.symbols
                                               if i & 15 == link.T_FUNC and i >> 4 != link.LOCAL), devices)
        if not ok or errs:
            raise Refused(["The joined program fails the build's checks:"] + ([] if ok else [text]) + errs)
        return text

    REGIONS = (("CODE", "program code"), ("DATA", "permanent memory"))

    @classmethod
    def _overflow(cls, text, name):
        """{limit's name: bytes too much} when linking the firmware itself failed for that alone, else {}. An app or a
        module has regions of the same names, so the file that failed has to be the firmware's."""
        failed = [ln for ln in text if ln.startswith("make: *** [")]
        if len(failed) != 1 or f"build/{name}/{name}.elf]" not in failed[0]:
            return {}
        size = dict(re.findall(r"region `(\w+)' overflowed by (\d+) bytes", "\n".join(text)))
        return {what: int(size[reg]) for reg, what in cls.REGIONS if reg in size}

    def _advice(self, res, over):
        """What else to leave out so that it fits: the fewest parts, from their shares in the map of the build that failed. The base's map
        would mislead: a part can need more once another is gone (memory they shared). For the same reason this stays an
        estimate. A part that makes others be built differently is no candidate: what it saves isn't known."""
        name = res.choice.name
        if not os.path.exists(self.path("build", name, name + ".map")):
            return []
        limit = {"program code": 0, "permanent memory": 1}
        gone = {p.name for p in res.removed}
        saves = {}
        for p in res.parts:
            if p.follows or p.manifest.get("without"):
                continue
            try:
                more = self.resolve(Choice(res.choice.base, res.choice.name, res.choice.without + [p.name]), full=False)
            except Refused:
                continue
            cost = self.linked(name, [q for q in more.removed if q.name not in gone]).values()
            saves[p.title] = [sum(c[i] for c in cost) for i in (0, 1)]
        for n in (1, 2, 3):
            sets = [(c, [sum(saves[t][i] for t in c) for i in (0, 1)]) for c in itertools.combinations(sorted(saves), n)]
            fit = [(c, s) for c, s in sets if all(s[limit[w]] >= b for w, b in over.items())]
            if fit:
                fit.sort(key=lambda x: sum(x[1]))
                return ["To make room, leave out " + ("one of these as well" if len(fit) > 1 else "this as well") + " (estimated, only a build shows it for sure):"] + [
                    "  " + " and ".join(c) + ": frees " + " and ".join(f"{s[limit[w]] / 1024:.1f} KB {w}" for w in over) for c, s in fit[:4]]
        return ["Leaving out three parts more isn't enough either (estimated)."]

    def build_base(self, base):
        base = self.find_base(base)
        self._make(base, self.build_name(base))

    def build(self, res, advise=True, image=True):
        """compile the choice, or join it from ready-made parts; returns the image's path"""
        rel = f"build/choices/{res.choice.name}/image.toml"
        os.makedirs(os.path.dirname(self.path(rel)), exist_ok=True)
        self.gen.write_if_changed(self.path(rel), to_toml(res.product))
        try:
            self._make(rel, res.choice.name)
        except TooLarge as e:
            raise TooLarge(e.over, self._advice(res, e.over) if advise and set(e.over) <= {w for _, w in self.REGIONS} else ()) from None
        if self.ready and image:
            return self.join(res, self.path("build", res.choice.name, res.product["product"].get("image", "IMAGE.IMG")), res.choice.name)
        return self.path("build", res.choice.name, res.product["product"].get("image", "IMAGE.IMG"))

    # ---- joining: the image from parts that are compiled already -----------------------------------------------------

    def joinable(self, res):
        """True when what is left out are files of their own in the resource store, so the base stays as it is"""
        base = self.image(res.choice.base)
        stored = {r.get("app") for r in base.get("resource", [])} | {r.get("module") for r in base.get("resource", [])}
        for p in res.removed:
            if p.layer == "app" and p.manifest["app"]["file"] in stored:
                continue
            if p.layer == "codec-module" and ("module" not in p.manifest or p.manifest["module"]["name"] in stored):
                continue
            return False
        return True

    def _sources_mk(self, cfg, dirs, vendor, gen):
        """tools/gen.py's sources.mk. It looks for a firmware's drawings from the folder make runs in, wherever we are."""
        with contextlib.chdir(self.home):
            return self.gen.emit_sources_mk(cfg, dirs, self.root, vendor, gen, self.project)

    def _vars(self, res, build):
        """the build's own list of what goes into the image (gen.py's sources.mk), for the files in build/<build>"""
        text = self._sources_mk(res.cfg, res.dirs, None, self.path("build", build, "gen"))
        return dict(re.findall(r"^(GEN_\w+) := ?(.*)$", text, re.M))

    def _store(self, v, build):
        out = [(n, "app", f"build/{build}/apps/{f}.mapp") for n, f in (x.split(":") for x in v["GEN_RES_APPS"].split())]
        out += [(n, "module", f"build/{build}/modules/{f}.mmod") for n, f in (x.split(":") for x in v["GEN_RES_MODS"].split())]
        out += [(n, "piece", f"build/{build}/pieces/{f}.piece") for n, f in (x.split(":") for x in v["GEN_RES_PIECES"].split())]
        out += [(n, "data", f) for n, f in (x.split(":", 1) for x in v["GEN_RES_GENS"].split())]
        return out

    def _elfs(self, v, build):
        first = v["GEN_FIRST"].strip()
        fd = self.build_name(first) if first else ""
        return f"build/{build}/{build}.elf", f"build/{fd}/{fd}.elf" if first else None

    def join(self, res, out, build=None):
        """Make the image with tools/mkimage.py alone from the parts of the base's build (default) or of `build`."""
        build = build or self.build_name(res.choice.base)
        v = self._vars(res, build)
        elf, first = self._elfs(v, build)
        args = ["build", "--elf", self.path(elf), "--out", os.path.abspath(out),
                "--model", f"MUNIX {res.choice.name}"] + (["--first-stage", self.path(first)] if first else []) \
            + shlex.split(v["GEN_MKIMAGE_FLAGS"]) + shlex.split(v["GEN_MKIMAGE_VERSION"])
        for name, _, path in self._store(v, build):
            args += ["--res", f"{name}={self.path(path)}"]
        said = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(said):
            code = self.mkimage.main(args)
        if code:
            raise Refused(["The image could not be put together:"] + said.getvalue().splitlines())
        return out

    # ---- figures -------------------------------------------------------------------------------------------------

    def limits(self, res, image=None):
        """What each limit has left, from the finished build of the choice or of its base. Storage, memory taken all
        the time and memory taken while something is open are separate limits. image: the choice's finished image, if there
        is one already; without it the storage is found by putting one together."""
        base = self.build_name(res.choice.base)
        own = self.is_built(res.choice.name) and self._built_manifest(res)
        build, joined = (res.choice.name, True) if own else (base, self.joinable(res))
        im, m = res.cfg.image, self.mkimage
        code_t, data_t, slot_t = (im["code_limit"] - im["code_base"], im["data_limit"] - im["data_base"], im["slot_size"])
        time = Limit("processing time", None, 0, UNKNOWN, "no part has been measured on a device for this")
        if not own and (res.remade or not self.is_built(base)):
            why = "known after building: other parts are built differently without it" if res.remade else ""
            return [Limit(n, None, t, UNKNOWN, why) for n, t in
                    (("storage in the slot", slot_t), ("program code", code_t), ("permanent memory", data_t))] + [time]
        v = self._vars(res, build)
        elf, _ = self._elfs(v, build)
        with open(self.path(elf), "rb") as f:
            _, code, db, data, bb, bsz = m.split_sections(m.read_elf_sections(f.read())[1])
        used_code, used_data = len(code), bb + bsz - db
        state = MEASURED if joined else ESTIMATED
        if not joined:
            cost = self.linked(base, res.removed)
            used_code -= sum(c for c, _ in cost.values())
            used_data -= sum(d for _, d in cost.values())
        out = [Limit("storage in the slot", self._stored(res, build, image), slot_t, state),
               Limit("program code", used_code, code_t, state), Limit("permanent memory", used_data, data_t, state)]
        fits = {x.split(":")[0]: int(x.split(":")[2]) for x in v["GEN_RES_FITS"].split()}
        big = {}
        for name, kind, path in self._store(v, build):
            with open(self.path(path), "rb") as f:
                blob = f.read()
            if name in fits:
                out.append(Limit(f"memory for {name}", max(self.appfit.need(blob)), fits[name] & ~7, MEASURED, "while it runs"))
            if kind == "module":
                c, d, b = struct.unpack_from("<3I", blob, 32)
                for what, n in (("code", c), ("data", d + b)):
                    big[what] = max(big.get(what, (0, "")), (n, name))
        for what, top in (("code", self.mkmod.CODE_MAX), ("data", self.mkmod.DATA_MAX)):
            if what in big:
                out.append(Limit(f"largest module, {what}", big[what][0], top, MEASURED, f"{big[what][1]}, while it is open"))
        return out + [time]

    def _built_manifest(self, res):
        try:
            with open(self.path("build", "choices", res.choice.name, "image.toml"), encoding="utf-8") as f:
                return f.read() == to_toml(res.product)
        except OSError:
            return False

    def _stored(self, res, build, image=None):
        with tempfile.TemporaryDirectory() as d:
            with open(image or self.join(res, os.path.join(d, "i"), build), "rb") as f:
                head = f.read(self.mkimage.HEADER_SIZE)
        off, size = struct.unpack_from("<II", head, self.mkimage.group_offset("unk") + 4 + 8)
        return off + size if size else struct.unpack_from("<I", head, self.mkimage.OFF_SIZE)[0]

    def _placed(self, build):
        """{object below obj/: [code bytes, data bytes]} from the linker's map"""
        with open(self.path("build", build, build + ".map"), encoding="utf-8", errors="replace") as f:
            text = f.read().partition("Linker script and memory map")[2]
        sums = {}
        for a, n, obj in re.findall(r"^ \.\S+\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+) (\S+\.o)$", text, re.M):
            if int(a, 16) >= self.mkimage.VECTORS:  # (0 = thrown away; debug sections count from 0 up)
                c = sums.setdefault(os.path.relpath(obj, f"build/{build}/obj"), [0, 0])
                c[0 if int(a, 16) >= self.mkimage.STAGE3_BASE else 1] += int(n, 16)
        return sums

    def together(self, build):
        """(code bytes, data bytes) of the parts compiled as one object ([product] joined): not known apart, and none of
        them can be left out"""
        return tuple(self._placed(build).get("../joined/joined.o", (0, 0)))

    def linked(self, build, parts):
        """{part name: (code bytes, data bytes)} of the parts linked into the base, from the linker's map. Leaving one
        out saves at least about this much: what only it called goes too. Parts compiled together: see together()."""
        sums, out = self._placed(build), {}
        for p in parts:
            if p.layer in ("app", "codec-module", "dsp-module", "coreb-exec"):
                continue
            mine = {os.path.normpath(os.path.join(p.dir, s)) + ".o" for s in p.meta.get("sources", [])}
            pre = f"build/{build}/gen/{p.name}/"
            hit = [c for o, c in sums.items() if o in mine or o.startswith(pre)]
            out[p.name] = (sum(c[0] for c in hit), sum(c[1] for c in hit))
        return out

    def file_sizes(self, base):
        """{part name: bytes in the slot} of the parts that are files of their own"""
        res = self.resolve(Choice(base, "check", []), full=False)
        build = self.build_name(res.choice.base)
        by = {}
        for p in res.parts:
            by[("app", p.manifest.get("app", {}).get("file"))] = p.name
            by[("module", p.manifest.get("module", {}).get("name"))] = p.name
            by[("piece", p.manifest.get("piece", {}).get("name"))] = p.name
        out = {}
        for _, kind, path in self._store(self._vars(res, build), build):
            n = by.get((kind, os.path.splitext(os.path.basename(path))[0]))
            if n:
                out[n] = os.path.getsize(self.path(path))
        return out
