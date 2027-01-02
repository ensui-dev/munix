#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""MUNIX build-time configuration generator.

Reads a product manifest (TOML) that names a board and a list of components,
resolves them against the SoC description, checks every resource claim, and
writes into the output directory:

  config.h     board pins and roles, key ladder, buffers, options
  image.ld     linker script: memory regions, fixed buffers, asserts
  sources.mk   sources, include dirs and per-product flags for make
  memory.txt   memory report (regions, budgets, buffers)
  licences.txt per-component licence and provenance report
  NOTICE.generated  notices of every component in the image (--notice)

The build fails (exit status 1) on: two owners for one pin, IRQ line, DMA
channel or request; a claim on a never-touch pin; any loaded region or
buffer overlapping the loader-owned RAM; a buffer outside its region or in a
forbidden range; a region over budget; a missing provider; a provenance or
licence violation (D-003, D-003a, D-012: see "provenance" below).

Helpers for vendored trees (third_party/<name>/):
  gen.py --hash-vendor DIR          print the tree hash for third_party/APPROVED.toml
  gen.py --apply-vendor DIR DEST    copy DIR to DEST and apply DIR/patches/*

Only the Python standard library is used (tomllib, Python >= 3.11).
"""
from __future__ import annotations

import argparse
import fnmatch
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tomllib
from dataclasses import dataclass, field, replace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import datafile  # noqa: E402

LAYERS = ("hal", "kernel", "soc-driver", "device-driver", "board", "service",
          "coreb-exec", "app-runtime", "codec-module", "dsp-module", "app", "test", "product", "sdk", "data")


class GenError(Exception):
    """Raised with every problem found, one per line."""

    def __init__(self, errors):
        self.errors = list(errors)
        super().__init__("\n".join(self.errors))


# --------------------------------------------------------------------------
# helpers

_PIN_NUM = re.compile(r"^GPIO(\d)_(\d{1,2})$")
_PIN_PORT = re.compile(r"^GPIO(\d)_([A-D])([0-7])$")


def parse_pin(name: str):
    """'GPIO2_16' or 'GPIO2_C0' -> (bank, number). Raises ValueError."""
    m = _PIN_NUM.match(name)
    if m:
        bank, num = int(m.group(1)), int(m.group(2))
    else:
        m = _PIN_PORT.match(name)
        if not m:
            raise ValueError(f"bad pin name {name!r}")
        bank = int(m.group(1))
        num = "ABCD".index(m.group(2)) * 8 + int(m.group(3))
    if num > 31:
        raise ValueError(f"bad pin number in {name!r}")
    return bank, num


def pin_str(pin) -> str:
    return f"GPIO{pin[0]}_{pin[1]}"


def overlaps(a0, a1, b0, b1) -> bool:
    """Half-open ranges [a0, a1) and [b0, b1) intersect."""
    return a0 < b1 and b0 < a1


def c_ident(s: str) -> str:
    return re.sub(r"[^A-Za-z0-9]", "_", s).upper()


@dataclass
class Buffer:
    owner: str
    name: str
    region: str
    size: int
    base: int | None = None
    load: bool = False
    align: int = 4
    across: bool = False                       # may run on into the memory that follows its region


@dataclass
class Config:
    """Result of a successful resolution."""
    product: dict
    soc: dict
    board: dict
    components: list
    image: dict
    pins: dict = field(default_factory=dict)        # (bank,num) -> (owner, role)
    roles_used: dict = field(default_factory=dict)  # role -> component
    irqs: dict = field(default_factory=dict)        # line -> (component, priority, band)
    exceptions: dict = field(default_factory=dict)  # name -> (component, priority, band)
    dma: dict = field(default_factory=dict)
    buffers: list = field(default_factory=list)
    options: dict = field(default_factory=dict)     # "comp.opt" -> value


# --------------------------------------------------------------------------
# provenance and licences (D-003, D-003a, D-012, D-013)
#
# Every component declares `origin = "own"` or `origin = "third-party"`.
# Third-party components also declare upstream, version, licence, decision,
# tests and vendor_dir, and must be registered in third_party/APPROVED.toml
# with the hash of their vendored tree. A registry entry whose `layers` name a
# kernel-side layer is the D-012 approval for that layer.

# Layer classes. Kernel side (D-012) = everything linked into the MUNIX image
# plus the core-B executive. Test images link the SoC layer into a device
# image, so they count as kernel side too. Codec modules and DSP stages are
# built and loaded separately (own licence, D-003); apps are separate binaries
# on the MIT SDK. Data is no code: a tool makes a file of the image's store from it, which is never linked.
LAYER_CLASS = {
    "hal": "kernel-side", "kernel": "kernel-side", "soc-driver": "kernel-side",
    "device-driver": "kernel-side", "board": "kernel-side", "service": "kernel-side",
    "coreb-exec": "kernel-side", "app-runtime": "kernel-side", "test": "kernel-side", "product": "kernel-side",
    "codec-module": "module", "dsp-module": "module",
    "app": "app",
    "sdk": "sdk",
    "data": "data",
}
KERNEL_SIDE_LAYERS = frozenset(k for k, v in LAYER_CLASS.items() if v == "kernel-side")
assert set(LAYER_CLASS) == set(LAYERS)

# Permissive licences that can be combined with GPL-2.0-only code.
_PERMISSIVE = ("MIT", "BSD-2-Clause", "BSD-3-Clause", "ISC", "Zlib", "0BSD", "MIT-0")
_COPYLEFT = ("GPL-2.0-only", "GPL-2.0-or-later", "GPL-3.0-only", "GPL-3.0-or-later",
             "LGPL-2.1-only", "LGPL-2.1-or-later", "LGPL-3.0-only", "LGPL-3.0-or-later")

# The licence matrix: layer class -> origin -> SPDX ids allowed.
#   own code: GPL-2.0-only with the MUNIX module exception (D-003); SDK MIT
#   (D-003a). Own module / app code may also be Apache-2.0 or MIT, e.g. glue
#   around an Apache-2.0 library, which GPL-2.0-only code cannot be combined with.
#   third-party on the kernel side: GPL-2.0-compatible permissive licences only.
#   Third-party GPL code does not carry our exception, so linking it into the
#   kernel image would take the exception away from every app and module.
#   Modules and apps are separate programs (the exception): any licence there,
#   subject to the per-unit compatibility check below. The SDK stays pure MIT.
#   Data (D-053): a file of its own in the image's store, so a licence made for texts and tables is fine there,
#   CC BY-SA; for code, in every other class, it is not.
LICENCE_MATRIX = {
    "kernel-side": {"own": ("GPL-2.0-only",), "third-party": _PERMISSIVE},
    "module":      {"own": ("GPL-2.0-only", "Apache-2.0", "MIT"),
                    "third-party": _PERMISSIVE + ("Apache-2.0",) + _COPYLEFT},
    "app":         {"own": ("GPL-2.0-only", "MIT", "Apache-2.0"),
                    "third-party": _PERMISSIVE + ("Apache-2.0",) + _COPYLEFT},
    "sdk":         {"own": ("MIT",), "third-party": ("MIT",)},
    "data":        {"own": ("GPL-2.0-only", "MIT"), "third-party": _PERMISSIVE + ("CC-BY-SA-4.0",)},
}
# Rejected in every layer, whatever the origin.
LICENCE_REJECTED = {
    "GPL-2.0": "deprecated SPDX id: write GPL-2.0-only or GPL-2.0-or-later",
}
# Licences that cannot be combined with GPL-2.0-only code in one linked unit (D-003).
GPL2_ONLY_INCOMPATIBLE = frozenset(("Apache-2.0", "GPL-3.0-only", "GPL-3.0-or-later",
                                    "LGPL-3.0-only", "LGPL-3.0-or-later"))
# Full names (NOTICE text) of every SPDX id the matrix allows somewhere.
LICENCE_NAMES = {
    "GPL-2.0-only": "GNU General Public License v2.0 only",
    "Apache-2.0": "Apache License 2.0", "MIT": "MIT License",
    "BSD-2-Clause": "BSD 2-Clause License", "BSD-3-Clause": "BSD 3-Clause License",
    "ISC": "ISC License", "Zlib": "zlib License", "0BSD": "BSD Zero Clause License",
    "MIT-0": "MIT No Attribution",
    "GPL-2.0-or-later": "GNU General Public License v2.0 or later",
    "GPL-3.0-only": "GNU General Public License v3.0 only",
    "GPL-3.0-or-later": "GNU General Public License v3.0 or later",
    "LGPL-2.1-only": "GNU Lesser General Public License v2.1 only",
    "LGPL-2.1-or-later": "GNU Lesser General Public License v2.1 or later",
    "LGPL-3.0-only": "GNU Lesser General Public License v3.0 only",
    "LGPL-3.0-or-later": "GNU Lesser General Public License v3.0 or later",
    "CC-BY-SA-4.0": "Creative Commons Attribution-ShareAlike 4.0 International",
}
KNOWN_SPDX = frozenset(LICENCE_NAMES) | frozenset(LICENCE_REJECTED)
assert all(i in LICENCE_NAMES for v in LICENCE_MATRIX.values() for ids in v.values() for i in ids)

ORIGINS = ("own", "third-party")
THIRD_PARTY_KEYS = ("upstream", "version", "licence", "decision", "tests", "vendor_dir")
REGISTRY_KEYS = ("name", "decision", "version", "sha256", "layers")
REGISTRY_PATH = "third_party/APPROVED.toml"
VENDOR_ROOT = "third_party"
# Include dirs every compile gets from the Makefile (not from a component).
GLOBAL_INCLUDES = {"arch/armv7m/include": "GPL-2.0-only"}
# Headers generated into build/<p>/gen (GPL-2.0-only headers).
GENERATED_HEADERS = ("config.h",)
OWN_COPYRIGHT = "Copyright (c) the MUNIX contributors"
MODULE_EXCEPTION_NAME = "MUNIX module and application exception"
MODULE_EXCEPTION_FILE = "LICENSES/exceptions/MUNIX-module-exception.txt"

_DECISION = re.compile(r"^D-\d{3}[a-z]?$")
_URL = re.compile(r"^(https?|git|ssh)://\S+$")
_SHA256 = re.compile(r"^[0-9a-f]{64}$")


def spdx_alternatives(expr: str):
    """'A OR B AND C' -> [['A'], ['B', 'C']] (AND binds tighter; no
    parentheses, no WITH, no '+'). Raises ValueError on anything else."""
    if not isinstance(expr, str) or not expr.strip():
        raise ValueError("empty licence expression")
    if any(t in expr for t in ("(", ")", " WITH ", "+")):
        raise ValueError(f"unsupported SPDX expression {expr!r} (use plain ids, AND, OR)")
    alts = []
    for alt in expr.split(" OR "):
        ids = [i.strip() for i in alt.split(" AND ")]
        if any(not i or " " in i for i in ids):
            raise ValueError(f"malformed SPDX expression {expr!r}")
        alts.append(ids)
    return alts


def licence_check(expr: str, layer: str, origin: str):
    """Check an SPDX expression against the licence matrix. Returns
    (errors, elected): elected = the first allowed OR alternative (ids)."""
    try:
        alts = spdx_alternatives(expr)
    except ValueError as e:
        return [str(e)], None
    errs = [f"unknown SPDX licence id {i!r}" for ids in alts for i in ids if i not in KNOWN_SPDX]
    if errs:
        return errs, None
    cls = LAYER_CLASS.get(layer)
    if cls is None or origin not in ORIGINS:
        return [], None   # reported elsewhere
    allowed = LICENCE_MATRIX[cls][origin]
    for ids in alts:
        if all(i in allowed for i in ids):
            return [], ids
    for ids in alts:
        for i in ids:
            if i in LICENCE_REJECTED:
                return [f"licence {expr!r} rejected: {LICENCE_REJECTED[i]}"], None
    return [f"licence {expr!r} not allowed for {origin} code in layer {layer!r} "
            f"(class {cls} allows {', '.join(allowed)})"], None


def unit_of(meta: dict) -> str:
    """The linked unit a component belongs to: every kernel-side component is
    linked into the kernel image; a module or app is its own unit unless its
    manifest names one (`unit = "<name>"`), so several components can form one
    module binary. Data is in none: check_data sees to it that nothing of it is linked."""
    if LAYER_CLASS.get(meta.get("layer")) == "data":
        return ""
    if LAYER_CLASS.get(meta.get("layer")) == "kernel-side":
        return "kernel image"
    return meta.get("unit") or meta.get("name", "?")


def check_unit_compat(components) -> list:
    """GPL-2.0-only code and GPL-2.0-only-incompatible licences (Apache-2.0,
    GPLv3, LGPLv3) must not be linked into the same unit (D-003)."""
    units: dict = {}
    for c in components:
        meta = c.get("component", {})
        if not meta.get("licence"):
            continue
        _, elected = licence_check(meta["licence"], meta.get("layer"), meta.get("origin"))
        if elected and unit_of(meta):
            units.setdefault(unit_of(meta), []).append((meta.get("name", "?"), elected))
    errors = []
    for unit, members in sorted(units.items()):
        gpl2 = [n for n, ids in members if "GPL-2.0-only" in ids]
        bad = [(n, i) for n, ids in members for i in ids if i in GPL2_ONLY_INCOMPATIBLE]
        if gpl2 and bad:
            errors.append(f"unit {unit!r}: GPL-2.0-only ({', '.join(gpl2)}) cannot be linked with "
                          + ", ".join(f"{n} ({i})" for n, i in bad) + " (D-003)")
    return errors


DATA_KEYS = ("name", "layer", "origin", "licence", "helper", "provides", *(k for k in THIRD_PARTY_KEYS if k != "licence"))


def check_data(c: dict, cname: str, resources: list) -> list:
    """A data component (layer "data", D-053): files that its [[generated]] rules make for the image's store, and nothing that is
    compiled, linked or included, so its licence stays its own. A source that pulls the made file in by itself (.incbin with a
    path into the build folder) isn't looked for; check_provenance finds the rules of other components that read its folder."""
    meta = c["component"]
    errors = [f"{cname}: data has no {k!r}: it is never part of a program" for k in sorted(set(meta) - set(DATA_KEYS))]
    errors += [f"{cname}: data has no [{k}]: it is never part of a program" for k in sorted(set(c) - {"component", "generated", "about"})]
    rules = c.get("generated", [])
    errors += [f"{cname}: data is only stored: its [[generated]] has no {k!r}" for g in rules for k in ("compile", "include") if g.get(k)]
    if not any(r.get("generated") == f"{cname}:{f}" for r in resources for g in rules for f in g.get("files", [])):
        errors.append(f"{cname}: data that no [[resource]] of the product stores: leave it out")
    return errors


APP_PERMS = ("display", "input", "player", "music", "settings", "system", "font", "data")   # munix/mapp.h MAPP_P_*


CONFINED_KIB = (4, 8, 16, 32, 64)


def confined_bits(app: dict) -> str:
    """A confined app's two windows, in confine.py's and mkapp.py's words. Small ones fit into more places."""
    return " ".join(f"--{n}-bits {(app.get(n + '_kib', 32) * 1024).bit_length() - 1}" for n in ("code", "data"))


def check_app_manifest(c: dict, cname: str) -> list:
    """An app component (layer "app"): its own ELF and container (sdk/tools/mkapp.py), never part of the image.
    It compiles against the SDK only (sdk/include), so it must not claim kernel resources."""
    meta, app = c["component"], c.get("app") or {}
    errors = []
    vm = app.get("vm")
    if vm not in (None, "wasm"):
        errors.append(f"{cname}: [app] vm must be \"wasm\" (a module for the VM) or absent (native)")
    if app.get("confined") and (vm or app.get("service") or app.get("pool") or meta.get("ldscript")):
        errors.append(f"{cname}: [app] confined: a native app by sdk/tools/confine.py, without vm, service, pool and ldscript")
    for key in ("code_kib", "data_kib"):
        if key in app and (not app.get("confined") or app[key] not in CONFINED_KIB):
            errors.append(f"{cname}: [app] {key} is a confined app's room: one of {', '.join(map(str, CONFINED_KIB))}")
    if not vm and not app.get("confined") and not meta.get("ldscript"):
        errors.append(f"{cname}: an app needs an ldscript (sdk/app.ld)")
    for key in ("irq", "exception", "pin", "dma", "buffer", "options"):
        if c.get(key):
            errors.append(f"{cname}: an app cannot claim [{key}]: it reaches the system through syscalls only")
    if meta.get("uses"):
        errors.append(f"{cname}: an app cannot use board roles")
    if not re.fullmatch(r"[a-z][a-z0-9_]{0,7}", str(app.get("file", ""))):
        errors.append(f"{cname}: [app] file must be 1-8 characters a-z 0-9 _ (the .mapp file name)")
    title = str(app.get("name", ""))
    if not 1 <= len(title) <= 16 or not title.isascii() or not title.isprintable():
        errors.append(f"{cname}: [app] name must be 1-16 printable ASCII characters")
    if not re.fullmatch(r"[a-z][a-z0-9_-]*(\.[a-z0-9_-]+)+", str(app.get("id", ""))) or len(app.get("id", "")) > 32:
        errors.append(f"{cname}: [app] id must be a reverse-DNS name of at most 32 characters")
    try:
        version_text(app.get("version", "1.0.0"), f"{cname}: [app]")
    except GenError as e:
        errors += e.errors
    for p in app.get("perms", []):
        if p not in APP_PERMS:
            errors.append(f"{cname}: [app] unknown permission {p!r} (known: {', '.join(APP_PERMS)})")
    if app.get("service") and (vm or app.get("perms") or app.get("fullscreen")):
        errors.append(f"{cname}: [app] a service (loaded on demand, D-041) is native, without perms and not fullscreen")
    if app.get("pool") and (vm or app.get("service")):
        errors.append(f"{cname}: [app] pool is for native apps: a module has its own way (heap, sys_mem_get), a service its host")
    if "lto" in app and (app["lto"] is not True or vm or app.get("confined")):
        errors.append(f"{cname}: [app] lto = true is for native apps that aren't confined")
    if "heap" in app and (not vm or not isinstance(app["heap"], int) or not 0 <= app["heap"] <= 0x100000):
        errors.append(f"{cname}: [app] heap is for a module (vm = \"wasm\"): bytes it uses behind its own data")
    st = app.get("stack", 2048)
    if not isinstance(st, int) or st < 1024 or st % 8:
        errors.append(f"{cname}: [app] stack must be a multiple of 8, at least 1024")
    return errors


def check_manifest_provenance(meta: dict):
    """Pure manifest checks: origin, third-party fields, licence matrix."""
    cname = meta.get("name", "?")
    errors = []
    origin = meta.get("origin")
    if origin not in ORIGINS:
        return [f"{cname}: origin must be \"own\" or \"third-party\", got {origin!r}"]
    if origin == "third-party":
        for k in THIRD_PARTY_KEYS:
            v = meta.get(k)
            if not isinstance(v, str) or not v.strip():
                errors.append(f"{cname}: third-party component needs {k!r}")
        up, dec, vd = meta.get("upstream"), meta.get("decision"), meta.get("vendor_dir")
        if isinstance(up, str) and up and not _URL.match(up):
            errors.append(f"{cname}: upstream {up!r} is not a URL")
        if isinstance(dec, str) and dec and not _DECISION.match(dec):
            errors.append(f"{cname}: decision {dec!r} is not a decision id like 'D-013'")
        if isinstance(vd, str) and vd:
            parts = vd.strip("/").split("/")
            if len(parts) != 2 or parts[0] != VENDOR_ROOT or parts[1] in ("", ".", ".."):
                errors.append(f"{cname}: vendor_dir {vd!r} must be {VENDOR_ROOT}/<name>")
    lic = meta.get("licence")
    if lic:   # a missing licence is reported by resolve()
        errs, _ = licence_check(lic, meta.get("layer"), origin)
        errors.extend(f"{cname}: {e}" for e in errs)
    return errors


# ---- vendored trees -------------------------------------------------------

VENDOR_HASH_MAGIC = b"munix-vendor-tree-v1\0"
VENDORIGNORE = ".vendorignore"


def _vendorignore(d):
    """Patterns from DIR/.vendorignore: one shell-style pattern per line
    (fnmatch, '*' also matches '/'), '#' starts a comment line; a pattern
    matches a file's relative POSIX path or any of its leading directories."""
    try:
        with open(os.path.join(d, VENDORIGNORE), encoding="utf-8") as f:
            lines = f.read().splitlines()
    except FileNotFoundError:
        return []
    return [ln.strip().rstrip("/") for ln in lines
            if ln.strip() and not ln.lstrip().startswith("#")]


def _ignored(rel, patterns):
    if rel == VENDORIGNORE or rel == "patches" or rel.startswith("patches/"):
        return False    # the ignore file and the patch series are always hashed
    parts = rel.split("/")
    for i in range(1, len(parts) + 1):
        prefix = "/".join(parts[:i])
        if any(fnmatch.fnmatchcase(prefix, p) for p in patterns):
            return True
    return False


def vendor_files(d):
    """Sorted relative POSIX paths of the regular files of a vendored tree,
    minus .vendorignore matches. Symlinks and special files are errors."""
    if not os.path.isdir(d):
        raise GenError([f"vendor tree {d!r} does not exist"])
    patterns = _vendorignore(d)
    out, errors = [], []
    for dirpath, dirnames, filenames in os.walk(d):
        reldir = os.path.relpath(dirpath, d).replace(os.sep, "/")
        reldir = "" if reldir == "." else reldir + "/"
        keep = []
        for n in sorted(dirnames):
            if os.path.islink(os.path.join(dirpath, n)):
                errors.append(f"{d}: symlink {reldir + n!r} in a vendored tree")
            elif not _ignored(reldir + n, patterns):
                keep.append(n)
        dirnames[:] = keep
        for n in filenames:
            full, rel = os.path.join(dirpath, n), reldir + n
            if _ignored(rel, patterns):
                continue
            if os.path.islink(full) or not os.path.isfile(full):
                errors.append(f"{d}: {rel!r} is not a regular file")
                continue
            out.append(rel)
    if errors:
        raise GenError(errors)
    return sorted(out, key=lambda r: r.encode("utf-8"))


def vendor_hash(d):
    """Deterministic sha256 of a vendored tree: a fixed magic, then for each
    file in byte order of its relative POSIX path: path, NUL, decimal length,
    NUL, contents. Independent of mtimes, modes, walk order and host OS."""
    h = hashlib.sha256(VENDOR_HASH_MAGIC)
    for rel in vendor_files(d):
        with open(os.path.join(d, *rel.split("/")), "rb") as f:
            data = f.read()
        h.update(rel.encode("utf-8") + b"\0" + str(len(data)).encode() + b"\0")
        h.update(data)
    return h.hexdigest()


def vendor_patches(d):
    """The patch series of a vendored tree (patches/*.patch|*.diff), in apply order."""
    pd = os.path.join(d, "patches")
    if not os.path.isdir(pd):
        return []
    return sorted(os.path.join(pd, n) for n in os.listdir(pd) if n.endswith((".patch", ".diff")))


def apply_vendor(src, dst, patch_cmd="patch"):
    """Copy a vendored tree (without patches/ and ignored files) to dst and
    apply its patch series there (patch -p1). The tree is never edited in place."""
    files = vendor_files(src)
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)
    for rel in files:
        if rel.startswith("patches/"):
            continue
        target = os.path.join(dst, *rel.split("/"))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copyfile(os.path.join(src, *rel.split("/")), target)
    for p in vendor_patches(src):
        r = subprocess.run([patch_cmd, "-p1", "--batch", "--forward", "--silent",
                            "-d", dst, "-i", os.path.abspath(p)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise GenError([f"{p}: patch failed: {(r.stdout + r.stderr).strip()}"])
    with open(os.path.join(dst, ".applied"), "w") as f:
        f.write(vendor_hash(src) + "\n")


# ---- registry and file-level checks ----------------------------------------

def _under(path, d):
    path, d = os.path.normpath(os.path.abspath(path)), os.path.normpath(os.path.abspath(d))
    return path == d or path.startswith(d + os.sep)


def logical(path, root, project=None):
    """A path as the build names it: from MUNIX's folder, or from the project's when it lies there. MUNIX may lie inside the
    project: then its files are MUNIX's all the same, and no name says where it lies."""
    if project is None or _under(path, root):
        return os.path.relpath(path, root)
    if not _under(path, project):
        raise GenError([f"{path} lies neither in the project nor in MUNIX"])
    return os.path.relpath(path, project)


def locate(name, root, project=None):
    """The file or folder behind such a name: the project's or MUNIX's. In both, it is an error: a name means one thing."""
    ours = os.path.join(root, name)
    if project is None:
        return ours
    if os.path.isabs(name) or os.path.normpath(name).split(os.sep)[0] == "..":
        raise GenError([f"{name!r} leaves the project's folder: name a part instead"])
    theirs = os.path.join(project, name)
    if os.path.exists(theirs) and not _under(theirs, root):
        if os.path.exists(ours):
            raise GenError([f"{name!r} is in the project and in MUNIX: give the project's another name"])
        return theirs
    return ours


def placed(command, root, project=None):
    """A command for make: in a project, $(M) stands before every file of MUNIX (the Makefile knows where that is)."""
    if project is None:
        return command
    return " ".join("$(M)" + w if not w.startswith("-") and os.path.exists(os.path.join(root, w))
                    and not os.path.exists(os.path.join(project, w)) else w for w in command.split())


def load_registry(root):
    """third_party/APPROVED.toml -> {name: entry}. A missing file = empty registry."""
    path = os.path.join(root, REGISTRY_PATH)
    try:
        data = load_toml(path)
    except FileNotFoundError:
        return {}
    return parse_registry(data)


def parse_registry(data):
    errors, reg = [], {}
    for e in data.get("approved", []):
        n = e.get("name", "?")
        for k in REGISTRY_KEYS:
            if k not in e:
                errors.append(f"{REGISTRY_PATH}: entry {n!r} lacks {k!r}")
        if not _SHA256.match(str(e.get("sha256", ""))):
            errors.append(f"{REGISTRY_PATH}: entry {n!r}: sha256 must be 64 lower-case hex digits")
        if not _DECISION.match(str(e.get("decision", ""))):
            errors.append(f"{REGISTRY_PATH}: entry {n!r}: bad decision id {e.get('decision')!r}")
        for lay in e.get("layers", []):
            if lay not in LAYERS:
                errors.append(f"{REGISTRY_PATH}: entry {n!r}: unknown layer {lay!r}")
        if n in reg:
            errors.append(f"{REGISTRY_PATH}: entry {n!r} listed twice")
        reg[n] = e
    if errors:
        raise GenError(errors)
    return reg


_INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)


def check_provenance(components, comp_dirs, root, registry, hasher=None):
    """File-level provenance checks; returns a list of errors.

    * third-party: registered in APPROVED.toml with the same decision and
      version, its layer allowed there, the vendored tree hash matching;
      sources and include dirs inside vendor_dir; test-evidence notes present.
      A kernel-side layer without an entry = no approved D-012 exception.
    * own: no source or include dir inside third_party/.
    * SDK (D-003a): no include dir, required provider or #include that
      reaches a non-MIT component, the global GPL include dirs or a
      generated header.
    """
    hasher = hasher or vendor_hash
    errors = []
    vroot = os.path.join(root, VENDOR_ROOT)
    hashes = {}
    info = []   # (meta, dir, abs include dirs)
    for c, d in zip(components, comp_dirs):
        meta = c.get("component", {})
        info.append((meta, d, [os.path.normpath(os.path.join(d, i)) for i in meta.get("include", [])]))

    for meta, d, incs in info:
        cname, layer, origin = meta.get("name", "?"), meta.get("layer"), meta.get("origin")
        paths = [("source", os.path.join(d, s)) for s in meta.get("sources", [])] + \
                [("include dir", i) for i in incs]
        if origin == "own":
            for what, p in paths:
                if _under(p, vroot):
                    errors.append(f"{cname}: own component has {what} "
                                  f"{os.path.relpath(p, root)!r} inside {VENDOR_ROOT}/")
            continue
        vd = meta.get("vendor_dir")
        if origin != "third-party" or not isinstance(vd, str) or not vd:
            continue    # reported by check_manifest_provenance
        vdir = os.path.join(root, vd)
        for what, p in paths:
            if not _under(p, vdir):
                errors.append(f"{cname}: {what} {os.path.relpath(p, root)!r} is outside "
                              f"vendor_dir {vd!r}")
        tests = meta.get("tests")
        if isinstance(tests, str) and tests and not os.path.isfile(os.path.join(root, tests)):
            errors.append(f"{cname}: test-evidence notes {tests!r} not found")
        entry = registry.get(cname)
        if entry is None:
            if layer in KERNEL_SIDE_LAYERS:
                errors.append(f"{cname}: third-party code in kernel-side layer {layer!r} "
                              f"without an approved exception in {REGISTRY_PATH} (D-012)")
            else:
                errors.append(f"{cname}: third-party component not registered in "
                              f"{REGISTRY_PATH} (pinned version and tree hash required)")
            continue
        for k in ("decision", "version"):
            if entry.get(k) != meta.get(k):
                errors.append(f"{cname}: {k} {meta.get(k)!r} does not match "
                              f"{REGISTRY_PATH} ({entry.get(k)!r})")
        if layer not in entry.get("layers", []):
            errors.append(f"{cname}: layer {layer!r} not allowed by {REGISTRY_PATH} "
                          f"(allowed: {', '.join(entry.get('layers', [])) or 'none'})")
        try:
            if vdir not in hashes:
                hashes[vdir] = hasher(vdir)
        except GenError as e:
            errors.extend(f"{cname}: {m}" for m in e.errors)
            continue
        if hashes[vdir] != entry.get("sha256"):
            errors.append(f"{cname}: vendored tree {vd!r} hash {hashes[vdir]} does not match "
                          f"{REGISTRY_PATH} ({entry.get('sha256')}); local changes belong "
                          f"in {vd}/patches/")

    # ---- data is made into files of the store by its own rules only (D-053)
    kept = [(m["vendor_dir"], m.get("name")) for m, _, _ in info if m.get("layer") == "data" and isinstance(m.get("vendor_dir"), str)]
    for c in components:
        cname = c.get("component", {}).get("name", "?")
        for vd, owner in kept:
            if cname != owner and any(_under(os.path.join(root, x), os.path.join(root, vd)) for g in c.get("generated", [])
                                      for x in [*g.get("deps", []), *str(g.get("command", "")).split()]):
                errors.append(f"{cname}: [[generated]] reads {vd!r}, which is data of {owner}: only its own rules may (D-053)")

    # ---- SDK purity (D-003a)
    foreign = []   # (abs dir, owner, licence) the SDK must not reach
    # an include dir inside an MIT component (an app compiling the SDK's UI toolkit into itself) stays the SDK's
    mit_dirs = [os.path.normpath(d) for meta, d, _ in info if meta.get("licence") == "MIT"]
    for meta, d, incs in info:
        if meta.get("licence") != "MIT":
            for x in incs + [os.path.normpath(d)]:
                if any(_under(x, m) for m in mit_dirs):
                    continue
                foreign.append((x, meta.get("name", "?"), meta.get("licence")))
    for g, lic in GLOBAL_INCLUDES.items():
        foreign.append((os.path.normpath(os.path.join(root, g)), g, lic))
    providers = {}
    for meta, _, _ in info:
        for p in meta.get("provides", []) + [meta.get("name")]:
            providers.setdefault(p, meta)

    def foreign_owner(path):
        for fdir, owner, lic in foreign:
            if _under(path, fdir):
                return owner, lic
        return None

    all_incs = [i for _, _, ii in info for i in ii] + \
        [os.path.normpath(os.path.join(root, g)) for g in GLOBAL_INCLUDES]
    for meta, d, incs in info:
        if meta.get("layer") != "sdk":
            continue
        cname = meta.get("name", "?")
        for i in incs:
            hit = foreign_owner(i)
            if hit:
                errors.append(f"{cname}: SDK include dir {os.path.relpath(i, root)!r} lies in "
                              f"{hit[0]} ({hit[1]}); the SDK must stay MIT (D-003a)")
        for req in meta.get("requires", []):
            prov = providers.get(req)
            if prov is not None and prov.get("licence") != "MIT":
                errors.append(f"{cname}: SDK requires {req!r} from {prov.get('name')} "
                              f"({prov.get('licence')}); the SDK must stay MIT (D-003a)")
        search = incs + [i for i in all_incs if i not in incs]
        for dirpath, _, filenames in os.walk(d):
            for n in sorted(filenames):
                if not n.endswith((".h", ".c", ".S", ".s")):
                    continue
                full = os.path.join(dirpath, n)
                rel = os.path.relpath(full, root)
                with open(full, encoding="utf-8", errors="replace") as f:
                    text = f.read()
                for kind, name in _INCLUDE.findall(text):
                    dirs = ([dirpath] if kind == '"' else []) + search
                    found = None
                    for sd in dirs:
                        cand = os.path.normpath(os.path.join(sd, name))
                        if os.path.isfile(cand):
                            found = cand
                            break
                    if found is None:
                        if name in GENERATED_HEADERS:
                            errors.append(f"{rel}: SDK file includes the generated GPL-2.0-only "
                                          f"header {name!r} (D-003a)")
                        continue
                    hit = foreign_owner(found)
                    if hit:
                        errors.append(f"{rel}: SDK file includes {name!r} from {hit[0]} "
                                      f"({hit[1]}); the SDK must stay MIT (D-003a)")
    return errors


def notice_missing(notice_text, components):
    """Problems with the repo NOTICE: the own copyright line, and every
    licence of an own component named in full."""
    out = []
    if OWN_COPYRIGHT not in notice_text:
        out.append(f"NOTICE lacks {OWN_COPYRIGHT!r}")
    for c in components:
        meta = c.get("component", {})
        if meta.get("origin") != "own":
            continue
        try:
            alts = spdx_alternatives(meta.get("licence", ""))
        except ValueError:
            continue
        for ids in alts:
            for i in ids:
                name = LICENCE_NAMES.get(i, i)
                if name not in notice_text:
                    out.append(f"NOTICE does not name the {name} ({i}) of own component "
                               f"{meta.get('name', '?')}")
    return out


# --------------------------------------------------------------------------
# resolution and checks (pure: works on already-parsed dicts, for unit tests)

def display_insets(disp: dict) -> list:
    """Hidden pixels at each end of the rows nearest the top and bottom edges of a panel with rounded corners
    (board.toml display.corner_radius, measured, plus corner_margin). Row i (0 = the edge row) hides inset[i] pixels at
    its left and at its right end; the same holds counting from the bottom. A pixel (x, y) of the top-left corner is
    hidden when (R - x)^2 + (R - y)^2 > R^2 with R = radius + margin (display_input.md DI-14); the other corners
    mirror it. Empty for a square panel."""
    r = int(disp.get("corner_radius", 0)) + int(disp.get("corner_margin", 0))
    out = []
    for y in range(r):
        x = 0
        while (r - x) ** 2 + (r - y) ** 2 > r * r:
            x += 1
        out.append(x)
    return out


UI_ROLES = ("caption", "body", "label", "title", "heading", "hero")


def check_ui(ui) -> list:
    """The product's [ui] section (docs/new-firmware.md): key names and types. The generators that read it (ui_tokens'
    themes and fonts) check the values against the tokens."""
    if not isinstance(ui, dict):
        return ["product: [ui] must be a table"]
    errors = []
    kinds = {"name": (str, "a string"), "themes": (list, "a list of names"), "styles": (list, "a list of names"),
             "large_text": (bool, "true or false"), "chars": (dict, "a table: text role = characters"),
             "scene": (dict, "a table: nodes, arena")}
    for k, v in ui.items():
        if k not in kinds:
            errors.append(f"product: unknown ui key {k!r} (known: {', '.join(kinds)})")
            continue
        typ, what = kinds[k]
        if not isinstance(v, typ):
            errors.append(f"product: ui.{k} must be {what}")
        elif typ is list and (not v or not all(isinstance(x, str) and x for x in v) or len(set(v)) != len(v)):
            errors.append(f"product: ui.{k} must be {what}, at least one, none twice")
        elif k == "name" and not (v.strip() and v.isprintable()):
            errors.append("product: ui.name must be a name that can be shown")
        elif k == "scene":
            for part, n in v.items():
                if part not in ("nodes", "arena"):
                    errors.append(f"product: unknown ui.scene key {part!r} (known: nodes, arena)")
                elif type(n) is not int:                       # (true is an int to isinstance)
                    errors.append(f"product: ui.scene.{part} must be a whole number")
        elif k == "chars":
            for role, chars in v.items():
                if role not in UI_ROLES:
                    errors.append(f"product: ui.chars: unknown text role {role!r} (known: {', '.join(UI_ROLES)})")
                elif not isinstance(chars, str):
                    errors.append(f"product: ui.chars.{role} must be a string of characters")
    return errors


ABOUT_TITLE_MAX = 40


def check_about(about, cname: str) -> list:
    """A component's optional [about] section: a title of a few plain words and a text that says what somebody gets or
    loses with it, for people who choose parts (docs/builder.md). Nothing of it goes into the image."""
    if not isinstance(about, dict):
        return [f"{cname}: [about] must be a table"]
    errors = [f"{cname}: unknown about key {k!r} (known: title, text)" for k in about if k not in ("title", "text")]
    for k in ("title", "text"):
        v = about.get(k)
        if not isinstance(v, str) or not v.strip() or not v.isprintable():
            errors.append(f"{cname}: about.{k} must be a line of text")
    if isinstance(about.get("title"), str) and len(about["title"]) > ABOUT_TITLE_MAX:
        errors.append(f"{cname}: about.title is longer than {ABOUT_TITLE_MAX} characters")
    return errors


def check_without(without, cname: str) -> list:
    """A component's optional [without] section: what a product changes besides its component list when it leaves this
    component out (docs/builder.md): files of the image's store that nobody would read then, and [ui] keys. The build
    itself doesn't apply it: a product says what it has."""
    if not isinstance(without, dict):
        return [f"{cname}: [without] must be a table"]
    errors = [f"{cname}: unknown without key {k!r} (known: stored, ui)" for k in without if k not in ("stored", "ui")]
    stored = without.get("stored", [])
    if not isinstance(stored, list) or not all(isinstance(x, str) and x for x in stored):
        errors.append(f"{cname}: without.stored must be a list of file names")
    return errors + [e.replace("product: ", f"{cname}: without: ", 1) for e in check_ui(without.get("ui", {}))]


# Interrupt priorities: 0 is the most urgent, this chip has the upper five bits. The kernel's critical sections hold
# back BASEPRI and everything after it: only those handlers ("kernel") may call the kernel, the ones before it
# ("unaware") are never held back and may not.
PRIO_STEP = 8
BASEPRI = 0x40
EXCEPTIONS = ("svcall", "pendsv", "systick", "debugmonitor")


def check_prio(entry: dict, who: str, keys: tuple) -> list:
    """An [[irq]] or [[exception]] claim's prio and band."""
    errors = [f"{who}: unknown key {k!r}" for k in sorted(set(entry) - set(keys))]
    prio, band = entry.get("prio"), entry.get("band")
    if type(prio) is not int or not 0 <= prio <= 0xFF or prio % PRIO_STEP:
        return errors + [f"{who}: prio must be a multiple of {PRIO_STEP} from 0x00 to 0xF8"]
    right = "unaware" if prio < BASEPRI else "kernel"
    if band != right:
        errors.append(f"{who}: priority {prio:#04x} needs band = \"{right}\" (the kernel holds back {BASEPRI:#04x} and up), "
                      f"not {band!r}")
    return errors


def check_fast(meta: dict, cname: str) -> list[str]:
    fast = meta.get("fast", [])
    ok = isinstance(fast, list) and all(x in meta.get("sources", []) for x in fast)
    return [] if ok else [f"{cname}: fast names files of its own sources"]


def resolve(soc: dict, board: dict, components: list, product: dict) -> Config:
    errors: list[str] = []
    s = soc.get("soc", {})
    irq_lines = int(s.get("irq_lines", 0))
    nbanks = int(s.get("gpio_banks", 0))
    memories = {m["name"]: m for m in soc.get("memory", [])}
    if "ui" in product:
        errors += check_ui(product["ui"])
    loader = soc.get("loader_owned", [])
    forbidden = soc.get("forbidden", [])

    # ---- image layout (SoC defaults, product may only shrink) ----------
    image = dict(soc.get("image", {}))
    for k, v in product.get("image", {}).items():
        if k not in image:
            errors.append(f"product: unknown image key {k!r}")
            continue
        if k in ("data_limit", "code_limit") and v > image[k]:
            errors.append(f"product: image.{k} = {v:#x} exceeds the SoC limit {image[k]:#x}")
        image[k] = v
    loaded_ranges = []
    if image:
        loaded_ranges = [("code", image["code_base"], image["code_limit"]),
                         ("data+bss", image["data_base"], image["data_limit"])]
        for what, a0, a1 in loaded_ranges:
            if a1 <= a0:
                errors.append(f"image: empty {what} range {a0:#x}-{a1:#x}")
            for lo in loader:
                if overlaps(a0, a1, lo["base"], lo["end"]):
                    errors.append(
                        f"image: loaded {what} range {a0:#x}-{a1:#x} overlaps "
                        f"loader-owned {lo['name']} {lo['base']:#x}-{lo['end']:#x}")
        if image["code_base"] > soc["image"]["code_base"] and not product.get("product", {}).get("first_stage"):
            errors.append("image: code_base above the SoC's needs a first_stage: the boot loader is given the SoC's")
        # the layout the SoC fixes stays, and code, data and stack lie in RAM, apart from each other
        for k in ("vectors", "stage3_base", "slot_size", "records"):
            if product.get("image", {}).get(k, soc["image"][k]) != soc["image"][k]:
                errors.append(f"product: image.{k} is fixed by the SoC ({soc['image'][k]:#x})")
        if image["stack_top"] <= image["stack_base"]:
            errors.append(f"image: stack range {image['stack_base']:#x}-{image['stack_top']:#x} is empty or upside down")
        spans = loaded_ranges + [("stack", image["stack_base"], image["stack_top"])]
        for what, a0, a1 in spans:
            if not any(m["base"] <= a0 and a1 <= m["base"] + m["size"] for m in memories.values()):
                errors.append(f"image: {what} range {a0:#x}-{a1:#x} not inside one memory")
        apart = spans if product.get("product", {}).get("sections", "sections.ld") == "sections.ld" else spans[1:]
        for i, (wa, a0, a1) in enumerate(apart):
            for wb, b0, b1 in apart[i + 1:]:
                if overlaps(a0, a1, b0, b1):
                    errors.append(f"image: {wa} range {a0:#x}-{a1:#x} overlaps the {wb} range {b0:#x}-{b1:#x}")
        if image["vectors"] != image["data_base"]:
            errors.append("image: the vector table must start section 0 data")
        if image["vectors"] & 0xFF:
            errors.append("image: vector table not 256-byte aligned")

    # ---- board pins ------------------------------------------------------
    bonded = board.get("board", {}).get("bonded", {})
    never = {}
    for name, why in board.get("board", {}).get("never_touch", {}).items():
        try:
            never[parse_pin(name)] = why
        except ValueError as e:
            errors.append(f"board: never_touch: {e}")

    def check_pin(name, who):
        try:
            p = parse_pin(name)
        except ValueError as e:
            errors.append(f"{who}: {e}")
            return None
        if p[0] >= nbanks:
            errors.append(f"{who}: {name}: no GPIO bank {p[0]} on this SoC")
            return None
        limit = bonded.get(f"gpio{p[0]}")
        if limit is not None and p[1] >= limit:
            errors.append(f"{who}: {name} is not bonded on this board's package")
            return None
        if p in never:
            errors.append(f"{who}: {name} is never-touch ({never[p]})")
            return None
        return p

    disp = board.get("board", {}).get("display")
    if disp:
        r = int(disp.get("corner_radius", 0)) + int(disp.get("corner_margin", 0))
        if disp.get("corner_radius", 0) < 0 or disp.get("corner_margin", 0) < 0:
            errors.append("board: display corner_radius / corner_margin must not be negative")
        elif 2 * r > min(int(disp["w"]), int(disp["h"])):
            errors.append(f"board: display corner radius {r} larger than half the panel")

    pins: dict = {}
    roles: dict = {}
    for entry in board.get("pin", []):
        p = check_pin(entry["pin"], "board")
        role = entry["role"]
        if role in roles:
            errors.append(f"board: role {role!r} defined twice")
        if p is None:
            continue
        if p in pins:
            errors.append(f"board: pin {pin_str(p)} has two roles: "
                          f"{pins[p][1]!r} and {role!r}")
            continue
        pins[p] = ("board", role)
        roles[role] = dict(entry, _pin=p)
    for entry in board.get("adc", []):
        role = entry["role"]
        if role in roles:
            errors.append(f"board: role {role!r} defined twice")
        roles[role] = dict(entry)

    # ---- components --------------------------------------------------------
    names = set()
    provided = set()
    for c in components:
        meta = c.get("component", {})
        cname = meta.get("name", "?")
        if cname in names:
            errors.append(f"component {cname!r} listed twice")
        names.add(cname)
        if meta.get("layer") not in LAYERS:
            errors.append(f"{cname}: unknown layer {meta.get('layer')!r}")
        core = meta.get("core", "a")
        if core not in ("a", "b"):
            errors.append(f"{cname}: core must be 'a' or 'b', not {core!r}")
        elif (core == "b" and meta.get("layer") not in ("coreb-exec", "codec-module", "dsp-module")) or \
                (core != "b" and meta.get("layer") in ("coreb-exec", "dsp-module")):
            errors.append(f"{cname}: core 'b' and layer 'coreb-exec', 'codec-module' or 'dsp-module' go together "
                          "('coreb-exec' and 'dsp-module' always run on core B)")
        elif core == "b":
            part = meta.get("layer") == "codec-module" and "module" not in c
            if not meta.get("ldscript") and not part:   # (a module part links into the modules that require it)
                errors.append(f"{cname}: a core-B component needs an ldscript")
            for key in ("irq", "exception", "pin", "dma", "buffer"):     # options are only defines in config.h, which
                if c.get(key):                               # the core-B build includes too
                    errors.append(f"{cname}: [{key}] claims are not supported for core B yet")
            if meta.get("uses"):
                errors.append(f"{cname}: board roles are not supported for core B yet")
            if part:
                if meta.get("requires"):
                    errors.append(f"{cname}: a module part cannot require other components")
                if not any(set(meta.get("provides", [])) & set(o.get("component", {}).get("requires", []))
                           for o in components if "module" in o):
                    errors.append(f"{cname}: a module part (a codec-module component without [module]) that no "
                                  "codec module requires")
            elif meta.get("layer") == "codec-module":
                mod = c.get("module") or {}
                mname, fmts = mod.get("name", ""), mod.get("formats", [])
                if not re.fullmatch(r"[a-z][a-z0-9_]{0,10}", str(mname)):
                    errors.append(f"{cname}: [module] name must be 1-11 characters a-z 0-9 _")
                if not fmts or len(fmts) > 2 or any(len(str(f)) != 4 or not str(f).isascii() for f in fmts):
                    errors.append(f"{cname}: [module] formats must list one or two four-character codes")
            if meta.get("layer") == "dsp-module":
                mod = c.get("module") or {}
                mname, sid = mod.get("name", ""), str(mod.get("id", ""))
                if not re.fullmatch(r"[a-z][a-z0-9_]{0,10}", str(mname)):
                    errors.append(f"{cname}: [module] name must be 1-11 characters a-z 0-9 _")
                if not re.fullmatch(r"[A-Za-z0-9_]{4}", sid):
                    errors.append(f"{cname}: [module] id must be four characters A-Z a-z 0-9 _")
        if meta.get("layer") == "app":
            errors.extend(check_app_manifest(c, cname))
        if meta.get("layer") == "data":
            errors.extend(check_data(c, cname, product.get("resource", [])))
        errors.extend(check_fast(meta, cname))
        if not isinstance(meta.get("helper", False), bool):     # for the builder: of no use by itself, it goes when
            errors.append(f"{cname}: helper must be true or false")     # no part that is left requires it
        if not all(x in meta.get("sources", []) for x in meta.get("helpers", [])):
            errors.append(f"{cname}: helpers are some of its sources")
        if "piece" in c:
            errors.extend(check_piece(c, cname, components))
        if "about" in c:
            errors.extend(check_about(c["about"], cname))
        if "without" in c:
            errors.extend(check_without(c["without"], cname))
        if not meta.get("licence"):
            errors.append(f"{cname}: no SPDX licence")
        errors.extend(check_manifest_provenance(meta))
        provided.update(meta.get("provides", []))
        provided.add(cname)
    errors.extend(check_unit_compat(components))

    roles_used: dict = {}
    irqs: dict = {}
    exceptions: dict = {}
    fallback: dict = {}
    dma: dict = {}
    buffers: list[Buffer] = []
    options: dict = {}
    dma_ctl = {d["controller"]: d for d in soc.get("dma", [])}
    overrides = dict(product.get("options", {}))

    for c in components:
        meta = c.get("component", {})
        cname = meta.get("name", "?")
        for req in meta.get("requires", []):
            if req not in provided:
                errors.append(f"{cname}: requires {req!r}, which no component provides")
        for role in meta.get("uses", []):
            if role not in roles:
                errors.append(f"{cname}: uses unknown board role {role!r}")
            elif role in roles_used:
                errors.append(f"{cname}: role {role!r} already used by {roles_used[role]}")
            else:
                roles_used[role] = cname
        for role in meta.get("parks", []):       # put in a safe state at start, before their owner runs: shared
            if role not in roles:
                errors.append(f"{cname}: parks unknown board role {role!r}")
            elif meta.get("layer") != "board":
                errors.append(f"{cname}: only a board component parks a role ({role!r})")
        for entry in c.get("pin", []):
            p = check_pin(entry["pin"], cname)
            if p is None:
                continue
            if p in pins:
                owner, role = pins[p]
                errors.append(f"{cname}: pin {pin_str(p)} already claimed by "
                              f"{owner} (role {role!r})")
                continue
            pins[p] = (cname, entry.get("role", "?"))
        for entry in c.get("irq", []):
            line = entry["line"]
            if not 0 <= line < irq_lines:
                errors.append(f"{cname}: IRQ {line} out of range 0..{irq_lines - 1}")
            elif line in irqs:
                errors.append(f"{cname}: IRQ {line} already claimed by {irqs[line][0]}")
            else:
                irqs[line] = (cname, entry.get("prio"), entry.get("band"))
            errors += check_prio(entry, f"{cname}: IRQ {line}", ("line", "prio", "band"))
        for entry in c.get("exception", []):
            exc = entry.get("name")
            into = fallback if entry.get("default") is True else exceptions
            if exc not in EXCEPTIONS:
                errors.append(f"{cname}: unknown exception {exc!r} (known: {', '.join(EXCEPTIONS)})")
            elif exc in into:
                errors.append(f"{cname}: exception {exc} already claimed by {into[exc][0]}")
            else:
                into[exc] = (cname, entry.get("prio"), entry.get("band"))
            errors += check_prio(entry, f"{cname}: exception {exc}", ("name", "prio", "band", "default"))
        for entry in c.get("dma", []):
            ctl = entry["controller"]
            if ctl not in dma_ctl:
                errors.append(f"{cname}: unknown DMA controller {ctl!r}")
                continue
            d = dma_ctl[ctl]
            ch, rq = entry.get("channel"), entry.get("request")
            if ch is not None:
                if not 0 <= ch < d["channels"]:
                    errors.append(f"{cname}: {ctl} channel {ch} out of range")
                elif (ctl, "ch", ch) in dma:
                    errors.append(f"{cname}: {ctl} channel {ch} already claimed by "
                                  f"{dma[(ctl, 'ch', ch)]}")
                else:
                    dma[(ctl, "ch", ch)] = cname
            if rq is not None:
                if not 0 <= rq < d["requests"]:
                    errors.append(f"{cname}: {ctl} request {rq} out of range")
                elif (ctl, "rq", rq) in dma:
                    errors.append(f"{cname}: {ctl} request {rq} already claimed by "
                                  f"{dma[(ctl, 'rq', rq)]}")
                else:
                    dma[(ctl, "rq", rq)] = cname
        for entry in c.get("buffer", []):
            buffers.append(Buffer(owner=cname, name=entry["name"],
                                  region=entry["region"], size=int(entry["size"]),
                                  base=entry.get("base"),
                                  load=bool(entry.get("load", False)),
                                  align=int(entry.get("align", 4)),
                                  across=bool(entry.get("across", False))))
        for oname, spec in c.get("options", {}).items():
            key = f"{cname}.{oname}"
            val = overrides.pop(key, spec.get("default"))
            typ = spec.get("type", "bool")
            if typ == "bool" and not isinstance(val, bool):
                errors.append(f"option {key}: expected bool, got {val!r}")
            if typ == "int" and (isinstance(val, bool) or not isinstance(val, int)):
                errors.append(f"option {key}: expected int, got {val!r}")
            if typ == "str":                       # with "form": what it has to look like, in words, for the message
                if not isinstance(val, str) or not re.fullmatch(r'[ !#-\[\]-~]*', val):
                    errors.append(f"option {key}: expected a text of printable ASCII (no quotes, no backslash), got {val!r}")
                elif "pattern" in spec and not re.fullmatch(spec["pattern"], val):
                    errors.append(f"option {key}: {val!r} isn't {spec.get('form', 'of the form ' + spec['pattern'])}")
            if spec.get("test_only") and val and not product.get("product", {}).get("test"):
                errors.append(f"option {key}: only for test images ([product] test = true), never in a firmware people use")
            options[key] = val
    for key in overrides:
        errors.append(f"product: option {key!r} matches no component option")

    # ---- buffers: placement and overlap ------------------------------------
    cursor = {}
    names_seen = set()
    for b in buffers:
        tag = f"{b.owner}: buffer {b.name!r}"
        if b.name in names_seen:
            errors.append(f"{tag}: name used twice")
        names_seen.add(b.name)
        m = memories.get(b.region)
        if m is None:
            errors.append(f"{tag}: unknown region {b.region!r}")
            continue
        r0, r1 = m["base"], m["base"] + m["size"]
        if b.across:                               # NOLOAD only: checked against the image's ranges below as well
            if b.load:
                errors.append(f"{tag}: a loaded buffer stays in one memory")
            r1 = max([r1] + [n["base"] + n["size"] for n in memories.values() if n["base"] == r1])
        if b.load and m.get("loadable", True) is False:
            errors.append(f"{tag}: region {b.region} cannot hold loaded data")
        if b.size <= 0:
            errors.append(f"{tag}: size must be positive")
            continue
        if b.align <= 0 or b.align & (b.align - 1):
            errors.append(f"{tag}: align must be a power of two, not {b.align}")
            continue
        if b.base is None:
            start = cursor.get(b.region, r0)
            start = (start + b.align - 1) & ~(b.align - 1)
            b.base = start
        if b.base % b.align:
            errors.append(f"{tag}: base {b.base:#x} not aligned to {b.align}")
        if b.base < r0 or b.base + b.size > r1:
            errors.append(f"{tag}: {b.base:#x}+{b.size:#x} outside region {b.region}")
        cursor[b.region] = max(cursor.get(b.region, r0), b.base + b.size)
        for fz in forbidden:
            if overlaps(b.base, b.base + b.size, fz["base"], fz["end"]):
                errors.append(f"{tag}: overlaps forbidden {fz['name']}")
        if b.load:
            if image and not any(a0 <= b.base and b.base + b.size <= a1 for _, a0, a1 in loaded_ranges):
                errors.append(f"{tag}: a loaded buffer must lie inside the image's code or data range")
            for lo in loader:
                if overlaps(b.base, b.base + b.size, lo["base"], lo["end"]):
                    errors.append(f"{tag}: loaded buffer overlaps loader-owned "
                                  f"{lo['name']} {lo['base']:#x}-{lo['end']:#x}")
        else:
            for what, a0, a1 in loaded_ranges + (
                    [("stack", image["stack_base"], image["stack_top"])] if image else []):
                if overlaps(b.base, b.base + b.size, a0, a1):
                    errors.append(f"{tag}: NOLOAD buffer overlaps the image {what} range")
    placed = sorted([b for b in buffers if b.base is not None], key=lambda b: b.base)
    for a, b in zip(placed, placed[1:]):
        if overlaps(a.base, a.base + a.size, b.base, b.base + b.size):
            errors.append(f"buffers {a.owner}:{a.name} and {b.owner}:{b.name} overlap")
    for rname, m in memories.items():
        end = m["base"] + m["size"]
        used = sum(min(b.size, max(0, end - b.base)) if b.across and b.base is not None else b.size
                   for b in buffers if b.region == rname)
        if used > m["size"]:
            errors.append(f"region {rname}: buffers use {used:#x} of {m['size']:#x}")

    # ---- the resource store (mkimage --res; specs architecture.md § 8.1): built apps and modules by name
    app_files = {c["app"]["file"]: c["app"] for c in components if c.get("component", {}).get("layer") == "app" and "app" in c}
    mod_names = {c["module"]["name"] for c in components
                 if c.get("component", {}).get("layer") in ("codec-module", "dsp-module") and "module" in c}
    seen = set()
    for r in product.get("resource", []):
        name = str(r.get("name", ""))
        if not re.fullmatch(r"[A-Za-z0-9_.-]{1,15}", name) or name in seen:
            errors.append(f"product: resource name {name!r} must be 1-15 characters A-Z a-z 0-9 _ . - and unique")
        seen.add(name)
        kinds = [k for k in ("app", "module", "piece", "generated") if k in r]
        if len(kinds) != 1:
            errors.append(f"product: resource {name!r} names exactly one of app, module, piece or generated")
        elif "generated" in r:
            # a file a component's [[generated]] rule writes for this product: "<component>:<file>"
            cname, _, gfile = str(r["generated"]).partition(":")
            gc = next((c for c in components if c.get("component", {}).get("name") == cname), None)
            if gc is None:
                errors.append(f"product: resource {name!r}: no component {cname!r} in this product")
            elif not any(gfile in g.get("files", []) for g in gc.get("generated", [])):
                errors.append(f"product: resource {name!r}: component {cname!r} generates no {gfile!r}")
        elif "app" in r and r["app"] not in app_files:
            errors.append(f"product: resource {name!r}: no app {r['app']!r} in this product")
        elif "module" in r and r["module"] not in mod_names:
            errors.append(f"product: resource {name!r}: no module {r['module']!r} in this product")
        elif "piece" in r and not any(type(c.get("piece")) is dict and c["piece"].get("name") == r["piece"] for c in components):
            errors.append(f"product: resource {name!r}: no piece {r['piece']!r} in this product")
        # arena: the buffer the product places this app into (tools/appfit.py checks the fit at build time);
        # arena_reserve: the bytes of it the product keeps for itself (its guards); arena_pool: the KiB that must be left
        # there for sys_mem_get() (an app with pool = true)
        if "arena" in r or "arena_reserve" in r or "arena_pool" in r:
            buf = next((b for b in buffers if b.name == r.get("arena")), None)
            reserve = r.get("arena_reserve", 0)
            if "app" not in r:
                errors.append(f"product: resource {name!r}: arena is for an app")
            elif buf is None:
                errors.append(f"product: resource {name!r}: no buffer {r.get('arena')!r} for its arena")
            elif not isinstance(reserve, int) or isinstance(reserve, bool) or not 0 <= reserve < buf.size:
                errors.append(f"product: resource {name!r}: arena_reserve must be 0 to the buffer's size")
            pool = r.get("arena_pool", 0)
            if not isinstance(pool, int) or isinstance(pool, bool) or pool < 0:
                errors.append(f"product: resource {name!r}: arena_pool is a number of KiB")
            elif pool and "app" in r and r["app"] in app_files and not app_files[r["app"]].get("pool"):
                errors.append(f"product: resource {name!r}: arena_pool is for an app with pool = true")
    if errors:
        raise GenError(errors)
    return Config(product=product, soc=soc, board=board, components=components,
                  image=image, pins=pins, roles_used=roles_used, irqs=irqs,
                  exceptions={**fallback, **exceptions},
                  dma=dma, buffers=buffers, options=options)


def check_piece(c: dict, who: str, components: list) -> list:
    """[piece]: this component's code is read from the resource store when it is needed (munix/piece.h)"""
    p, meta, errors = c["piece"], c.get("component", {}), []
    if type(p) is not dict:
        return [f"{who}: [piece] is a table with name and entries"]
    errors += [f"{who}: [piece] has no key {k!r}" for k in sorted(set(p) - {"name", "entries"})]
    if not re.fullmatch(r"[a-z][a-z0-9_]{0,14}", str(p.get("name", ""))):
        errors.append(f"{who}: [piece] name must be 1-15 characters a-z 0-9 _")
    elif sum(type(o.get("piece")) is dict and o["piece"].get("name") == p["name"] for o in components) > 1:
        errors.append(f"{who}: two pieces are called {p['name']!r}")
    e = p.get("entries")
    if type(e) is not list or not e or len(set(map(str, e))) != len(e) or \
            not all(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", str(x)) for x in e):
        errors.append(f"{who}: [piece] entries lists its functions, each once")
    if meta.get("core", "a") != "a" or meta.get("layer") != "service" or meta.get("origin") != "own":
        errors.append(f"{who}: a piece is a service of our own on core A")
    if not meta.get("sources") or not all(str(x).endswith(".c") for x in meta["sources"]):
        errors.append(f"{who}: a piece is made of C files")
    if meta.get("fast"):
        errors.append(f"{who}: a piece has no fast files: it is built small")
    for k in ("irq", "exception", "pin", "dma", "buffer", "generated"):
        if c.get(k):
            errors.append(f"{who}: a piece can't have [[{k}]]: it is not always there")
    if meta.get("uses"):
        errors.append(f"{who}: a piece can't use the board's pins: what it works on comes with its arguments")
    return errors


# --------------------------------------------------------------------------
# output

HDR_C = "/* SPDX-License-Identifier: GPL-2.0-only */\n/* Copyright (c) the MUNIX contributors */\n"
GEN_NOTE = "/* GENERATED by tools/gen.py from the product, board and component manifests. Do not edit. */\n"


