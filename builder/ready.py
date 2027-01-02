# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Ready-made parts: a firmware's compiled objects, so that a choice can be joined without a compiler.

pack() makes a folder whose munix/ is a small copy of the repository: what the build's checks read (manifests, tools, linker
scripts) and, in ready/, every compiled piece, stripped of debug information and named by its hash. With such a folder
as its root the builder (core.py) joins instead of compiling; everything else it does is the same code.

A piece fits a choice only if compiling it would give the same bytes. So each one is stored with what it was compiled
from: the settings of config.h its source and headers name, with their values, and the commands that made the generated
files it reads. A choice that needs a piece in a form nobody compiled is refused; it is never joined from one that is
merely similar. Most pieces don't depend on the choice at all. Those that do ([without] ui in component.toml) are
compiled once for each way it can be.
"""
from __future__ import annotations

import hashlib
import itertools
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

import link

INDEX = "ready/index.json"
PROJECTS, MUNIX = "projects", "munix"             # in a pack: a folder for each firmware that lies outside MUNIX, beside MUNIX itself
WORD = re.compile(r"[A-Za-z_]\w*")


def sha(data):
    return hashlib.sha256(data if isinstance(data, bytes) else data.encode()).hexdigest()[:24]


def settings(config_h):
    """config.h -> ({macro: its text}, hash of everything else)"""
    text = re.sub(r"/\*.*?\*/", " ", config_h.replace("\\\n", " "), flags=re.S)
    macros, rest = {}, []
    for ln in text.splitlines():
        m = re.match(r"#define (\w+)(.*)", ln)
        if m:
            macros[m.group(1)] = " ".join(m.group(2).split())
        elif ln.strip():
            rest.append(" ".join(ln.split()))
    return macros, sha("\n".join(rest))


def recipes(mk, gen, product):
    """{generated file: hash of the command that makes it}, with GEN for the folder of generated files and the product's
    own look ([ui], all a generator reads of it) for its file"""
    look = json.dumps(product.get("ui"), sort_keys=True)
    out = {}
    for files, cmd in re.findall(r"^(\S.*?) &: .*\n\t(.*)$", mk.replace(gen + "/", "GEN/"), re.M):
        for f in files.split():
            # ($(M): gen.py puts it before a file of MUNIX that it finds there, and a pack doesn't have them all)
            out[f] = sha(re.sub(r"--ui \S+", lambda _: "--ui " + look, cmd.replace("$(M)", "")))
    return out


def variables(mk):
    return dict(re.findall(r"^(GEN_\w+) := ?(.*)$", mk, re.M))


class Ready:
    """a folder pack() made, as the builder uses it"""
    def __init__(self, root):
        self.root = root
        with open(os.path.join(root, INDEX), encoding="utf-8") as f:
            self.index = json.load(f)
        self.source = self.index["source"]
        if self.index.get("epoch"):                # the same date in the image's header as a build of this source
            os.environ.setdefault("SOURCE_DATE_EPOCH", self.index["epoch"])

    @staticmethod
    def at(root):
        return Ready(root) if os.path.exists(os.path.join(root, INDEX)) else None

    def read(self, name):
        with open(os.path.join(self.root, "ready", name), "rb") as f:
            return f.read()

    def pick(self, base, kind, name, now):
        """the piece compiled from what `now` (what_now) would compile it from, or None"""
        macros, rest, made = now
        for p in self.index["firmwares"][base][kind].get(name, []):
            if p["rest"] in ("", rest) and all(macros.get(k) == v for k, v in p["set"].items()) \
                    and all(made.get(k) == v for k, v in p["made"].items()):
                return p["file"]
        return None

    def what_now(self, base, config_h, mk, gen, product):
        macros, rest = settings(config_h)
        fw = self.index["firmwares"][base]
        incs = variables(mk.replace(gen + "/", "GEN/"))["GEN_INCS"].split()
        if set(macros) - set(fw["macros"]) or set(incs) - set(fw["incs"]):
            return None                          # settings or headers this firmware never had: only compiling can tell
        return macros, rest, recipes(mk, gen, product)


# ---- making the folder --------------------------------------------------------------------------------------------------

class _Build:
    """what one finished build folder was compiled from"""
    def __init__(self, b, name, product, known=None):
        self.b, self.root, self.dir = b, b.home, f"build/{name}"
        self.gen = f"{self.dir}/gen"
        self.config = self.text(f"{self.gen}/config.h")
        self.mk = self.text(f"{self.gen}/sources.mk")
        self.v = variables(self.mk)
        self.macros, self.rest = settings(self.config)
        self.known = set(self.macros) if known is None else known    # every setting there can be: one that isn't set counts too
        self.made = recipes(self.mk, self.gen, product)
        self._words = {}

    def text(self, p):
        with open(os.path.join(self.root, p), encoding="utf-8", errors="replace") as f:
            return f.read()

    def source(self, name):
        """a source by its name in the build, as a path for the folder make runs in"""
        return os.path.relpath(self.b.file(name), self.root)

    def words(self, p):
        if p not in self._words:
            self._words[p] = set(WORD.findall(self.text(p)))
        return self._words[p]

    def deps(self, obj, src, flags):
        """every file the compiler read for this object"""
        d = obj[:-2] + ".d"
        if os.path.exists(os.path.join(self.root, d)):
            t = self.text(d)
        else:                                    # (an assembler file: the Makefile writes no list for it)
            t = subprocess.run([os.environ.get("CROSS", "arm-none-eabi-") + "gcc", "-M", "-mcpu=cortex-m3", "-mthumb",
                                "-nostdinc", *(f"-I{self.source(x[2:])}" if x[:2] == "-I" else x for x in flags), self.source(src)], cwd=self.root, capture_output=True, text=True, check=True).stdout
        return [os.path.normpath(x) for x in t.replace("\\\n", " ").split("\n")[0].partition(": ")[2].split()]

    def needs(self, objs):
        """[(object, source, flags)] -> what the result depends on"""
        want, made, conf = set(), {}, False
        for obj, src, flags in objs:
            for p in self.deps(obj, src, flags):
                if p == f"{self.gen}/config.h":
                    conf = True
                elif p.startswith(self.gen + "/"):
                    g = "GEN/" + p[len(self.gen) + 1:]
                    made[g] = self.made[g]
                    want |= self.words(p) & self.known
                elif not os.path.isabs(p):
                    want |= self.words(p) & self.known
        todo = list(want)
        for m in todo:                           # a setting may be written in terms of another one
            more = set(WORD.findall(self.macros.get(m, ''))) & self.known - want
            want |= more
            todo += more
        return {"set": {m: self.macros.get(m) for m in sorted(want)} if conf else {}, "rest": self.rest if conf else "", "made": made}


def linked(v, name):
    """the objects a firmware is linked from, in the order the Makefile gives them: {path: (key in the index, its sources)}"""
    own = v.get("GEN_JOINED_SRCS", "").split()
    out = {f"build/{name}/obj/{s}.o": (s.replace(f"build/{name}/gen/", "GEN/"), [s]) for s in v["GEN_SRCS"].split() if s not in own}
    if own:                                      # ([product] joined: one object, which is another one with other sources)
        out[f"build/{name}/joined/joined.o"] = ("joined " + sha(" ".join(own).encode()), own)
    return out


def _both(needs):
    out = {"set": {}, "rest": "", "made": {}}
    for n in needs:
        out["set"] |= n["set"]
        out["made"] |= n["made"]
        out["rest"] = out["rest"] or n["rest"]
    return out


def _strip(path):
    """an object without debug information and comments: what a link puts into the image is all there"""
    with tempfile.NamedTemporaryFile(suffix=".o") as t:
        subprocess.run([os.environ.get("CROSS", "arm-none-eabi-") + "objcopy", "-g", "-R", ".comment", path, t.name], check=True)
        return t.read()


RELOC = re.compile(r"^\s+([0-9a-f]+): (R_ARM_\w+)\s+(\S+)$")
FAR = 1 << 32                                    # above every address: a call to a symbol, by its number


def stack(sc, path):
    """what tools/stackcheck.py (sc) finds out about an object's functions: {section: {offset: its facts}}. A call to a
    symbol names the symbol, for the link to say where that is; one within the section has the offset."""
    text = subprocess.run([os.environ.get("CROSS", "arm-none-eabi-") + "objdump", "-dr", path], capture_output=True, text=True, check=True).stdout
    out = {}
    for part in text.split("\nDisassembly of section ")[1:]:
        head, _, body = part.partition(":\n")
        lines, names = [], []
        for ln in body.splitlines():
            m = RELOC.match(ln)
            if not m:
                lines.append(ln)
            elif m.group(2) in ("R_ARM_THM_CALL", "R_ARM_THM_JUMP24"):
                lines[-1], n = re.subn(r"\t[0-9a-f]+ <[^>]+>\s*$", f"\t{FAR + len(names):x} <{m.group(3).replace('+', '_')}>", lines[-1])
                if n != 1 or not lines[-1].lstrip().startswith(m.group(1) + ":"):
                    raise ValueError(f"{path}: {head}: {ln.strip()}: no call before it")
                names.append(m.group(3))
        if head in out:
            raise ValueError(f"{path}: two sections {head}")
        out[head] = {at: (n, most, [(d, names[t - FAR] if t >= FAR else t) for d, t in calls], blind, why)
                     for at, (n, most, calls, blind, why) in sc.facts(sc.parse("\n".join(lines))).items()}
    return out


def joined(out, stacks):
    """-> (the facts of every function in a joined program (link.Linked) by address, as tools/stackcheck.py's facts()
    gives them for a compiled one; the functions without any). stacks: {object: stack()}"""
    known = {}
    for s in out.pieces:
        for off, (name, most, calls, blind, why) in stacks.get(s.obj, {}).get(s.name, {}).items():
            to = [(d, s.addr + t if isinstance(t, int) else out.calls[s][t]) for d, t in calls]
            known[s.addr + int(off)] = (name, most, [(d, t) for d, t in to if t is not None], blind, why)
    return known, sorted(n for n, a, _, info, _ in out.symbols if info & 15 == link.T_FUNC and a & ~1 not in known)


def pack(root, bases, out, log=lambda *_: None, projects=()):
    """root: core.Builder on MUNIX. bases: firmwares in it; projects: folders of firmwares outside it, each with its
    image.toml. out: a new folder. munix/ gets a copy of what the checks read of MUNIX and, in ready/, the compiled pieces
    of all; projects/<its folder's name>/ each project's own files."""
    import core
    if root.project:
        raise core.Refused(["Name the firmware's folder with --with: parts are made from MUNIX's side."])
    if os.path.exists(out) and os.listdir(out):
        raise core.Refused([f"{out} isn't empty"])
    jobs = [(root, root.find_base(x)) for x in bases]
    for p in projects:
        b = core.Builder(root.root, p)
        jobs.append((b, b.find_base("image.toml")))
    for what, names in (("folders", [b.build_name(x) for b, x in jobs]), ("firmwares", [b.bases()[x]["name"] for b, x in jobs])):
        twice = sorted({n for n in names if names.count(n) > 1})
        if twice:
            raise core.Refused([f"Two {what} have the same name: " + ", ".join(twice)])
    beside, out = os.path.join(out, PROJECTS), os.path.join(out, MUNIX)
    os.makedirs(os.path.join(out, "ready"), exist_ok=True)
    ids = [b.source_id() for b, _ in jobs]
    index = {"version": 3, "headers": {}, "stack": {}, "source": ids[0] if len(set(ids)) == 1 else hashlib.sha256(" ".join(ids).encode()).hexdigest(),
             "epoch": os.environ.get("SOURCE_DATE_EPOCH"), "firmwares": {}}
    stored = {}

    def put(data):
        n = sha(data)
        if n not in stored:
            stored[n] = len(data)
            with open(os.path.join(out, "ready", n), "wb") as f:
                f.write(data)
        return n

    def read(p):
        with open(b.path(p), "rb") as f:
            return f.read()
    for b, base in jobs:
        name = b.build_name(base)
        log(f"{name}: building")
        if not b.is_built(name):
            b.build_base(base)
        builds = [_Build(b, name, b.image(base))]
        res = b.resolve(core.Choice(base, "pack"), full=True)
        heads = index["headers"].setdefault(name if b.project else "", {})
        heads |= b.headers([p.manifest for p in res.parts], res.dirs)
        # what changes other parts when it is left out, and a variant without all that it adds: built again for each
        change = [[p.name] for p in res.parts if p.manifest.get("without", {}).get("ui")]
        adds = b.added(base, res.parts)[1]
        change += [[p.name for p in res.parts if p.name in adds and not p.follows]] if adds else []
        for i, w in enumerate([x for c in w for x in c] for n in range(1, len(change) + 1) for w in itertools.combinations(change, n)):
            tag = f"pack-{i}-{name}"[:24]
            r = b.resolve(core.Choice(base, tag, list(w)))
            log(f"{name}: building again without " + ", ".join(w))
            rel = f"build/choices/{tag}/image.toml"
            os.makedirs(os.path.dirname(b.path(rel)), exist_ok=True)
            b.gen.write_if_changed(b.path(rel), core.to_toml(r.product))
            # it may be too large to link: only its pieces are wanted (each must be there, see below)
            subprocess.run(b.make(rel, "-k"), cwd=b.home, capture_output=True)
            builds.append(_Build(b, tag, r.product, builds[0].known))
        fw = index["firmwares"][b.key(base)] = {"macros": sorted(builds[0].macros), "incs": sorted(set(builds[0].v["GEN_INCS"].replace(builds[0].gen + "/", "GEN/").split())),
                                         "objects": {}, "apps": {}, "modules": {}, "pieces": {}, "data": {}, "first": None}

        def add(kind, key, needs, data):
            rows = fw[kind].setdefault(key, [])
            f = put(data)
            row = needs | {"file": f}
            if row not in rows:
                rows.append(row)
        for x in builds:
            v = x.v
            inc = lambda key, gen=x.gen: [f"-I{gen}", "-Iarch/armv7m/include"] + ["-I" + i for i in v.get(key, "").split()]  # noqa: E731
            coreb = [(f"{x.dir}/coreb/obj/{s}.o", s, ["-DMUNIX_CORE_B"] + inc("GEN_COREB_INCS")) for s in v["GEN_COREB_SRCS"].split()]
            embedded = [x.needs(coreb)] if coreb else []
            for m in v["GEN_MODULES"].split():
                n = x.needs([(f"{x.dir}/modules/{m}/obj/{s}.o", s, inc(f"GEN_MOD_{m}_INCS")) for s in v[f"GEN_MOD_{m}_SRCS"].split()])
                add("modules", m, n, read(f"{x.dir}/modules/{m}.mmod"))
                embedded.append(n)
            for p in v["GEN_PIECES"].split():
                n = x.needs([(f"{x.dir}/pieces/{p}/obj/{s}.o", s, inc("GEN_INCS")) for s in v[f"GEN_PIECE_{p}_SRCS"].split()])
                add("pieces", p, n, read(f"{x.dir}/pieces/{p}.piece"))
                embedded.append(n)
            for a in v["GEN_APPS"].split():
                n = x.needs([(f"{x.dir}/apps/{a}/obj/{s}.o", s, ["-Isdk/include"]) for s in v[f"GEN_APP_{a}_SRCS"].split()])
                add("apps", a, n, read(f"{x.dir}/apps/{a}.mapp"))
                embedded.append(n)
            for o, (key, srcs) in linked(v, os.path.basename(x.dir)).items():
                n = x.needs([(f"{x.dir}/obj/{s}.o", s, inc("GEN_INCS")) for s in srcs])
                if any(s.endswith(".S") and ".incbin" in x.text(x.source(s)) for s in srcs):
                    n = _both([n] + embedded)
                data = _strip(b.path(o))
                add("objects", key, n, data)
                if sha(data) not in index["stack"]:
                    index["stack"][sha(data)] = stack(b.stackcheck, b.path(o))
            for g in v["GEN_RES_GENS"].split():
                p = g.partition(":")[2].replace(x.gen + "/", "GEN/")
                add("data", p, {"set": {}, "rest": "", "made": {p: x.made[p]}}, read(p.replace("GEN/", x.gen + "/")))
        first = builds[0].v["GEN_FIRST"].strip()
        if first:
            d = os.path.basename(os.path.dirname(first))
            with tempfile.NamedTemporaryFile() as t:
                subprocess.run([os.environ.get("CROSS", "arm-none-eabi-") + "objcopy", "-g", b.path(f"build/{d}/{d}.elf"), t.name], check=True)
                fw["first"] = [f"build/{d}/{d}.elf", put(t.read())]
        log(f"{name}: " + ", ".join(f"{len(fw[k])} {k}" for k in ("objects", "apps", "modules", "pieces", "data")) + "; in more than one form: "
            + (", ".join(k for kind in ("objects", "apps", "modules", "pieces", "data") for k, r in fw[kind].items() if len(r) > 1) or "none"))
    with open(os.path.join(out, INDEX), "w", encoding="utf-8") as f:
        json.dump(index, f, separators=(",", ":"), sort_keys=True)
    # what the checks read: found by letting them run once
    for b in dict.fromkeys(b for b, _ in jobs):
        for top, p in sorted(_files(b, [x for y, x in jobs if y is b], index["headers"][os.path.basename(b.project) if b.project else ""])):
            to = os.path.join(beside, os.path.basename(b.project), p) if top else os.path.join(out, p)
            os.makedirs(os.path.dirname(to), exist_ok=True)
            shutil.copyfile(os.path.join(b.project if top else b.root, p), to)
    return index


READS = r"""
import sys, os, re, json
root, project, *bases = sys.argv[1:]
tops = [os.path.realpath(x) for x in (root, project) if x]
seen = set()
def note(path):
    p = os.path.realpath(path)
    for i, top in enumerate(tops):               # (MUNIX first: it may lie in the project)
        if p.startswith(top + "/"):
            seen.add((i, p[len(top) + 1:]))
            return
