#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The MUNIX builder's command line (docs/builder.md). It shows what core.py answers and decides nothing itself.

    munix-builder.py firmwares                     what a choice can start from
    munix-builder.py parts  FIRMWARE               its parts, what each costs, which can be left out
    munix-builder.py show   FIRMWARE|CHOICE.toml   what each limit has left
    munix-builder.py choose FIRMWARE|CHOICE.toml   switch parts on and off and see the limits after each step
    munix-builder.py image  FIRMWARE|CHOICE.toml   build the image

    munix-builder.py pack   FIRMWARE ... --out FOLDER   compile once, so that choices can be joined without a compiler
                            --with FOLDER               also a firmware that lies outside MUNIX (can be repeated)

A firmware in a folder of its own: start it there, or give --project FOLDER. FIRMWARE can be left out when there is only one.
show, choose and image take --without PART,PART and --name NAME; show and choose take --save CHOICE.toml.
"""
import argparse
import json
import os
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import core  # noqa: E402
import ready  # noqa: E402
import web  # noqa: E402


def size(n):
    return f"{n} B" if abs(n) < 1024 else f"{n / 1024:.1f} KB" if abs(n) < 1 << 20 else f"{n / (1 << 20):.1f} MB"


def bar(used, total, width=20):
    n = min(width, max(0, -(-used * width // total)))
    return "[" + "#" * n + "." * (width - n) + "]"


def print_limits(limits, before=None, out=print):
    old = {x.name: x.used for x in before or []}
    for x in limits:
        if x.used is None:
            out(f"  {x.name:<24} unknown{'  (' + x.note + ')' if x.note else ''}")
            continue
        left = f"{size(x.left)} left" if x.left >= 0 else f"{size(-x.left)} TOO MUCH"
        diff = x.used - old[x.name] if old.get(x.name) is not None else 0
        change = f"  {'+' if diff > 0 else '-'}{size(abs(diff))}" if diff else ""
        out(f"  {x.name:<24} {bar(x.used, x.total)} {size(x.used):>9} of {size(x.total):<9} {left:<16} {x.state}"
            f"{'  (' + x.note + ')' if x.note else ''}{change}")


def get_choice(b, a):
    c = core.load_choice(a.what) if a.what and a.what.endswith(".toml") and not a.what.endswith("image.toml") else \
        core.Choice(b.find_base(a.what))
    if a.without:
        c.without = list(dict.fromkeys(c.without + [x.strip() for x in a.without.split(",") if x.strip()]))
    if a.name:
        c.name = a.name
    return c


def need_base(b, base):
    name = b.build_name(b.find_base(base))
    if not b.is_built(name):
        print(f"Measuring {name}: building it once, this can take a minute ...", file=sys.stderr, flush=True)
        b.build_base(base)


def cmd_firmwares(b, a):
    for rel, p in b.bases().items():
        print(f"{p.get('name', '?'):<20} {p.get('version', ''):<14} {rel}")


def cmd_parts(b, a):
    base = b.find_base(a.what)
    need_base(b, base)
    parts = b.parts(b.gen.load_toml(b.path(base)))
    opt, files = b.optional(base), b.file_sizes(base)
    linked = b.linked(b.build_name(base), parts)
    print(f"{'part':<30} {'storage':>9} {'memory':>9}  can be left out")
    for p in sorted(parts, key=lambda p: (opt[p.name] is not None, p.name)):
        code, data = linked.get(p.name, (0, 0))
        store = files.get(p.name, code)
        why = opt[p.name]
        ans = "comes with others" if p.follows else "yes" if why is None else \
            "no: " + why[0] + (f" (+{len(why) - 1} more)" if len(why) > 1 else "")
        print(f"{p.title:<30} {size(store) if store else '-':>9} {size(code + data) if code + data else '-':>9}  {ans}")
    code, data = b.together(b.build_name(base))
    if code:
        print(f"{'(parts compiled together)':<30} {size(code):>9} {size(code + data):>9}  no: this firmware always has them")
    print("\nstorage: in the firmware slot. memory: taken all the time, code included; '-' = none, or not known apart.\n"
          "'yes' means that the build's checks allow it, not that it was tried on a device.\n"
          "'comes with others': there because other parts require it; it goes with the last of them.")


def show(b, res, before=None):
    if res.removed:
        print("Left out: " + ", ".join(p.title for p in res.removed))
    lim = b.limits(res)
    print_limits(lim, before)
    for w in res.warnings:
        print("  Note: " + w)
    return lim


def cmd_show(b, a):
    c = get_choice(b, a)
    res = b.resolve(c)
    need_base(b, c.base)
    show(b, res, b.limits(b.resolve(core.Choice(c.base, c.name))))
    if a.save:
        core.save_choice(a.save, res.choice)
        print(f"Saved as {a.save}")


def cmd_choose(b, a):
    res = b.resolve(get_choice(b, a))
    need_base(b, res.choice.base)
    opt = b.optional(res.choice.base)
    follows = {p.name for p in res.parts + res.removed if p.follows}
    names = [n for n, why in opt.items() if why is None and n not in follows]
    names += [n for n in res.choice.without if n not in names]
    title = {p.name: p.title for p in res.parts + res.removed}
    before = None
    while True:
        print()
        for i, n in enumerate(names, 1):
            print(f"  {i:>2} [{' ' if n in res.choice.without else 'x'}] {title[n]}")
        print()
        before = show(b, res, before)
        try:
            ans = input("\nNumber = switch a part, b = build the image, q = quit: ").strip().lower()
        except EOFError:
            print()
            ans = "q"
        if ans in ("q", "b"):
            if a.save:
                core.save_choice(a.save, res.choice)
                print(f"Saved as {a.save}")
            if ans == "b":
                make_image(b, res, a.out)
            return
        if not ans.isdecimal() or not 1 <= int(ans) <= len(names):
            print("That is not one of the numbers.")
            continue
        n = names[int(ans) - 1]
        w = [x for x in res.choice.without if x != n] if n in res.choice.without else res.choice.without + [n]
        try:
            res = b.resolve(core.Choice(res.choice.base, res.choice.name, w))
        except core.Refused as e:
            print("\nNot possible:")
            for r in e.reasons:
                print("  " + r)


def make_image(b, res, out=None):
    print(f"Building {res.choice.name} ...", flush=True)
    img = b.build(res)
    print_limits(b.limits(res))
    if out:
        shutil.copyfile(img, out)
        img = out
    print(f"\nThe image: {img}\nThe builder only makes the file. Read the board's notes on installing before you use it.")


def cmd_image(b, a):
    make_image(b, b.resolve(get_choice(b, a)), a.out)


def cmd_pack(b, a):
    if not a.firmware + a.projects:
        raise core.Refused(["Name a firmware, or a folder with --with."])
    index = ready.pack(b, a.firmware, a.out, print, a.projects)
    if a.figures:
        w = core.Builder(os.path.join(a.out, ready.MUNIX))
        with open(a.figures, "w", encoding="utf-8") as f:
            json.dump([web.figures(w, x) for x in index["firmwares"]], f, separators=(",", ":"), ensure_ascii=False)
        for x in index["firmwares"]:
            shutil.rmtree(w.at(x)[0].path("build"), ignore_errors=True)
    print(f"Ready-made parts: {a.out}")


def main(argv=None):
    ap = argparse.ArgumentParser(description="Choose the parts of a firmware built on the MUNIX kernel and build its image.",
                                 epilog=__doc__.partition("\n\n")[2], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", default=os.path.dirname(HERE), help=argparse.SUPPRESS)
    ap.add_argument("--project", metavar="FOLDER", help="the folder of a firmware outside MUNIX (default: this one, if it has an image.toml)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("firmwares").set_defaults(fn=cmd_firmwares)
    p = sub.add_parser("pack", help="compile firmwares once, so that choices can be joined without a compiler")
    p.add_argument("firmware", nargs="*")
    p.add_argument("--with", dest="projects", action="append", default=[], metavar="FOLDER", help="also a firmware outside MUNIX (can be repeated)")
    p.add_argument("--out", required=True, metavar="FOLDER")
    p.add_argument("--figures", metavar="FILE.json", help="also work out every combination's figures, for a page")
    p.set_defaults(fn=cmd_pack)
    for n, fn in (("parts", cmd_parts), ("show", cmd_show), ("choose", cmd_choose), ("image", cmd_image)):
        p = sub.add_parser(n)
        p.add_argument("what", nargs="?", metavar="FIRMWARE|CHOICE.toml" if n != "parts" else "FIRMWARE")
        p.set_defaults(fn=fn)
        if n != "parts":
            p.add_argument("--without", metavar="PART,PART")
            p.add_argument("--name")
        if n in ("show", "choose"):
            p.add_argument("--save", metavar="CHOICE.toml")
        if n in ("choose", "image"):
            p.add_argument("--out", metavar="FILE", help="copy the image there")
    a = ap.parse_args(argv)
    try:
        here, munix = os.path.realpath("."), os.path.realpath(a.root)
        if a.project is None and os.path.isfile("image.toml") and os.path.commonpath([here, munix]) != munix:
            a.project = "."
        elif a.project and not os.path.isdir(a.project):
            raise core.Refused([f"{a.project} is not a folder."])
        a.fn(core.Builder(a.root, a.project), a)
        return 0
    except core.Refused as e:
        print("This can't be built:", file=sys.stderr)
        for r in e.reasons:
            print("  " + r, file=sys.stderr)
    except (OSError, core.tomllib.TOMLDecodeError) as e:
        print(f"munix-builder: {e}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