VERSION = re.compile(r"([0-9]+)\.([0-9]+)(?:\.([0-9]+))?((?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?)")
VERSION_MAX = 31                # struct sys_status and the .mapp header keep the text and a NUL in 32 bytes


def version_text(v, what: str) -> str:
    """A version as it is kept and shown everywhere (D-052). SemVer is recommended, its form is asked for: two or three numbers of
    any size and, if wished, -beta or the like. A third number that isn't there is 0. sdk/tools/mkapp.py reads an app's the same way."""
    if not isinstance(v, str):
        raise GenError([f"{what}: version {v!r} must be in quotes (without them 1.10 is the number 1.1)"])
    m = VERSION.fullmatch(v)
    if not m:
        raise GenError([f"{what}: version {v!r}: want two or three numbers, such as 1.2 or 1.2.0, and -beta or the like if you wish"])
    out = f"{m[1]}.{m[2]}.{m[3] or '0'}{m[4]}"
    if len(out) > VERSION_MAX:
        raise GenError([f"{what}: version {out!r} has {len(out)} characters, at most {VERSION_MAX}"])
    return out


def version_numbers(text: str) -> list:
    """the three numbers of a version_text(), to compare two of them: 2027.01.02 is as new as 2027.1.2"""
    return [int(x) for x in VERSION.fullmatch(text).groups()[:3]]


