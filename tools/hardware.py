#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Every hardware block and every chip of a build's board has a driver in the build, or a written reason why not.

soc.toml lists the blocks of the SoC ([[block]]), board.toml the other chips and parts on the board ([[device]]): each
is a part of its own, with what it is connected to, and either `driver` (a component, which names it back in
`drives`) or `none` (the reason), `kind` and, where something must hold it still, `safe` and `held_by`.
tools/interface_debt.toml holds the known exceptions; an exception that is no longer true is an error, so the list
only gets shorter. gen.py runs check(); after linking, `hardware.py --elf X.elf --devices devices.txt` compares the
interrupt handlers that are really in the image with the claims.
"""
import argparse
import os
import re
import subprocess
import sys

KINDS = ("unused", "todo", "blocked", "unknown", "no-software")
SAFE = ("held", "untouched")                 # held: `held_by` keeps it still; untouched: it stays as it comes out of reset
DRIVER_LAYERS = ("soc-driver", "device-driver", "board", "coreb-exec")
ABOVE = ("service", "app-runtime", "product", "app")          # these use interfaces, not the hardware's headers
HW_INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"](rknanod/[^>"]+|munix/rk_[^>"]+|armv7m\.h)[>"]', re.M)
FIELDS = {"block": {"id", "base", "irq", "dma", "always", "master", "driver", "none", "kind", "safe", "held_by"},
          "device": {"id", "part", "on", "addr7", "roles", "blocked_pins", "power", "driver", "none", "kind", "safe", "held_by"}}


def _list(v):
    return v if isinstance(v, list) else [] if v is None else [v]


def product_kind(product):
    p = product.get("product", {})
    return "test" if p.get("test") else p.get("kind", "firmware")


def check_description(soc, board):
    """The two lists by themselves: complete, and nothing in them twice."""
    errors = []
    blocks, devices = soc.get("block", []), board.get("device", [])
    seen, used = {}, {}
    for what, entries in (("block", blocks), ("device", devices)):
        for e in entries:
            who = f"{what} {e.get('id', '?')!r}"
            for k in sorted(set(e) - FIELDS[what]):
                errors.append(f"hardware: {who}: unknown key {k!r}")
            if not e.get("id"):
                errors.append(f"hardware: a {what} without an id")
            elif e["id"] in seen:
                errors.append(f"hardware: {who} is listed twice")
            seen[e.get("id")] = e
            if ("driver" in e) == ("none" in e):
                errors.append(f"hardware: {who} needs either a driver or none = \"the reason\"")
            if "none" in e:
                if not isinstance(e["none"], str) or not e["none"].strip():
                    errors.append(f"hardware: {who}: none must give the reason")
                if e.get("kind") not in KINDS:
                    errors.append(f"hardware: {who}: kind must be one of {', '.join(KINDS)}")
                if (e.get("master") or e.get("power")) and e.get("safe") not in SAFE:
                    errors.append(f"hardware: {who} can act by itself: safe must be one of {', '.join(SAFE)}")
                if (e.get("safe") == "held") != ("held_by" in e):
                    errors.append(f"hardware: {who}: held_by goes with safe = \"held\"")
            if what == "block":
                for kind, vals in (("base", _list(e.get("base"))), ("interrupt", _list(e.get("irq"))),
                                   ("DMA request", _list(e.get("dma")))):
                    for v in vals:
                        if (kind, v) in used:
                            errors.append(f"hardware: {who}: {kind} {v} belongs to {used[(kind, v)]!r} already")
                        used[(kind, v)] = e.get("id")
                for v in _list(e.get("irq")):
                    if not 0 <= v < int(soc.get("soc", {}).get("irq_lines", 0)):
                        errors.append(f"hardware: {who}: no interrupt {v} on this SoC")
    ids = {b.get("id") for b in blocks}
    owner, addr = {}, {}
    for d in devices:
        who = d.get("id", "?")
        if not d.get("part"):
            errors.append(f"hardware: device {who!r} needs a part: its name, or what is known of it")
        for b in _list(d.get("on")):
            if b not in ids:
                errors.append(f"hardware: device {who!r} is on {b!r}, which is no block of this SoC")
            elif "addr7" in d and b.startswith("i2c"):
                if (b, d["addr7"]) in addr:
                    errors.append(f"hardware: {who!r} and {addr[(b, d['addr7'])]!r} have the same address on {b}")
                addr[(b, d["addr7"])] = who
        for r in _list(d.get("roles")) + _list(d.get("blocked_pins")):
            if r in owner:
                errors.append(f"hardware: {r} belongs to {owner[r]!r} and {who!r}")
            owner[r] = who
    known = [e["role"] for e in board.get("pin", []) + board.get("adc", [])] + \
        list(board.get("board", {}).get("never_touch", {}))
    errors += [f"hardware: {r} belongs to no device" for r in known if r not in owner]
    errors += [f"hardware: device {owner[r]!r} names {r}, which the board doesn't have" for r in owner if r not in known]
    return errors


def includes(directory):
    """The hardware headers a component's own files include (a directory with its own component.toml is another one)."""
    found = set()
    for top, dirs, files in os.walk(directory):
        dirs[:] = [d for d in dirs if not os.path.exists(os.path.join(top, d, "component.toml"))]
        for f in files:
            if f.endswith((".c", ".h", ".S")):
                with open(os.path.join(top, f), encoding="utf-8", errors="replace") as h:
                    found |= set(HW_INCLUDE.findall(h.read()))
    return found


