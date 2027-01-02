#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Tests that run on the PC, for MUNIX and for a firmware of its own (docs/new-firmware.md).

  python3 tools/host_test.py [--project DIR] [NAME ...]        all tests/host/*.toml, or those named

A test is a C program with a main() that returns 0 and a small file beside it, tests/host/<name>.toml:

  [test]
  sources = ["test_settings.c"]                        # from this file's folder
  parts = ["services/settings", "services/cfgstore"]   # by folder, as in image.toml: MUNIX's or the project's own
  kit = ["app"]                                        # what stands in for the device (tests/kit/<name>)
  tokens = "ui/theme/tokens.toml"                      # where a part makes files from it (ui/core: letters and themes)
  board = "boards/ap30/board.toml"                     # likewise
  args = ["{tmp}"]                                     # {tmp}: an empty folder

Several runs of the same test, each with what it has different from [test]:

  [[run]]
  name = "every part a theme may bring"
  tokens = "tests/host/tokens_parts.toml"

Of a part it takes the files of [on_pc] in its component.toml, or all its C files, and its include folders. Built with every
warning, AddressSanitizer and UndefinedBehaviorSanitizer where the compiler has them.
"""
from __future__ import annotations

import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CC = os.environ.get("HOSTCC") or shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
FLAGS = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g"]
SANE = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
KIT_FLAGS = {"app": ["-no-pie"]}                  # an app's messages have 32 bits: pointers to static data fit them only then
KEYS = {"sources", "parts", "kit", "tokens", "board", "args", "include", "defines", "timeout"}


class Failed(Exception):
    pass


def part_files(name, root, project):
    """(folder, manifest, C files, include folders) of a part, for the PC"""
    d = gen.locate(name, root, project)
    c = gen.load_toml(os.path.join(d, "component.toml"))
    pc = c.get("on_pc", c["component"])
    srcs = [os.path.join(d, x) for x in pc.get("sources", []) if x.endswith(".c")]
    return d, c, srcs, [os.path.join(d, x) for x in pc.get("include", c["component"].get("include", []))]


def runs(manifest):
    """[(name, what the run says)]: [test] alone, or once for each [[run]] with that on top of it"""
    m = gen.load_toml(manifest)
    for r in m.get("run", []):
        if not r.get("name"):
            raise Failed(f"{manifest}: a [[run]] has no name")
    return [(r["name"], {**m["test"], **{k: v for k, v in r.items() if k != "name"}}) for r in m.get("run", [])] or [("", m["test"])]


def command(manifest, tmp, root=ROOT, project=None, t=None):
    """Makes what the parts generate; returns the compiler's files and options, and the test's own arguments."""
    t = t or runs(manifest)[0][1]
    wrong = sorted(set(t) - KEYS)
    if wrong or not t.get("sources"):
        raise Failed(f"{manifest}: " + (f"unknown {', '.join(wrong)}" if wrong else "no sources"))
    here = os.path.dirname(os.path.abspath(manifest))
    srcs, incs = [os.path.join(here, x) for x in t["sources"]], [os.path.join(here, x) for x in t.get("include", [])]
    board = gen.locate(t.get("board", "boards/ap30/board.toml"), root, project)
    tokens = gen.locate(t.get("tokens", "ui/theme/tokens.toml"), root, project)
    for k in t.get("kit", []):
        incs.append(os.path.join(root, "tests", "kit", k))
        if not os.path.isdir(incs[-1]):
            raise Failed(f"{manifest}: no kit {k!r} in tests/kit")
        srcs += sorted(glob.glob(os.path.join(incs[-1], "*.c")))
    for name in t.get("parts", []):
        d, c, s, i = part_files(name, root, project)
        srcs += s
        incs += i
        for g in c.get("generated", []):
            if not g.get("compile") and not g.get("include"):
                continue
            out = os.path.join(tmp, c["component"]["name"])
            words = g["command"].format(out=out, board=board, tokens=tokens, stored="", ui="").split()
            words = [gen.locate(w, root, project) if os.path.exists(os.path.join(root, w)) or
                     project and os.path.exists(os.path.join(project, w)) else w for w in words]
            for f in g["files"]:
                os.makedirs(os.path.dirname(os.path.join(out, f)), exist_ok=True)
            r = subprocess.run([sys.executable, "-I", *words], cwd=project or root, capture_output=True, text=True)
            if r.returncode:
                raise Failed(f"{manifest}: {words[0]}:\n{r.stderr}")
            srcs += [os.path.join(out, f) for f in g.get("compile", [])]
            incs += [os.path.join(out, f) for f in g.get("include", [])]
    incs += [os.path.join(root, "sdk", "include")]
    return srcs, [f for k in t.get("kit", []) for f in KIT_FLAGS.get(k, [])] + [f"-D{x}" for x in t.get("defines", [])] + [f"-I{x}" for x in dict.fromkeys(incs)], \
        [a.replace("{tmp}", tmp) for a in t.get("args", [])], t.get("timeout", 300)


def run(manifest, root=ROOT, project=None):
    """Builds and runs one test, all its runs; returns what the last one printed, or raises Failed with the reason."""
    said = ""
    for name, t in runs(manifest):
        try:
            said = run_one(manifest, t, root, project)
        except Failed as e:
            raise Failed(f"run {name!r}: {e}" if name else str(e)) from None
    return said


def run_one(manifest, t, root=ROOT, project=None):
    with tempfile.TemporaryDirectory() as tmp:
        srcs, opts, args, limit = command(manifest, tmp, root, project, t)
        exe = os.path.join(tmp, "test")
        build = lambda more: subprocess.run([CC, *FLAGS, *more, *opts, *srcs, "-lm", "-o", exe],  # noqa: E731
                                            capture_output=True, text=True)
        if build(SANE).returncode:                               # (a compiler without them)
            r = build([])
            if r.returncode:
                raise Failed(r.stderr)
        try:
            r = subprocess.run([exe, *args], cwd=tmp, capture_output=True, text=True, timeout=limit)
        except subprocess.TimeoutExpired:
            raise Failed(f"not done after {limit} s") from None
        if r.returncode:
            raise Failed(f"ended with {r.returncode}\n{r.stdout[-4000:]}{r.stderr[-4000:]}")
        return (r.stdout + r.stderr).strip()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--project", help="the folder of a firmware outside MUNIX")
    ap.add_argument("name", nargs="*")
    a = ap.parse_args(argv)
    base = os.path.join(a.project or ROOT, "tests", "host")
    files = [os.path.join(base, n + ".toml") for n in a.name] or sorted(
        f for f in glob.glob(os.path.join(base, "*.toml")) if "test" in gen.load_toml(f))
    if not CC:
        print("host_test: no C compiler (cc, gcc, clang or HOSTCC)", file=sys.stderr)
        return 1
    bad = 0
    for f in files:
        name = os.path.splitext(os.path.basename(f))[0]
        try:
            said = run(f, ROOT, a.project)
            print(f"ok      {name}" + (f": {said.splitlines()[-1]}" if said else ""), flush=True)
        except (Failed, gen.GenError, OSError, KeyError) as e:
            bad += 1
            print(f"FAILED  {name}: {e}", flush=True)
    print(f"{len(files)} test{'s' * (len(files) != 1)}, {bad} failed")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