def kernel_version() -> str:
    """the kernel's version (D-024): kernel/VERSION, one line"""
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "kernel", "VERSION")
    with open(p, encoding="utf-8") as f:
        return version_text(f.read().strip(), "kernel/VERSION")


def product_version(cfg: "Config") -> str:
    """the product's version (D-024): [product] version; 0.0.0 when it has none (test images)"""
    return version_text(cfg.product["product"].get("version", "0.0.0"), "product")


def check_own_lines(product, components):
    """[product] munix = the oldest MUNIX this firmware works with; main = the part that is its own program"""
    p, errors = product.get("product", {}), []
    if "munix" in p:
        have = kernel_version()
        try:
            want = version_text(p["munix"], "product: munix")
            if version_numbers(have) < version_numbers(want):
                errors.append(f"product: it needs MUNIX {want} or newer, this is {have}")
        except GenError as e:
            errors += e.errors
    if "version" in p:
        try:
            version_text(p["version"], "product")
        except GenError as e:
            errors += e.errors
    if "main" in p and not any(c.get("component", {}).get("name") == p["main"] and c["component"].get("layer") == "product"
                               for c in components):
        errors.append(f"product: main = {p['main']!r} isn't a part of this image with layer \"product\"")
    return errors


def product_title(cfg: "Config", key: str = "title") -> str:
    """the firmware's own name as its screens write it: [product] title, up to 15 printable ASCII characters; "" without one.
    key "variation": what sets this image apart from the firmware's others, in the same form"""
    t = cfg.product["product"].get(key, "")
    if not isinstance(t, str) or not re.fullmatch(r'(?:[!#-\[\]-~](?:[ !#-\[\]-~]{0,13}[!#-\[\]-~])?)?', t):
        raise SystemExit(f"product: {key} {t!r} is not 1 to 15 printable ASCII characters (no quotes, no backslash)")
    return t


