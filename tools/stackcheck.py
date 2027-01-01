#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""How deep a system call goes on the stack of the app that makes it, read from the finished machine code.

A system call runs on the app's own stack (specs architecture.md § 5.3). The kernel refuses one that finds less than
K_CALL_WORDS there, so nothing a call does may need more. This follows every path from k_syscall through the disassembly
(objdump -d), adds what comes around it, and fails the build when the sum is over the limit, when a path calls through a
register (its target isn't known), or when it can't tell.

Around it, in words: port_sys_tramp 4 pushed + up to 3 to align and for the 5th argument; an interrupt's frame 8 + 1 to
align; the context switch 8 (r4-r11). The SVC's own frame (8) is gone again by then.

With --app FILE.mapp instead, for an app's own code: no single function may take the app's whole stack (less what calls
need) at once. The canary at the stack's end is looked at now and then; a frame that large would step over it.

Usage: stackcheck.py --lst APP.lst --app APP.mapp --words K_CALL_WORDS
       stackcheck.py --lst FILE.lst --words K_CALL_WORDS --canary K_CANARY_WORDS [--root k_syscall]
                     [--through FUNCTION=TARGET,...] [-v]
Exit status 0 = fits (or no such function: an image without user tasks), 1 = it doesn't, 2 = unreadable.
"""
from __future__ import annotations

import argparse
import re
import struct
import sys

TRAMP, IRQ, SWITCH, SVC_FRAME = 7, 9, 8, 8
_FUNC = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
_INSN = re.compile(r"^\s*([0-9a-f]+):\t(?:[0-9a-f]{4,8}(?: [0-9a-f]{4})?\s*\t)?(\S+)(?:\t([^@;]*))?")
_TARGET = re.compile(r"([0-9a-f]+) <([^>+]+)(\+0x[0-9a-f]+)?>\s*$")
COND = "(?:eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)"


class Unclear(Exception):
    pass


def parse(text):
    """{address: (name, [(address, mnemonic, operands)])}: two files may each have a function of one name"""
    funcs, cur = {}, None
    for line in text.splitlines():
        m = _FUNC.match(line)
        if m:
            cur = funcs.setdefault(int(m.group(1), 16), (m.group(2), []))[1]
            continue
        m = _INSN.match(line)
        if m and cur is not None:
            cur.append((int(m.group(1), 16), m.group(2), (m.group(3) or "").strip()))
    return funcs


def regs(ops):
    n = 0
    for part in ops[ops.index("{") + 1:ops.index("}")].split(","):
        a, _, b = part.strip().partition("-")
        n += int(b[1:]) - int(a[1:]) + 1 if b else 1
    return n


def imm(ops):
    m = re.search(r"#(-?\d+)", ops)
    if not m:
        raise Unclear(f"sp changed by a register: {ops}")
    return int(m.group(1))


def step(op, ops):
    """bytes the stack grows by"""
    base = re.sub(r"\.[wn]$", "", op)
    if base.startswith("push"):
        return 4 * regs(ops)
    if base.startswith("pop"):
        return -4 * regs(ops)
    if base.startswith(("stmdb", "ldmia", "ldm")) and ops.startswith("sp!"):
        return 4 * regs(ops) * (1 if base.startswith("stm") else -1)
    if re.search(r"\[sp, #-?\d+\]!", ops):
        return -imm(ops[ops.index("["):])
    if re.search(r"\[sp\], #", ops):
        return -imm(ops[ops.index("]"):])
    if ops.startswith("sp,") and not base.startswith(("cmp", "cmn", "tst", "stm", "ldm")):
        if base.startswith("sub"):
            return imm(ops)
        if base.startswith("add"):
            return -imm(ops)
        raise Unclear(f"sp set: {op} {ops}")
    return 0


def walk(name, code):
    """(deepest own use, [(depth, address called)], [depth of a call through a register]) of one function, in bytes"""
    at = {a: i for i, (a, _, _) in enumerate(code)}
    seen, work, calls, blind, deepest = {}, [(0, 0)], [], [], 0
    while work:
        i, d = work.pop()
        while i < len(code) and seen.get(i, -1) < d:
            seen[i] = d
            addr, op, ops = code[i]
            base = re.sub(r"\.[wn]$", "", op)
            always = not re.search(COND + "$", base) or base in ("bls", "blcs", "teq")
            d2 = d + step(op, ops)
            if d2 < 0:
                raise Unclear(f"{name}: more taken off the stack than put there at {addr:x}")
            deepest = max(deepest, d2)
            t = _TARGET.search(ops)
            if base == "bl" and t:
                calls.append((d, int(t.group(1), 16)))
            elif base == "blx" or (base.startswith("bx") and ops != "lr") or (base.startswith("ldr") and ops.startswith("pc")
                                                                             and "[sp]" not in ops):
                blind.append(d)
                if base.startswith("bx"):
                    break
            elif base in ("tbb", "tbh"):             # a switch: every instruction of the function may come next
                work.extend((j, d) for j in range(len(code)) if j not in seen and not code[j][1].startswith("."))
                break
            elif t and (base == "b" or base.startswith("cb") or re.fullmatch("b" + COND, base)):
                if int(t.group(1), 16) in at:
                    work.append((at[int(t.group(1), 16)], d2))
                else:
                    calls.append((d2, int(t.group(1), 16)))
                if base == "b":
                    break
            leaves = (base.startswith("bx") and ops == "lr") or (base.startswith(("pop", "ldmia", "ldr")) and
                                                                 re.search(r"\bpc\b", ops.split("[")[0]))
            if leaves or base.startswith("udf"):
                if always:
                    break
                d2 = d                               # not taken: as before
            i, d = i + 1, d2
    return deepest, calls, blind


def facts(funcs):
    """{address: (name, deepest own use, [(depth, address called)], [depth of a call through a register], why it can't be
    told)}: all that need() asks. The builder keeps them instead of the machine code (builder/ready.py)."""
    out = {}
    for start, (name, code) in funcs.items():
        try:
            out[start] = (name, *walk(name, code), "")
        except Unclear as e:                     # (only an error when a call gets there)
            out[start] = (name, 0, [], [], str(e))
    return out


def need(known, start, done, path, through):
    """(bytes, the path that needs them) of the function at an address; known: facts()"""
    if start not in known:
        raise Unclear(f"no function begins at {start:x}: " + " > ".join(path))
    name, deepest, calls, blind, why = known[start]
    if name in path:
        raise Unclear("a function that calls itself: " + " > ".join(path + [name]))
    if start not in done:
        if why:
            raise Unclear(why)
        if blind and name in through:            # (one that isn't in this image can't be meant)
            calls = calls + [(d, f) for d in blind for f, k in known.items() if k[0] in through[name]]
        elif blind:
            raise Unclear("a call through a register: " + " > ".join(path + [name]))
        best = (deepest, [name])
        for d, callee in calls:
            b, p = need(known, callee, done, path + [name], through)
            if d + b > best[0]:
                best = (d + b, [name] + p)
        done[start] = best
    return done[start]


def system_call(known, a):
    """(whether every system call fits, what to say about it); known: facts(), a: the options (parser())"""
    root = [f for f, k in known.items() if k[0] == a.root]
    if not root:
        return True, ""
    try:
        own, path = need(known, root[0], {}, [], {x.split('=')[0]: x.split('=')[1].split(',') for x in a.through})
    except Unclear as e:
        return False, f"stackcheck: {e}"
    total = TRAMP + (own + 3) // 4 + IRQ + SWITCH - SVC_FRAME
    room = a.words - a.canary
    text = f"stackcheck: a system call needs {total} of {room} words: " + " > ".join(path) + f" ({own} bytes)"
    return total <= room, text if total <= room else text + ": too deep"


def parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--lst", required=True)
    ap.add_argument("--words", type=int, required=True)
    ap.add_argument("--canary", type=int)
    ap.add_argument("--app")
    ap.add_argument("--root", default="k_syscall")
    ap.add_argument("--through", action="append", default=[], metavar="FUNCTION=TARGET[,TARGET]",
                    help="what a function calls through its pointer")
    ap.add_argument("-v", action="store_true")
    return ap


def main():
    ap = parser()
    a = ap.parse_args()
    with open(a.lst, encoding="utf-8", errors="replace") as f:
        funcs = parse(f.read())
    if not funcs:
        print("stackcheck: no code in " + a.lst, file=sys.stderr)
        return 2
    if a.app:
        with open(a.app, "rb") as f:
            stack = struct.unpack_from("<4I", f.read(64), 24)[3]          # code, data, bss, stack (sdk/tools/mkapp.py)
        room = stack - 4 * a.words
        try:
            most, name = max((walk(n, code)[0], n) for n, code in funcs.values())
        except Unclear as e:
            print(f"stackcheck: {e}", file=sys.stderr)
            return 1
        if most > room or a.v:
            print(f"stackcheck: {name} takes {most} bytes of stack at once, {room} allowed", file=sys.stderr)
        return int(most > room)
    if a.canary is None:
        ap.error("--canary, or --app")
    ok, text = system_call(facts(funcs), a)
    if text and (a.v or not ok):
        print(text, file=sys.stdout if ok else sys.stderr)
    return int(not ok)


if __name__ == "__main__":
    sys.exit(main())