def hook(e, a):
    if e == "open" and isinstance(a[0], str) and os.path.isfile(a[0]):
        note(a[0])
sys.addaudithook(hook)
sys.dont_write_bytecode = True
sys.path.insert(0, root + "/builder")
import core, ready, link, web
b = core.Builder(root, project or None)
b._headers = json.load(sys.stdin)                # (known: else it reads every source)
for base in bases:
    b.optional(base)
    r = b.resolve(core.Choice(base, "pack"))
    b.script(r.product, r.cfg, lambda p: note(b.file(p)))
    b.gen.emit_config_h(r.cfg)
    b.gen.emit_sources_mk(r.cfg, r.dirs, b.root, b.path("v"), b.path("g"), b.project)
    isfile = os.path.isfile                      # (the notice only asks whether a licence is there, and counts patches)
    os.path.isfile = lambda p: isfile(p) and (note(p) or True)
    b.notice(r.cfg, r.dirs)
    os.path.isfile = isfile
    for d in {c["component"].get("vendor_dir") for c in b.gen.with_app_parts(r.cfg.components, r.dirs)[0]} - {None}:
        for p in b.gen.vendor_patches(os.path.join(b.root, d)):
            note(p)
seen = {(i, re.sub(r"__pycache__/(\w+)\.[^/]*$", r"\1.py", p)) for i, p in seen}      # (a module read from Python's cache)
print(json.dumps(sorted(x for x in seen if not x[1].startswith("build/"))))
"""


def _files(b, bases, headers):
    """{(0: below MUNIX or 1: below the project, path)} of every file the checks open"""
    r = subprocess.run([sys.executable, "-I", "-c", READS, b.root, b.project or "", *bases], cwd=b.home, capture_output=True, text=True, check=True,
                       input=json.dumps(headers))
    return {tuple(x) for x in json.loads(r.stdout)}