def emit_config_h(cfg: Config) -> str:
    b = cfg.board.get("board", {})
    out = [HDR_C, GEN_NOTE, "#ifndef MUNIX_GEN_CONFIG_H\n#define MUNIX_GEN_CONFIG_H\n\n"]
    out.append(f'#define MUNIX_PRODUCT "{cfg.product["product"]["name"]}"\n')
    out.append(f'#define MUNIX_KERNEL_VERSION "{kernel_version()}"\n')
    out.append(f'#define MUNIX_PRODUCT_VERSION "{product_version(cfg)}"\n')
    out.append(f'#define MUNIX_PRODUCT_TITLE "{product_title(cfg)}"\n')
    out.append(f'#define MUNIX_PRODUCT_VARIATION "{product_title(cfg, "variation")}"\n')
    out.append(f'#define MUNIX_BOARD "{b.get("name", "?")}"\n')
    out.append(f'#define MUNIX_SOC "{cfg.soc["soc"]["name"]}"\n\n')
    disp = b.get("display")
    if disp:
        out.append(f"#define BOARD_DISPLAY_W {disp['w']}\n#define BOARD_DISPLAY_H {disp['h']}\n")
        ins = display_insets(disp)
        out.append("/* rounded corners: row i from the top or bottom edge hides BOARD_DISPLAY_INSET[i] pixels at each end\n"
                   "   (radius + margin from board.toml; 0 rows = a square panel) */\n")
        out.append(f"#define BOARD_DISPLAY_CORNER_R {int(disp.get('corner_radius', 0))}\n")
        out.append(f"#define BOARD_DISPLAY_FB_COLUMNS_RTL {1 if disp.get('fb', 'rows') == 'columns-rtl' else 0}\n")
        out.append(f"#define BOARD_DISPLAY_INSET_ROWS {len(ins)}\n")
        if ins:
            out.append("#define BOARD_DISPLAY_INSET_INIT { " + ", ".join(str(v) for v in ins) + " }\n")
        out.append("\n")
    out.append("/* Board pin roles: GPIO_PIN(bank, n) = bank << 5 | n */\n")
    for entry in cfg.board.get("pin", []):
        bank, num = parse_pin(entry["pin"])
        ident = c_ident(entry["role"])
        used = cfg.roles_used.get(entry["role"])
        out.append(f"#define BOARD_PIN_{ident} (({bank}u << 5) | {num}u)"
                   f"  /* {entry['pin']}{', used by ' + used if used else ''} */\n")
        if "active" in entry:
            out.append(f"#define BOARD_{ident}_ACTIVE_HIGH {1 if entry['active'] == 'high' else 0}\n")
    for entry in cfg.board.get("adc", []):
        out.append(f"#define BOARD_ADC_{c_ident(entry['role'])} {entry['channel']}u\n")
    ladder = cfg.board.get("keys", {}).get("ladder")
    if ladder:
        keys = []
        for lo, hi, k in ladder["ranges"]:
            if k not in keys:
                keys.append(k)
        out.append("\n/* Key ladder (ADC codes, inclusive ranges) */\n")
        out.append("enum board_key {\n    KEY_NONE = 0,\n")
        for i, k in enumerate(keys, 1):
            out.append(f"    KEY_{c_ident(k)} = {i},\n")
        out.append(f"    KEY_COUNT = {len(keys) + 1}\n}};\n")
        out.append(f"#define BOARD_KEY_RELEASED {ladder['released']}u\n")
        out.append(f"#define BOARD_KEY_LADDER_N {len(ladder['ranges'])}u\n")
        out.append("#define BOARD_KEY_LADDER_INIT { \\\n")
        for lo, hi, k in ladder["ranges"]:
            out.append(f"    {{ {lo}u, {hi}u, KEY_{c_ident(k)} }}, \\\n")
        out.append("}\n")
        names = ", ".join(f'"{k}"' for k in keys)
        out.append(f'#define BOARD_KEY_NAMES_INIT {{ "NONE", {names} }}\n')
        lk = cfg.board.get("keys", {}).get("loader_key")
        if lk:
            out.append(f"#define BOARD_LOADER_KEY KEY_{c_ident(lk)}\n")
    kcfg = cfg.board.get("keys", {})
    if "wheel_steps_per_detent" in kcfg:
        out.append(f"#define BOARD_WHEEL_STEPS_PER_DETENT {int(kcfg['wheel_steps_per_detent'])}\n")
    if "wheel_up_sign" in kcfg:
        sign = int(kcfg["wheel_up_sign"])
        if sign not in (-1, 1):
            raise SystemExit("board.toml: keys.wheel_up_sign must be -1 or 1")
        out.append(f"#define BOARD_WHEEL_UP_SIGN ({sign})\n")
    out.append("\n/* Image layout */\n")
    for k, v in cfg.image.items():
        out.append(f"#define CFG_IMAGE_{c_ident(k)} {v:#x}u\n")
    out.append("\n/* Buffers */\n")
    for buf in cfg.buffers:
        ident = c_ident(buf.name)
        out.append(f"#define CFG_BUF_{ident}_BASE {buf.base:#010x}u\n")
        out.append(f"#define CFG_BUF_{ident}_SIZE {buf.size:#x}u\n")
    for r in cfg.product.get("resource", []):    # what tools/appfit.py leaves out, for the product to compare
        if "app" in r and "arena" in r:
            out.append(f"#define CFG_RES_{c_ident(r['name'])}_RESERVE {r.get('arena_reserve', 0):#x}u\n")
    out.append("\n/* Options */\n")
    for key, val in cfg.options.items():
        v = (1 if val else 0) if isinstance(val, bool) else f'"{val}"' if isinstance(val, str) else val
        out.append(f"#define CFG_{c_ident(key)} {v}\n")
    out.append("\n#endif\n")
    return "".join(out)