def needed(soc, board):
    """{driver: [what it is for]}: the drivers every firmware for this board contains, but for those its
    image names in left_out."""
    blocks = {b["id"]: b for b in soc.get("block", [])}
    need = {}
    for b in blocks.values():
        if b.get("always") and "driver" in b:
            need.setdefault(b["driver"], []).append(b["id"])
    for d in board.get("device", []):
        if "driver" in d:
            need.setdefault(d["driver"], []).append(d["id"])
        for b in _list(d.get("on")):
            if "driver" in blocks[b]:
                need.setdefault(blocks[b]["driver"], []).append(f"{d['id']} (through {b})")
    return need


def check(soc, board, components, dirs, product, debt, headers=None):
    """-> (errors, the text of devices.txt). headers: {component: what includes() found}, where the sources aren't at hand
    (the builder's ready-made parts)"""
    if not soc.get("block"):
        return [], ""
    errors = check_description(soc, board)
    if errors:
        return errors, ""
    kind = product_kind(product)
    name = product.get("product", {}).get("name", "?")
    if kind not in ("firmware", "stage", "test"):
        errors.append(f"product: kind {kind!r}: firmware or stage")
    entries = soc["block"] + board.get("device", [])
    byid = {e["id"]: e for e in entries}
    comps = {c["component"]["name"]: c for c in components}
    layer_debt = {e["component"]: e for e in debt.get("layer", [])}
    reach_debt = {e["component"]: e for e in debt.get("reach", [])}
    absent_debt = {e["product"]: e for e in debt.get("absent", [])}
    for part, es in (("layer", debt.get("layer", [])), ("reach", debt.get("reach", [])), ("absent", debt.get("absent", []))):
        for e in es:
            if not str(e.get("reason", "")).strip():
                errors.append(f"interface_debt: {part} {e.get('component', e.get('product'))!r} needs a reason")

    # a driver and what it drives name each other
    for n, c in comps.items():
        meta = c["component"]
        drives = meta.get("drives", [])
        for i in drives:
            if i not in byid:
                errors.append(f"{n}: drives {i!r}, which neither the SoC nor the board has")
            elif byid[i].get("driver") != n:
                errors.append(f"{n}: drives {i!r}, whose driver is {byid[i].get('driver', 'none')!r}")
        if drives and meta.get("layer") not in DRIVER_LAYERS and n not in layer_debt:
            errors.append(f"{n}: a {meta.get('layer')} drives {', '.join(drives)}: that is a driver's work")
        if n in layer_debt and (not drives or meta.get("layer") in DRIVER_LAYERS):
            errors.append(f"interface_debt: layer {n!r} is no longer true: remove it")
    for e in entries:
        d = e.get("driver")
        if d in comps and e["id"] not in comps[d]["component"].get("drives", []):
            errors.append(f"hardware: {e['id']!r} names the driver {d}, which doesn't list it in drives")

    # what a firmware must contain
    need = needed(soc, board)
    for d in board.get("device", []):
        for b in _list(d.get("on")):
            if "driver" not in byid[b] and d.get("kind") not in ("blocked", "unknown"):
                errors.append(f"hardware: {d['id']!r} is on {b}, which has no driver")
    missing = {n for n in need if n not in comps}
    if kind == "firmware":
        # a choice made in the builder has its own name, but still the program of the firmware it started from
        base = next((n for n in comps if n in absent_debt and comps[n]["component"].get("layer") == "product"), name)
        allowed = set(absent_debt.get(base, {}).get("drivers", []))
        # left out on purpose, by who put this firmware together (the builder writes it); what holds a part still is
        # asked for below all the same
        chosen = set(product.get("product", {}).get("left_out", []))
        for n in sorted(chosen & set(comps)):
            errors.append(f"{name}: left_out {n!r} is in it: remove it")
        for n in sorted(missing - allowed - chosen):
            errors.append(f"{name}: no {n}, the driver of {', '.join(need[n])}: this board has it, so a firmware needs it")
        for n in sorted(allowed - missing):
            errors.append(f"interface_debt: absent {n!r} of {base} is no longer true: remove it")
        for e in entries:
            if e.get("held_by") and e["held_by"] not in comps:
                errors.append(f"{name}: no {e['held_by']}, which holds {e['id']!r} still")

    # interrupts: claimed by the driver of their block
    irq = {i: b for b in soc["block"] for i in _list(b.get("irq"))}
    claims = {}
    for n, c in comps.items():
        past = set()
        for line in (e["line"] for e in c.get("irq", [])):
            claims[line] = n
            if c["component"].get("layer") == "test":
                continue
            if line not in irq:
                errors.append(f"{n}: interrupt {line} belongs to no block")
            elif irq[line].get("driver") != n:
                past.add(line)
        known = set(reach_debt.get(n, {}).get("irq", []))
        for line in sorted(past - known):
            errors.append(f"{n}: interrupt {line} is {irq[line]['id']}'s: only its driver may take it")
        for line in sorted(known - past):
            errors.append(f"interface_debt: reach {n!r}: interrupt {line} is no longer true: remove it")

    # hardware headers above the drivers
    for c, d in zip(components, dirs):
        n = c["component"]["name"]
        if c["component"].get("layer") not in ABOVE:
            continue
        if headers is not None and n not in headers:
            errors.append(f"{n}: nothing tells which hardware headers it includes")
            continue
        got, known = includes(d) if headers is None else set(headers[n]), set(reach_debt.get(n, {}).get("headers", []))
        for h in sorted(got - known):
            errors.append(f"{n}: includes {h}: a {c['component']['layer']} uses a driver's interface, not the hardware")
        for h in sorted(known - got):
            errors.append(f"interface_debt: reach {n!r}: {h} is no longer true: remove it")

    out = [f"# {name} ({kind}): what this build has for each part of the hardware (tools/hardware.py)", ""]
    for title, es in (("SoC blocks", soc["block"]), ("Other parts on the board", board.get("device", []))):
        out.append(f"{title}:")
        for e in es:
            if "none" in e:
                state = f"NO DRIVER ({e['kind']}): {e['none']}"
                if e.get("held_by"):
                    state += f" [held by {e['held_by']}]"
            else:
                state = e["driver"] + ("" if e["driver"] in comps else "  NOT IN THIS BUILD")
            out.append(f"  {e['id']:<14} {e.get('part', ''):<38} {state}".rstrip())
        out.append("")
    out += ["Interrupts:"] + [f"  irq {i} {claims[i]}" for i in sorted(claims)] + [""]
    return errors, "\n".join(out)


def handlers(nm_text):
    """the interrupt lines with a real handler: the others are weak"""
    return {int(m) for m in re.findall(r"^[0-9a-f]+ T rk_irq(\d+)_handler$", nm_text, re.M)}


def check_elf(nm_text, devices):
    if " (firmware)" not in devices.split("\n", 1)[0]:
        return []
    claimed = {int(i) for i in re.findall(r"^  irq (\d+) ", devices, re.M)}
    real = handlers(nm_text)
    return [f"interrupt {i} has a handler in the image, but no component claims it ([[irq]] line = {i})"
            for i in sorted(real - claimed)] + \
           [f"interrupt {i} is claimed, but has no handler in the image" for i in sorted(claimed - real)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--elf", required=True)
    ap.add_argument("--devices", required=True)
    ap.add_argument("--nm", default="arm-none-eabi-nm")
    a = ap.parse_args()
    with open(a.devices, encoding="utf-8") as f:
        devices = f.read()
    errors = check_elf(subprocess.run([a.nm, a.elf], check=True, capture_output=True, text=True).stdout, devices)
    for e in errors:
        print(f"hardware: error: {e}", file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
