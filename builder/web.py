# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""What the builder's browser page asks for, answered by core.py on a folder of ready-made parts (ready.py).

figures(b, base)               everything the page shows, worked out beforehand: a page reacts at once
image(b, base, without)        the finished file, made on the user's own computer
"""
from __future__ import annotations

import hashlib
import itertools
import os

import core

MOST = 13                                        # parts linked in that can be chosen; many need each other (11: 672 of 2048 possible)


def _goes(b, base, without):
    try:
        b.resolve(core.Choice(base, "figures", without), full=False)
    except core.Refused:
        return False
    return True


def choosable(b, base, names, can):
    """`can`, the parts that can be left out alone, and those that can be left out together with every part that needs
    them; and for each part the ones it needs among these"""
    can, needs = set(can), {}
    while True:
        found = False
        for q in (n for n in names if n not in can):
            users = [n for n in names if n in can]
            if not _goes(b, base, [q, *users]):
                continue
            for w in users:                     # (all others stay out but what w is known to need: only q can be missing)
                if not _goes(b, base, [q, *(n for n in users if n != w and n not in needs.get(w, []))]):
                    needs.setdefault(w, []).append(q)
            can.add(q)
            found = True
            break
        if not found:
            return can, needs


def figures(b, base):
    b, base = b.at(base)
    base = b.find_base(base)
    res = b.resolve(core.Choice(base, "figures"))
    b.build_base(base)
    v = b._vars(res, b.build_name(base))
    files = b.file_sizes(base)
    stored = {n for n, _, _ in b._store(v, "x")}
    parts = [p for p in res.parts if not p.follows]
    alone = b.optional(base)
    names = [p.name for p in parts if p.layer not in ("app", "codec-module") and not b.is_main(p, res.product, base)]
    can, needs = choosable(b, base, names, {p.name for p in parts if alone[p.name] is None})
    linked = [n for n in names if n in can]
    if len(linked) > MOST:
        raise core.Refused([f"{len(linked)} parts to choose from: too many to work out every combination"])
    rows = {}
    for n in range(len(linked) + 1):
        for w in itertools.combinations(linked, n):
            try:
                r = b.resolve(core.Choice(base, "figures", list(w)), full=False)
            except core.Refused:
                continue
            key = ",".join(x for x in linked if x not in w)
            try:
                b.build(r, advise=False, image=False)
                got = {x.name: x.used for x in b.limits(r)}
                rows[key] = [got["program code"], got["permanent memory"], got["storage in the slot"]] \
                    + [u for k, u in got.items() if k.startswith("memory for ")]
            except core.TooLarge as e:           # (no storage figure: there is no file)
                rows[key] = [t + e.over.get(k, 0) for k, t in zip(("program code", "permanent memory"), _totals(r))]
                if len(e.over) < 2:              # the limit that is kept: its figure is in the map of the parts joined
                    rows[key] = [u if k in e.over else _used(b, "figures", i, r) for i, (k, u) in
                                 enumerate(zip(("program code", "permanent memory"), rows[key]))]
    out = {"base": b.key(base), "name": res.product["product"]["name"], "image": res.product["product"].get("image", "IMAGE.IMG"),
           "totals": {x.name: x.total for x in b.limits(res) if x.total}, "rows": rows,
           "off": sorted(n for n in b.added(base, res.parts)[1] if n in can), "parts": [], "always": [], "with": [[p.title, p.name] for p in res.parts if p.follows]}
    for p in parts:
        if p.name in linked or p.name in can and p.name in files:
            d = {"id": p.name, "title": p.title, "text": p.text, "licence": p.meta["licence"]}
            if p.name not in linked:             # a file of its own
                d["size"] = files[p.name]
                if "module" in p.manifest:       # (an app's file takes memory only while it runs, in the apps' own part)
                    with open(b.path("build", out["name"], "modules", p.manifest["module"]["name"] + ".mmod"), "rb") as f:
                        c, data, bss = core.struct.unpack_from("<3I", f.read(), 32)
                    d["open"] = [c, data + bss]
            else:
                d["needs"] = needs.get(p.name, [])
            out["parts"].append(d)
        else:
            out["always"].append([p.title, p.text, p.name])
    assert len(stored) >= len(files)
    return out


def _totals(r):
    im = r.cfg.image
    return im["code_limit"] - im["code_base"], im["data_limit"] - im["data_base"]


def _used(b, name, which, r):
    """bytes of one region from the map of a choice that is too large"""
    lo, hi = (("code_base", "code_limit"), ("data_base", "data_limit"))[which]
    lo, hi = r.cfg.image[lo], r.cfg.image[hi]
    with open(b.path("build", name, name + ".map"), encoding="utf-8") as f:
        ends = [int(a, 16) + int(z, 16) for a, z in core.re.findall(r"(0x[0-9a-f]+)\s+(0x[0-9a-f]+) \S+\.o$", f.read(), core.re.M)
                if lo <= int(a, 16) < hi]
    return -(-max(ends) // 4) * 4 - lo


def image(b, base, without):
    """-> what the page needs to hand the file over: its path, name, hash and the figures read from it"""
    b, base = b.at(base)
    r = b.resolve(core.Choice(base, "", list(without)))
    path = b.build(r)
    with open(path, "rb") as f:
        data = f.read()
    got = {x.name: x.used for x in b.limits(r, path)}
    return {"path": path, "name": os.path.basename(path), "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
            "program code": got["program code"], "permanent memory": got["permanent memory"], "notice": b.notice(r.cfg, r.dirs)}