def emit_linker(cfg: Config, sections_ld: str) -> str:
    im = cfg.image
    out = [f"/* SPDX-License-Identifier: GPL-2.0-only */\n/* Copyright (c) the MUNIX contributors */\n",
           GEN_NOTE, "\nENTRY(Reset_Handler)\n\nMEMORY\n{\n",
           f"    CODE (rx)  : ORIGIN = {im['code_base']:#010x}, LENGTH = {im['code_limit'] - im['code_base']:#x}\n",
           f"    DATA (rw)  : ORIGIN = {im['data_base']:#010x}, LENGTH = {im['data_limit'] - im['data_base']:#x}\n",
           "}\n\n",
           f"__stack_base = {im['stack_base']:#010x};\n",
           f"__stack_top = {im['stack_top']:#010x};\n"]
    for buf in cfg.buffers:
        out.append(f"__buf_{c_ident(buf.name).lower()} = {buf.base:#010x}; "
                   f"/* {buf.size:#x} bytes, {'loaded' if buf.load else 'NOLOAD'} */\n")
    out.append(f"\nINCLUDE {sections_ld}\n\n")
    out.append(f"ASSERT(ADDR(.text) == {im['code_base']:#x}, \"section 0 code must start at the stage3 base\")\n")
    out.append(f"ASSERT(ADDR(.data) == {im['vectors']:#x}, \"the vector table must start section 0 data\")\n")
    out.append(f"ASSERT(__bss_end <= {im['data_limit']:#x}, \"data + bss reach the loader-owned RAM\")\n")
    out.append(f"ASSERT(ADDR(.text) + SIZEOF(.text) <= {im['code_limit']:#x}, \"code reaches the loader-owned RAM\")\n")
    return "".join(out)


def _mk_path(p):
    return p.replace(" ", "\\ ")


# what the kernel's system calls reach through a table of functions (tools/stackcheck.py --through)
STACK_THROUGH = ("tell_got=fb_got_it", "mem_ask=appmem_ask_app")


def emit_stack_rule(root: str) -> str:
    """how much stack a system call may use, from the kernel's header: tools/stackcheck.py's options"""
    path = os.path.join(root, "kernel", "include", "munix", "kernel.h")
    if not os.path.exists(path):                 # (no rule: stackcheck.py refuses to run without one)
        return ""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    n = {}
    for name in ("K_CALL_WORDS", "K_CANARY_WORDS"):
        m = re.search(rf"^#define {name}\s+(\d+)u?\b", text, re.M)
        if not m:
            raise GenError([f"kernel.h: no number for {name}"])
        n[name] = m.group(1)
    return f"GEN_CALL_WORDS := --words {n['K_CALL_WORDS']}\n" \
           f"GEN_STACK_RULE := --words {n['K_CALL_WORDS']} --canary {n['K_CANARY_WORDS']} " \
           + " ".join("--through " + x for x in STACK_THROUGH) + "\n"


# what may be joined: not the kernel and the hardware's parts, which hold code that must stay as it is written (start,
# context switch, register order)
JOINED_DIRS = ("services/", "products/")


def joined_sources(cfg: Config, comp_dirs: list, root: str, project: str | None = None) -> list:
    """[product] joined = ["<part>", ...]: the C files below JOINED_DIRS of these parts and of all they require, directly or
    through others. Parts that a firmware always has: then no choice changes the list."""
    roots = cfg.product["product"].get("joined", [])
    who, pieces = {}, {d for c, d in zip(cfg.components, comp_dirs) if "piece" in c}
    for c, d in zip(cfg.components, comp_dirs):
        for prov in c["component"].get("provides", []) + [c["component"]["name"]]:
            who[prov] = (c["component"], d)
    if type(roots) is not list or not all(r in who for r in roots):
        raise GenError([f"product: joined = {roots!r} isn't a list of parts that the image has"])
    todo, seen, srcs = list(roots), set(), []
    while todo:
        meta, d = who.get(todo.pop(), (None, None))
        if meta is None or meta["name"] in seen:
            continue
        seen.add(meta["name"])
        todo += meta.get("requires", [])
        if meta.get("core", "a") == "a" and meta.get("layer") != "app" and meta.get("origin") != "third-party" and d not in pieces:
            files = [os.path.join(d, x) for x in meta.get("sources", [])]
            srcs += [n for n, own in ((logical(f, root, project), project is not None and not _under(f, root)) for f in files)
                     if n.endswith(".c") and (own or n.startswith(JOINED_DIRS))]
    return sorted(srcs)


def emit_ui(cfg: Config) -> str:
    """The product's [ui] section as a file of its own, for the tools that make its fonts and themes: of a variant, the
    complete one (load_image), which its image.toml doesn't have."""
    def val(v):
        if isinstance(v, dict):
            return "{ " + ", ".join(f"{json.dumps(k, ensure_ascii=False)} = {val(x)}" for k, x in v.items()) + " }"
        if isinstance(v, list):
            return "[" + ", ".join(val(x) for x in v) + "]"
        return json.dumps(v, ensure_ascii=False)
    return "# GENERATED by tools/gen.py. Do not edit.\n[ui]\n" + \
        "".join(f"{json.dumps(k, ensure_ascii=False)} = {val(v)}\n" for k, v in cfg.product.get("ui", {}).items())


def emit_sources_mk(cfg: Config, comp_dirs: list, root: str, vendor_out: str | None = None,
                    gen_out: str | None = None, project: str | None = None) -> str:
    """Sources and include dirs for make. Third-party sources and include dirs
    are compiled from vendor_out/<name>/, a copy of the vendored tree with its
    patch series applied (rules emitted here), never from third_party/."""
    out = ["# GENERATED by tools/gen.py. Do not edit.\n"]
    srcs, incs, stamps, rules, generated = [], [], [], [], []
    b_srcs, b_incs, b_ld = [], [], []
    mods, apps, wasm_apps, pieces = [], [], [], []
    lto = {}                                     # apps whose files are optimised together when they are linked: their fast files
    confined_apps = []
    # module parts (codec-module components without [module], e.g. a third-party table set): no build of their own,
    # their sources and include dirs go into each module that requires them
    parts = {}
    for c, d in zip(cfg.components, comp_dirs):
        m = c["component"]
        if m.get("core", "a") == "b" and m.get("layer") == "codec-module" and "module" not in c:
            if m.get("origin") == "third-party" and vendor_patches(os.path.join(root, m["vendor_dir"])):
                raise GenError([f"{m.get('name')}: a patched vendored tree as a module part is not supported yet"])
            for prov in m.get("provides", []):
                parts[prov] = (m, d)
    for c, d in zip(cfg.components, comp_dirs):
        meta = c["component"]
        if meta.get("layer") == "app":
            # an app: its own ELF and container (sdk/tools/mkapp.py), copied to the card, never in the image
            app = c["app"]
            rel = lambda x: logical(os.path.join(d, x), root, project)  # noqa: E731
            flags = [f"--name '{app['name']}'", f"--id {app['id']}", f"--version {version_text(app.get('version', '1.0.0'), app['name'])}"]
            if app.get("vm") == "wasm":
                flags.append("--wasm")
                if app.get("heap"):
                    flags.append(f"--heap {app['heap']}")
            else:
                flags.append(f"--stack {app.get('stack', 2048)}")
            if app.get("perms"):
                flags.append("--perms " + ",".join(app["perms"]))
            if app.get("fullscreen"):
                flags.append("--fullscreen")
            if app.get("pool"):
                flags.append("--pool")
            if app.get("service"):
                flags.append("--service")
            if app.get("confined"):
                flags.append("--confined " + confined_bits(app))
            entry = (app["file"], [rel(x) for x in meta.get("sources", [])], [rel(x) for x in meta.get("include", [])],
                     rel(meta["ldscript"]) if meta.get("ldscript") else "", " ".join(flags))
            if app.get("lto"):
                lto[app["file"]] = [rel(x) for x in meta.get("fast", [])]
            (wasm_apps if app.get("vm") == "wasm" else confined_apps if app.get("confined") else apps).append(entry)
            continue
        if meta.get("core", "a") == "b" and meta.get("layer") in ("codec-module", "dsp-module"):
            # a codec module or DSP stage: its own ELF and container (tools/mkmod.py), embedded by name
            if "module" not in c:
                continue                                # a module part: built into the modules that require it
            mod = c["module"]
            rel = lambda x: logical(os.path.join(d, x), root, project)  # noqa: E731
            dsp = meta["layer"] == "dsp-module"
            msrcs = [rel(x) for x in meta.get("sources", [])]
            mincs = [rel(x) for x in meta.get("include", [])]
            for req in meta.get("requires", []):
                if req in parts:
                    pm, pd = parts[req]
                    msrcs += [logical(os.path.join(pd, x), root, project) for x in pm.get("sources", [])]
                    mincs += [logical(os.path.join(pd, x), root, project) for x in pm.get("include", [])]
            mods.append((mod["name"], msrcs, mincs, rel(meta["ldscript"]),
                         mod["id"] if dsp else ",".join(mod["formats"]), "dsp" if dsp else "decoder"))
            continue
        if meta.get("core", "a") == "b":
            # core B: own ELF, own link script; own code only (no vendoring)
            b_srcs += [logical(os.path.join(d, x), root, project) for x in meta.get("sources", [])]
            b_incs += [logical(os.path.join(d, x), root, project) for x in meta.get("include", [])]
            b_ld.append(logical(os.path.join(d, meta["ldscript"]), root, project))
            continue
        if "piece" in c:                         # its own file in the store; the image knows its headers only
            pieces.append((c["piece"], [logical(os.path.join(d, x), root, project) for x in meta["sources"]]))
            incs += [logical(os.path.join(d, x), root, project) for x in meta.get("include", [])]
            continue
        csrcs = [os.path.join(d, s) for s in meta.get("sources", [])]
        cincs = [os.path.join(d, i) for i in meta.get("include", [])]
        if meta.get("origin") == "third-party" and vendor_out is not None:
            vdir = os.path.join(root, meta["vendor_dir"])
            vbuild = os.path.join(vendor_out, os.path.basename(meta["vendor_dir"].rstrip("/")))
            rebase = lambda p: os.path.join(vbuild, os.path.relpath(p, vdir))  # noqa: E731
            csrcs, cincs = [rebase(p) for p in csrcs], [rebase(p) for p in cincs]
            stamp = logical(os.path.join(vbuild, ".applied"), root, project)
            deps = [logical(os.path.join(vdir, *r.split("/")), root, project)
                    for r in vendor_files(vdir)]
            stamps.append(stamp)
            rules.append(f"{stamp}: {' '.join(_mk_path(x) for x in deps)}\n"
                         "\t$(PYTHON) " + placed(f"tools/gen.py --apply-vendor {logical(vdir, root, project)} "
                                                 f"{logical(vbuild, root, project)}", root, project) + "\n")
            if csrcs:
                rules.append(" ".join(logical(x, root, project) for x in csrcs) + f": {stamp} ;\n")
        srcs += [logical(x, root, project) for x in csrcs]
        incs += [logical(x, root, project) for x in cincs]
        # files a component's tool writes per product (e.g. ui/core's font tables, generated from the product's UI
        # tokens and in its board's frame-buffer order): built into <gen>/<component>/, then compiled like sources
        for g in c.get("generated", []):
            if gen_out is None:
                break
            gdir = logical(os.path.join(gen_out, meta["name"]), root, project)
            prod = cfg.product["product"]
            ui = logical(os.path.join(gen_out, "ui.toml"), root, project) if "ui" in cfg.product else ""
            subst = {"out": gdir, "board": prod["board"], "tokens": prod.get("ui_tokens", "ui/theme/tokens.toml"),
                     # an image with its own font file keeps some sizes only there: both commands know it
                     "stored": "--stored" if any(r.get("generated") == "res:large.mfnt"
                                                 for r in cfg.product.get("resource", [])) else "",
                     # the product's own choice of themes and fonts: only then do its generators read them (emit_ui's file:
                     # a variant's own image.toml has only what it adds)
                     "ui": f"--ui {ui}" if ui else ""}
            # nothing compiles it and the image doesn't store it: not made
            if not g.get("compile") and not g.get("include") and \
                    not any(r.get("generated") == f"{meta['name']}:{f}" for r in cfg.product.get("resource", [])
                            for f in g["files"]):
                continue
            outs = [os.path.join(gdir, f) for f in g["files"]]
            deps = [logical(locate(x, root, project), root, project) for x in g.get("deps", [])] + \
                   [subst["board"], subst["tokens"]] + ([ui] if "{ui}" in g["command"] and ui else [])
            look = locate(subst["tokens"], root, project)
            if "{tokens}" in g["command"] and os.path.exists(look):      # the drawings those name are inputs too
                with open(look, "rb") as f:
                    deps += [logical(x, root, project) for x in datafile.all_of(tomllib.load(f))]
            rules.append(f"{' '.join(outs)} &: {' '.join(_mk_path(x) for x in deps)}\n"
                         f"\t$(PYTHON) {placed(g['command'].format(**subst), root, project)}\n")
            generated += outs
            srcs += [os.path.join(gdir, f) for f in g.get("compile", [])]
            incs += [os.path.join(gdir, i) for i in g.get("include", [])]
    out.append(emit_stack_rule(root))
    out.append("GEN_SRCS := " + " ".join(srcs) + "\n")
    joined = joined_sources(cfg, comp_dirs, root, project)
    if joined:
        out.append("GEN_JOINED_SRCS := " + " ".join(joined) + "\n")
    out.append("GEN_INCS := " + " ".join(incs) + "\n")
    out.append(f"GEN_IMAGE := {cfg.product['product'].get('image', 'IMAGE.IMG')}\n")
    out.append(f"GEN_MKIMAGE_FLAGS := {cfg.product['product'].get('mkimage_flags', '')}\n")
    out.append(f"GEN_FIRST := {cfg.product['product'].get('first_stage', '')}\n")
    ver = ""                                      # the header's x.y.z: the product version's numeric part (D-024)
    if "version" in cfg.product["product"]:
        ver = "--version " + ".".join(map(str, version_numbers(product_version(cfg))))
    out.append(f"GEN_MKIMAGE_VERSION := {ver}\n")
    res = cfg.product.get("resource", [])
    out.append("GEN_RES_APPS := " + " ".join(f"{r['name']}:{r['app']}" for r in res if "app" in r) + "\n")
    out.append("GEN_RES_MODS := " + " ".join(f"{r['name']}:{r['module']}" for r in res if "module" in r) + "\n")
    out.append("GEN_RES_PIECES := " + " ".join(f"{r['name']}:{r['piece']}" for r in res if "piece" in r) + "\n")
    out.append("GEN_PIECES := " + " ".join(p["name"] for p, _ in pieces) + "\n")
    helpers = [logical(os.path.join(d, x), root, project) for c, d in zip(cfg.components, comp_dirs) for x in c["component"].get("helpers", [])]
    for p, psrcs in pieces:
        psrcs = psrcs + helpers                  # (the linker leaves out what the piece doesn't call)
        out.append(f"GEN_PIECE_{p['name']}_SRCS := " + " ".join(psrcs) + "\n")
        out.append(f"GEN_PIECE_{p['name']}_ENTRIES := " + ",".join(p["entries"]) + "\n")
    gens = []
    for r in res:
        if "generated" in r and gen_out is not None:
            cname, _, gfile = str(r["generated"]).partition(":")
            gens.append(f"{r['name']}:{logical(os.path.join(gen_out, cname, gfile), root, project)}")
    out.append("GEN_RES_GENS := " + " ".join(gens) + "\n")
    bsize = {b.name: b.size for b in cfg.buffers}
    out.append("GEN_RES_FITS := " + " ".join(f"{r['name']}:{r['app']}:{bsize[r['arena']] - r.get('arena_reserve', 0)}"
                                             + (f":{r['arena_pool']}:{r.get('arena_reserve', 0)}" if r.get("arena_pool") else "")
                                             for r in res if "app" in r and "arena" in r) + "\n")
    out.append("GEN_VENDOR_STAMPS := " + " ".join(stamps) + "\n")
    out.append("GEN_GENERATED := " + " ".join(generated) + "\n")
    out.append("GEN_COREB_SRCS := " + " ".join(b_srcs) + "\n")
    out.append("GEN_COREB_INCS := " + " ".join(b_incs) + "\n")
    out.append("GEN_COREB_LD := " + " ".join(b_ld) + "\n")
    out.append("GEN_MODULES := " + " ".join(m[0] for m in mods) + "\n")
    for name, msrcs, mincs, mld, mfmts, mtype in mods:
        out.append(f"GEN_MOD_{name}_SRCS := " + " ".join(msrcs) + "\n")
        out.append(f"GEN_MOD_{name}_INCS := " + " ".join(mincs) + "\n")
        out.append(f"GEN_MOD_{name}_LD := {mld}\n")
        out.append(f"GEN_MOD_{name}_FORMATS := {mfmts}\n")
        out.append(f"GEN_MOD_{name}_TYPE := {mtype}\n")
    out.append("GEN_WASM_APPS := " + " ".join(a[0] for a in wasm_apps) + "\n")
    for name, asrcs, aincs, _ld, aflags in wasm_apps:
        out.append(f"GEN_WAPP_{name}_SRCS := " + " ".join(asrcs) + "\n")
        out.append(f"GEN_WAPP_{name}_INCS := " + " ".join(aincs) + "\n")
        out.append(f"GEN_WAPP_{name}_FLAGS := {aflags}\n")
    out.append("GEN_CONFINED_APPS := " + " ".join(a[0] for a in confined_apps) + "\n")
    for name, asrcs, aincs, _ld, aflags in confined_apps:
        out.append(f"GEN_CAPP_{name}_SRCS := " + " ".join(asrcs) + "\n")
        out.append(f"GEN_CAPP_{name}_INCS := " + " ".join(aincs) + "\n")
        out.append(f"GEN_CAPP_{name}_FLAGS := {aflags}\n")
        out.append(f"GEN_CAPP_{name}_BITS := " + aflags[aflags.index("--code-bits"):].strip() + "\n")
    out.append("GEN_APPS := " + " ".join(a[0] for a in apps) + "\n")
    for name, asrcs, aincs, ald, aflags in apps:
        out.append(f"GEN_APP_{name}_SRCS := " + " ".join(asrcs) + "\n")
        out.append(f"GEN_APP_{name}_INCS := " + " ".join(aincs) + "\n")
        out.append(f"GEN_APP_{name}_LD := {ald}\n")
        out.append(f"GEN_APP_{name}_FLAGS := {aflags}\n")
        if name in lto:
            out.append(f"GEN_APP_{name}_LTO := 1\nGEN_APP_{name}_FAST := " + " ".join(lto[name]) + "\n")
    out += rules
    return "".join(out)


def emit_memory_report(cfg: Config) -> str:
    im = cfg.image
    out = ["MUNIX memory report (generated)\n", f"product {cfg.product['product']['name']}, "
           f"board {cfg.board['board']['name']}\n\n", "Image (loaded by the IDB loader):\n"]
    out.append(f"  stack     {im['stack_base']:#010x}-{im['stack_top']:#010x}  not loaded\n")
    out.append(f"  data+bss  {im['data_base']:#010x}-{im['data_limit']:#010x}  vector table first\n")
    out.append(f"  code      {im['code_base']:#010x}-{im['code_limit']:#010x}\n\n")
    out.append("Loader-owned (never loaded):\n")
    for lo in cfg.soc.get("loader_owned", []):
        out.append(f"  {lo['name']:<12} {lo['base']:#010x}-{lo['end']:#010x}\n")
    out.append("\nBuffers:\n")
    for b in sorted(cfg.buffers, key=lambda b: b.base):
        out.append(f"  {b.owner + ':' + b.name:<28} {b.region:<8} {b.base:#010x}-{b.base + b.size:#010x}"
                   f"  {'loaded' if b.load else 'NOLOAD'}\n")
    out.append("\nPins:\n")
    for p, (owner, role) in sorted(cfg.pins.items()):
        user = cfg.roles_used.get(role)
        out.append(f"  {pin_str(p):<9} {role:<18} {owner}{' -> ' + user if user else ''}\n")
    levels = [(prio, f"IRQ {line}", band, owner) for line, (owner, prio, band) in cfg.irqs.items()] + \
        [(prio, exc, band, owner) for exc, (owner, prio, band) in cfg.exceptions.items()]
    if levels:
        out.append("\nInterrupt priorities (the most urgent first; the kernel's critical sections hold back "
                   f"{BASEPRI:#04x} and up):\n")
        out += [f"  {prio:#04x} {what:<13} {band:<8} {owner}\n" for prio, what, band, owner in sorted(levels)]
    return "".join(out)


def emit_licences(cfg: Config) -> str:
    """Per-component licence and provenance report (D-003 § 8.4)."""
    out = ["Licence report (generated)\n",
           f"product {cfg.product['product']['name']}\n\n",
           f"  {'component':<24} {'origin':<12} {'layer':<14} {'licence':<22} provenance\n"]
    for c in cfg.components:
        m = c["component"]
        _, elected = licence_check(m["licence"], m.get("layer"), m.get("origin"))
        lic = m["licence"]
        if elected and " OR " in lic:
            lic += f" (elected: {' AND '.join(elected)})"
        if m.get("origin") == "third-party":
            prov = (f"{m.get('upstream')} @ {m.get('version')}, {m.get('decision')}, "
                    f"vendored in {m.get('vendor_dir')}, tests: {m.get('tests')}")
        else:
            prov = "own (the MUNIX contributors)"
        out.append(f"  {m['name']:<24} {m.get('origin', '?'):<12} {m.get('layer', '?'):<14} "
                   f"{lic:<22} {prov}\n")
    used = sorted({i for c in cfg.components
                   for ids in spdx_alternatives(c["component"]["licence"]) for i in ids})
    out.append("\nLicences in this image: " + ", ".join(used) + "\n")
    return "".join(out)


_NOTICE_FILES = ("NOTICE", "NOTICE.txt", "NOTICE.md")
_LICENCE_FILES = ("LICENSE", "LICENSE.txt", "LICENSE.md", "COPYING", "LICENCE", "LICENCE.txt")


def emit_notice(cfg: Config, root: str, project=None, theirs=()) -> str:
    """NOTICE text for one built image: the own components' notice, then
    every third-party component with its upstream NOTICE file verbatim.
    project: the folder of a firmware outside MUNIX; theirs: its own components. They come first, under its own notice."""
    own = [c["component"] for c in cfg.components if c["component"].get("origin") == "own"]
    made = [c["component"] for c in theirs if c["component"].get("origin") == "own"]
    own = [m for m in own if m not in made]
    third = [c["component"] for c in cfg.components if c["component"].get("origin") == "third-party"]
    name = cfg.product["product"]["name"]
    out = [f"{'' if project else 'MUNIX '}{name}: notices (GENERATED by tools/gen.py)\n",
           "=" * 72 + "\n\n"]
    if project:
        text = next((os.path.join(project, f) for f in _NOTICE_FILES if os.path.isfile(os.path.join(project, f))), None)
        if text:
            with open(text, encoding="utf-8", errors="replace") as f:
                out.append(f.read().rstrip("\n") + "\n")
        else:
            out.append(f"Copyright (c) the {name} contributors\n")
        if made:
            out.append(f"\nParts of {name}:\n")
            out += [f"  {m['name']} ({m.get('layer')}): " + " or ".join(" and ".join(LICENCE_NAMES.get(i, i) for i in alt)
                    for alt in spdx_alternatives(m["licence"])) + "\n" for m in made]
        out.append("\n" + "-" * 72 + "\n")
    if own:
        out.append(f"{OWN_COPYRIGHT}\n\n"
                   "This product includes software developed by the MUNIX contributors:\n")
        for m in own:
            ids = [i for alt in spdx_alternatives(m["licence"]) for i in alt]
            names = " / ".join(f"{LICENCE_NAMES.get(i, i)} (LICENSES/{i}.txt)" for i in ids)
            out.append(f"  {m['name']} ({m.get('layer')}): {names}\n")
        if any("GPL-2.0-only" in alt for m in own for alt in spdx_alternatives(m["licence"])):
            out.append(f"\nThe GPL-2.0-only parts are covered by the {MODULE_EXCEPTION_NAME}\n"
                       f"({MODULE_EXCEPTION_FILE}): separately built applications and codec\n"
                       "modules that use only the documented module interface may carry any licence.\n")
        out.append("\n")
    for m in third:
        vdir = os.path.join(root, m["vendor_dir"])
        out.append("-" * 72 + "\n")
        out.append(f"{m['name']} {m.get('version')}\n  upstream: {m.get('upstream')}\n"
                   f"  licence:  {m['licence']}"
                   + "".join(f" ({LICENCE_NAMES[i]})" for i in [m["licence"]] if m.get("layer") == "data" and i in LICENCE_NAMES)
                   + f"\n  decision: {m.get('decision')}\n")
        lic_file = next((f for f in _LICENCE_FILES if os.path.isfile(os.path.join(vdir, f))), None)
        if lic_file:
            out.append(f"  licence text: {m['vendor_dir']}/{lic_file}\n")
        patches = vendor_patches(vdir) if os.path.isdir(vdir) else []
        if patches:
            out.append(f"  modified by the MUNIX contributors: {len(patches)} patch(es) in "
                       f"{m['vendor_dir']}/patches/\n")
        for nf in _NOTICE_FILES:
            path = os.path.join(vdir, nf)
            if os.path.isfile(path):
                with open(path, encoding="utf-8", errors="replace") as f:
                    out.append(f"\n  {m['vendor_dir']}/{nf}:\n")
                    out += [f"    {ln}\n" for ln in f.read().splitlines()]
                break
        out.append("\n")
    return "".join(out)


# --------------------------------------------------------------------------
# file loading

def load_toml(path):
    with open(path, "rb") as f:
        return tomllib.load(f)


def load_debt(root):
    """the known exceptions to the hardware rule (tools/hardware.py)"""
    path = os.path.join(root, "tools", "interface_debt.toml")
    return load_toml(path) if os.path.exists(path) else {}


def expand_app(c, d, root, project=None):
    """An app names whole parts, by folder as image.toml does: [app] parts = ["ui/core", ...]. It gets the files the part has for
    apps ([in_app] in its component.toml, or all of them), and the SDK's start and memory functions without asking."""
    meta, app = c.get("component", {}), c.get("app")
    if meta.get("layer") != "app" or not isinstance(app, dict):
        return c
    rel = lambda base, xs: [os.path.relpath(os.path.join(base, x), d) for x in xs]  # noqa: E731
    srcs, incs, named = list(meta.get("sources", [])), list(meta.get("include", [])), []
    fast = list(meta.get("fast", []))
    for name in app.get("parts", []):
        pd = locate(name, root, project)
        part = load_toml(os.path.join(pd, "component.toml"))
        pm = part["component"]
        if "GPL-2.0-only" in str(pm.get("licence")) and "GPL-2.0-only" not in str(meta.get("licence")):
            raise GenError([f"{meta.get('name')}: {name} is {pm.get('licence')}: an app that holds it can't be {meta.get('licence')}"])
        if pm.get("origin") == "third-party" and vendor_patches(os.path.join(root, pm["vendor_dir"])):
            raise GenError([f"{meta.get('name')}: {name}: a patched vendored tree inside an app is not supported yet"])
        named.append((part, pd))
        own = part.get("in_app", pm)
        srcs += rel(pd, own.get("sources", []))
        incs += rel(pd, own.get("include", []))
        if wrong := check_fast(pm, pm.get("name", name)):
            raise GenError(wrong)
        fast += rel(pd, [x for x in pm.get("fast", []) if x in own.get("sources", [])])
    sdk = os.path.join(root, "sdk", "src")
    if not any(_under(os.path.join(d, x), sdk) for x in srcs):
        srcs += rel(sdk, ["libc.c"] if app.get("vm") == "wasm" else ["crt0.c", "libc.c"])
    meta = dict(meta, sources=srcs, include=incs, fast=fast)
    if not app.get("vm") and not app.get("confined"):
        meta.setdefault("ldscript", rel(root, ["sdk/app.ld"])[0])
    return dict(c, component=meta, app={k: v for k, v in app.items() if k != "parts"}, app_parts=named)


def with_app_parts(components, comp_dirs):
    """The image's components and those that only its apps name: their licences, origins and notices count as well."""
    comps, dirs = list(components), list(comp_dirs)
    have = {os.path.normpath(d) for d in dirs}
    for c in components:
        for part, d in c.get("app_parts", []):
            if os.path.normpath(d) not in have:
                have.add(os.path.normpath(d))
                comps.append(part)
                dirs.append(d)
    return comps, dirs


def of_project(components, dirs, root, project=None):
    """The components that lie in the firmware's own folder and not in MUNIX: their author and licence are the firmware's matter."""
    return [c for c, d in zip(components, dirs) if project and _under(d, project) and not _under(d, root)]


def load_image(path, root, project=None):
    """An image.toml as one complete description. With [product] variant_of = "<another image.toml>" it is that one and what this
    one says: components and [[resource]] are added, anything else is added or replaces the other's."""
    own = load_toml(path)
    p = own.get("product", {})
    rel = p.get("variant_of")
    if rel is None:
        return own
    base = load_toml(locate(rel, root, project))
    q = base.get("product", {})
    errors = []
    if "variant_of" in q:
        errors.append(f"{rel} is a variant itself: name the image that it is made from")
    for key in ("name", "image"):
        if p.get(key) is None or p.get(key) == q.get(key):
            errors.append(f"[product] {key}: a variant needs its own, {q.get(key)!r} is the other image's")
    twice = [c for c in p.get("components", []) if c in q.get("components", [])]
    names = {r.get("name") for r in base.get("resource", [])}
    twice += [r.get("name") for r in own.get("resource", []) if r.get("name") in names]
    if twice:
        errors.append(f"{rel} has these already: {', '.join(map(str, twice))}")
    if errors:
        raise GenError([f"{path}: {e}" for e in errors])
    out = dict(base)
    for key, v in own.items():
        if key == "product":
            out[key] = {**q, **{k: x for k, x in p.items() if k != "variant_of"}, "components": q.get("components", []) + p.get("components", [])}
        elif isinstance(v, list):
            out[key] = base.get(key, []) + v
        elif isinstance(v, dict):
            out[key] = {**base.get(key, {}), **v}
        else:
            out[key] = v
    return out


def variant_adds(path):
    """(the image.toml that this one is a variant of, the components it adds); None when it is no variant"""
    p = load_toml(path).get("product", {})
    return (p["variant_of"], p.get("components", [])) if "variant_of" in p else None


def load_product(path, root, project=None):
    product = load_image(path, root, project)
    p = product.get("product", {})
    home = root if project is None else project
    if p.get("test") and not _under(os.path.abspath(path), os.path.join(os.path.abspath(home), "tests")):
        raise GenError([f"{path}: [product] test = true is only for images in tests/"])
    if _under(os.path.abspath(path), os.path.join(os.path.abspath(home), "tests")):
        p["kind"] = "test"
    board_path = locate(p["board"], root, project)
    board = load_toml(board_path)
    soc_name = board["board"]["soc"]
    soc = load_toml(os.path.join(root, "soc", soc_name, "soc.toml"))
    comp_dirs = [locate(d, root, project) for d in p.get("components", [])]
    components = [expand_app(load_toml(os.path.join(d, "component.toml")), d, root, project) for d in comp_dirs]
    return soc, board, components, product, comp_dirs


def write_if_changed(path, text):
    try:
        with open(path) as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    with open(path, "w") as f:
        f.write(text)


def main(argv=None):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import hardware                              # (not at the top: the builder loads this file alone)
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("product", nargs="?", help="product manifest (TOML)")
    ap.add_argument("--out", help="output directory")
    ap.add_argument("--notice", help="NOTICE output (default: <out>/NOTICE.generated)")
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap.add_argument("--project", help="the folder of a firmware that lies outside MUNIX (docs/new-firmware.md)")
    ap.add_argument("--hash-vendor", metavar="DIR", help="print the tree hash of a vendored tree")
    ap.add_argument("--apply-vendor", nargs=2, metavar=("DIR", "DEST"),
                    help="copy a vendored tree to DEST and apply its patches/")
    args = ap.parse_args(argv)
    try:
        if args.hash_vendor:
            print(vendor_hash(args.hash_vendor))
            return 0
        if args.apply_vendor:
            apply_vendor(*args.apply_vendor)
            return 0
        if not args.product or not args.out:
            ap.error("a product manifest and --out are required")
        soc, board, comps, product, dirs = load_product(args.product, args.root, args.project)
        cfg = resolve(soc, board, comps, product)
        errors = check_own_lines(product, comps)
        every, every_dir = with_app_parts(comps, dirs)
        errors += [e for c in every[len(comps):] for e in check_manifest_provenance(c["component"])]
        errors += check_provenance(every, every_dir, args.root, load_registry(args.root))
        with open(os.path.join(args.root, "NOTICE"), encoding="utf-8") as f:
            theirs = of_project(every, every_dir, args.root, args.project)
            errors += notice_missing(f.read(), [c for c in every if c not in theirs])
        found, devices = hardware.check(soc, board, comps, dirs, product, load_debt(args.root))
        errors += found
        if errors:
            raise GenError(errors)
    except GenError as e:
        for line in e.errors:
            print(f"gen: error: {line}", file=sys.stderr)
        return 1
    except (OSError, KeyError, tomllib.TOMLDecodeError) as e:
        print(f"gen: error: {e}", file=sys.stderr)
        return 1
    os.makedirs(args.out, exist_ok=True)
    whole = replace(cfg, components=every)
    sections = os.path.relpath(os.path.join(args.root, "soc", soc["soc"]["name"], "ld",
                                            os.path.basename(product["product"].get("sections", "sections.ld"))),
                               args.root)
    vendor_out = os.path.join(os.path.dirname(os.path.abspath(args.out)), "vendor")
    write_if_changed(os.path.join(args.out, "config.h"), emit_config_h(cfg))
    write_if_changed(os.path.join(args.out, "image.ld"), emit_linker(cfg, sections))
    write_if_changed(os.path.join(args.out, "sources.mk"),
                     emit_sources_mk(cfg, dirs, args.root, vendor_out, args.out, args.project))
    write_if_changed(os.path.join(args.out, "ui.toml"), emit_ui(cfg))
    write_if_changed(os.path.join(args.out, "devices.txt"), devices)
    write_if_changed(os.path.join(args.out, "memory.txt"), emit_memory_report(cfg))
    write_if_changed(os.path.join(args.out, "licences.txt"), emit_licences(whole))
    write_if_changed(args.notice or os.path.join(args.out, "NOTICE.generated"),
                     emit_notice(whole, args.root, args.project, of_project(every, every_dir, args.root, args.project)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
