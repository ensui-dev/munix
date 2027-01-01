#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) the MUNIX contributors
"""Turns the compiler's assembly into code that keeps to its own memory by construction (the rules: munix/appcheck.h).

    confine.py IN.s -o OUT.s [--code-bits 15] [--data-bits 15] [--slop 256]

IN.s comes from GCC with FLAGS below. Nothing here is trusted: the player reads the result again before it starts it, so a
mistake here gives an app that is refused or doesn't work, never one that gets out.

Registers: r11 the data pointer, r10 the jump register, r9 the app's own stack pointer (SP is the system's), r12 for
addresses in between. Memory is reached as BFI r11, Rn, #0, #k; LDR Rt, [r11, #offset], and the BFI is left out while r11
still holds the same register's value. Pointers are whole addresses, so system calls take them as they are: the address of an
object is put together from its place in the window (known when linking) and r11's upper bits.
A call that comes back to code whose LR was kept in memory returns through r10, so calls end on a multiple of 16.
"""
import argparse
import re
import subprocess
import sys
import tempfile

# no tail calls: with r12 taken, gcc 16.2 never ends on one through a pointer whose arguments fill r0-r3
FLAGS = ("-DMUNIX_CONFINED -mcpu=cortex-m3 -mthumb -O2 -mpure-code -fno-jump-tables -fomit-frame-pointer -ffixed-r9 -ffixed-r10 -ffixed-r11 "
         "-ffixed-r12 -ffixed-lr -fno-tree-loop-distribute-patterns -fno-optimize-sibling-calls "
         "-ffunction-sections -fdata-sections "
         "-fno-section-anchors -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables").split()
CONDS = "eq ne cs cc mi pl vs vc hi ls ge lt gt le".split()
INVERSE = {c: CONDS[i ^ 1] for i, c in enumerate(CONDS)} | {"hs": "cc", "lo": "cs"}
SIZES = {"ldrb": 1, "ldrsb": 1, "strb": 1, "ldrh": 2, "ldrsh": 2, "strh": 2, "ldr": 4, "str": 4, "ldrd": 8, "strd": 8}
MEM = re.compile(r"^(ldrd|strd|ldrsb|ldrsh|ldrb|ldrh|ldr|strb|strh|str)(%s|hs|lo)?(\.w|\.n)?$" % "|".join(CONDS))
MULTI = re.compile(r"^(ldmdb|ldmia|ldmfd|ldm|stmdb|stmia|stmfd|stm|push|pop)(%s|hs|lo)?(\.w|\.n)?$" % "|".join(CONDS))
BRANCH = re.compile(r"^b(%s|hs|lo)?(\.w|\.n)?$" % "|".join(CONDS))
NAMES = {"fp": 11, "ip": 12, "sp": 13, "lr": 14, "pc": 15, "sb": 9, "sl": 10} | {f"r{i}": i for i in range(16)}
READS_ALL = ("cmp", "cmn", "tst", "teq", "nop", "it", "svc", "udf")


class Bad(Exception):
    pass


def split(text):
    out, depth, cur = [], 0, ""
    for ch in text:
        depth += (ch in "[{(") - (ch in "]})")
        if ch == "," and not depth:
            out.append(cur.strip()); cur = ""
        else:
            cur += ch
    return out + [cur.strip()] if cur.strip() else out


def regs(text):
    out = []
    for part in text.strip("{} ").split(","):
        a, _, b = part.strip().partition("-")
        out += range(NAMES[a], NAMES[b or a] + 1)
    return out


COMMENT = re.compile(r'^((?:[^"@]|"(?:[^"\\]|\\.)*")*)@.*')          # an @ in a string is none
JUMP = re.compile(r"^b(%s|hs|lo)?\.w (\.L[\w$.]*)$" % "|".join(CONDS))


def number(text):
    return int(text.lstrip("#"), 0)


class Confine:
    def __init__(self, c=15, k=16, slop=256, tool="arm-none-eabi-"):
        self.tool = tool
        self.c, self.k, self.slop = c, k, slop
        self.out, self.held, self.n = [], None, 0

    # -- what comes out: ("i", text), ("call", text), ("it", [texts]), ("l", text), ("d", text)
    def put(self, text):
        self.out.append(("i", text))
        op, _, rest = text.partition(" ")
        if not op.startswith(READS_ALL) and not op.startswith("st") and self.held is not None:
            args = split(rest)
            two = op.startswith(("ldrd", "umull", "smull", "umlal", "smlal"))
            changed = regs(args[1]) if op.startswith("ldm") else [NAMES.get(a, -1) for a in args[:2 if two else 1]]
            if self.held in changed:
                self.held = None

    def data(self, reg):
        if self.held != reg:
            self.put(f"bfi r11, r{reg}, #0, #{self.k}")
            self.held = reg

    def add(self, d, n, v):
        if v == 0:
            if d != n:
                self.put(f"mov.w r{d}, r{n}")
        elif abs(v) <= 4095:
            self.put(f"{'addw' if v > 0 else 'subw'} r{d}, r{n}, #{abs(v)}")
        else:
            if n == 12:
                raise Bad("offset too large")
            self.put(f"movw r12, #{v & 0xFFFF}")
            self.put(f"movt r12, #{v >> 16 & 0xFFFF}")
            self.put(f"add.w r{d}, r12, r{n}")

    def jump(self, reg, link=False):
        self.put(f"lsr.w r12, r{reg}, #4")                  # BFI takes the lowest bits: the address in multiples of 16
        self.put(f"bfi r10, r12, #4, #{self.c - 4}")
        self.out.append(("call", "blx r10") if link else ("i", "bx r10"))
        if link:
            self.held = None

    def reg(self, text):
        n = NAMES[text]
        return 9 if n == 13 else n

    def memory(self, op, args):
        two = op in ("ldrd", "strd")
        if two and args[1].startswith("["):                  # GCC leaves the second register out: it's the next
            args = [args[0], f"r{NAMES[args[0]] + 1}"] + args[1:]
        rt, addr = args[:1 + two], args[1 + two:]
        m = re.match(r"^\[(.*)\](!?)$", addr[0])
        if not m:
            raise Bad("an address that isn't [register...]: is the input built with -mpure-code?")
        inner, back = split(m[1]), m[2]
        base, off = self.reg(inner[0]), 0
        width, before, after = SIZES[op], None, 0
        if len(inner) == 1 or inner[1].startswith("#"):
            off = number(inner[1]) if len(inner) > 1 else 0
            if back:
                before, off = off, 0
        else:
            self.put(f"add.w r12, r{base}, {', '.join('r%d' % self.reg(x) if x in NAMES else x for x in inner[1:])}")
            if back:
                raise Bad("register offset with write-back")
            base = 12
        if len(addr) > 1:
            after = number(addr[1])
        if before:
            self.add(base, base, before)
        if not 0 <= off <= self.slop - width or (two and off & 3):
            self.add(12, base, off)
            base, off = 12, 0
        self.data(base)
        names = []
        for r in rt:
            n = NAMES[r]
            if n == 15 or (n == 14 and op[0] == "l"):       # a return, or LR for a jump later: by way of r12
                if two:
                    raise Bad("ldrd into LR or PC")
                self.put(f"ldr.w r12, [r11, #{off}]")
                if after:
                    self.add(base, base, after)
                if n == 14:
                    raise Bad("LR loaded without a return")
                self.jump(12)
                return
            if n == 13:
                raise Bad("SP in memory")
            names.append(f"r{n}")
        self.put(f"{op}{'' if two else '.w'} {', '.join(names)}, [r11, #{off}]")
        if after:
            self.add(base, base, after)

    def multi(self, op, args):
        if op in ("push", "pop"):
            base, back, lst, op = 9, True, args[0], "stmdb" if op == "push" else "ldmia"
        else:
            base, back, lst = self.reg(args[0].rstrip("!")), args[0].endswith("!"), args[1]
        load, down = op.startswith("ldm"), op.endswith("db") or op == "stmfd"
        r = regs(lst)
        if 13 in r:
            raise Bad("SP in a list")
        size = 4 * len(r)
        if down and back:
            self.add(base, base, -size)
            self.data(base)
        elif down:
            self.add(12, base, -size)
            self.data(12)
        else:
            self.data(base)
        ret = [x for x in r if x > 13] if load else []
        if len(ret) > 1:
            raise Bad("LR and PC in a list")
        plain = [x for x in r if x not in ret]
        inside = base in plain and load
        if inside and back:
            raise Bad("the base in its own list")
        if len(plain) + len(ret) >= 2:
            self.put(f"{'ldmia' if load else 'stmia'}.w r11, {{{', '.join('r%d' % x for x in plain + [12] * len(ret))}}}")
        elif ret:
            self.put("ldr.w r12, [r11]")
        else:
            self.put(f"{'ldr' if load else 'str'}.w r{plain[0]}, [r11]")
        if back and not down:
            self.add(base, base, size)
        if ret == [15]:
            self.jump(12)
        elif ret:
            self.lr = True                                  # the value waits in r12 for the bx lr that follows

    def label(self):
        self.n += 1
        return f".Lcf{self.n}"

    def plain(self, op, args):
        """one instruction that isn't in an IT block, its condition taken off"""
        base = op.split(".")[0]
        m = MEM.match(op)
        if m:
            return self.memory(m[1], args)
        m = MULTI.match(op)
        if m:
            return self.multi(m[1], args)
        if base in ("cbz", "cbnz"):
            self.put(f"cmp r{NAMES[args[0]]}, #0")
            return self.put(f"{'beq' if base == 'cbz' else 'bne'}.w {args[1]}")
        if BRANCH.match(op):
            return self.put(f"{base}.w {args[0]}")
        if base == "bl":
            self.out.append(("call", f"bl {args[0]}"))
            self.held = None
            return None
        if base == "blx":
            return self.jump(NAMES[args[0]], True)
        if base == "bx":
            if args[0] == "lr" and self.lr:
                self.lr = False
                return self.jump(12)
            return self.put("bx lr") if args[0] == "lr" else self.jump(NAMES[args[0]])
        if base in ("movw", "movt") and ":" in args[1]:
            r = NAMES[args[0]]
            what = args[1].split("16:")[1]
            if base == "movw":
                self.put(f"movw r{r}, #:lower16:{what}")
                self.put(f"bfi r11, r{r}, #0, #{self.k}")
                self.held = None
                return self.put(f"mov.w r{r}, r11")
            return None                                     # the upper half is r11's
        if base in ("ldrex", "strex", "tbb", "tbh", "msr", "mrs", "cpsid", "cpsie", "pld", "adr", "ldrt", "strt"):
            raise Bad("not possible in a confined app")
        named = [re.sub(r"\bsp\b", "r9", a) for a in args]
        big = base in ("add", "sub") and named and named[0] == "r9" and len(named) < 4 and named[-1].startswith("#")
        if big:
            v = number(named[-1])
            return self.add(9, NAMES[named[1]] if len(named) == 3 else 9, v if base == "add" else -v)
        if "r9" in named and not op.endswith("s"):
            op = base + ".w"
            if base in ("add", "sub") and named[-1].startswith("#"):
                v = number(named[-1])
                return self.add(NAMES[named[0]], NAMES[named[-2]], v if base == "add" else -v)
        if base == "mov" and NAMES.get(named[1]) == 15 or NAMES.get(named[0] if named else "", 0) == 15:
            raise Bad("PC as an ordinary register")
        if NAMES.get(named[0] if named else "", 0) == 14 and base not in ("cmp", "cmn", "tst", "teq"):
            raise Bad("LR as an ordinary register: build with -ffixed-lr")
        return self.put(f"{op} {', '.join(named)}".strip())

    def block(self, cond, mask, body):
        """an IT block: kept when nothing in it changes, else branches"""
        simple = all(not MEM.match(o) and not MULTI.match(o) and not BRANCH.match(o) and o.split(".")[0][:2] not in ("bx", "bl")
                     and "sp" not in a and "16:" not in " ".join(a) for o, a in body)
        conds = [cond if x == "t" else INVERSE[cond] for x in "t" + mask]
        if simple:
            self.out.append(("it", [f"it{mask} {cond}"] + [f"{o} {', '.join(a)}" for o, a in body]))
            for o, a in body:
                if a and not o.startswith(READS_ALL) and NAMES.get(a[0]) == self.held:
                    self.held = None
            return
        i = 0
        while i < len(body):
            j = i
            while j < len(body) and conds[j] == conds[i]:
                j += 1
            skip = self.label()
            self.put(f"b{INVERSE[conds[i]]}.w {skip}")
            for o, a in body[i:j]:
                stem = o.split(".")
                name = stem[0][:-2] if stem[0][-2:] in INVERSE else stem[0]
                if name in ("cmp", "cmn", "tst", "teq") and j < len(body):
                    raise Bad("a compare inside a split IT block")
                # outside a block a 16-bit form would set the flags: always the wide one
                self.plain(name + ("" if BRANCH.match(name) or name in ("bx", "bl", "blx", "movw", "movt") or MEM.match(name) or
                                   MULTI.match(name) or name in ("cmp", "cmn", "tst", "teq") else ".w"), a)
            self.held = None
            self.out.append(("l", skip + ":"))
            i = j

    def run(self, text):
        lines, i, code = text.split("\n"), 0, False
        self.lr = False
        while i < len(lines):
            line = COMMENT.sub(r"\1", lines[i]).rstrip()
            i += 1
            s = line.strip()
            if not s:
                continue
            try:
                if s.endswith(":") or re.match(r"^[.\w$]+:", s):
                    self.held = None
                    name = s.split(":")[0]
                    self.out.append(("fn" if code and not name.startswith(".L") else "l", s))
                elif s.startswith("."):
                    word = s.split()[0]
                    if word in (".section", ".text", ".data", ".bss"):
                        if code:                 # every piece of code ends on a multiple of 16
                            self.out.append(("d", ".p2align 4, 0xde"))
                        code = word == ".text" or bool(re.match(r"\.section\s+\.text\b", s))      # (not .rodata.text)
                    if word == ".arch" or word == ".fpu" or (code and word in (".align", ".p2align")):
                        continue
                    self.out.append(("d", re.sub(r'(\.section\s+[^,]+),"[^"]*"', r'\1,"ax"', s) if word == ".section" and code else s))
                elif not code:
                    self.out.append(("d", s))
                else:
                    op, _, rest = s.replace("\t", " ").partition(" ")
                    args = split(rest.strip())
                    it = re.match(r"^it([te]{0,3})$", op)
                    if it:
                        body = []
                        while len(body) <= len(it[1]):
                            t = COMMENT.sub(r"\1", lines[i]).strip().replace("\t", " ")
                            i += 1
                            if t:
                                o, _, r = t.partition(" ")
                                body.append((o, split(r.strip())))
                        self.block(args[0], it[1], body)
                    else:
                        self.plain(op, args)
            except (Bad, KeyError, ValueError) as e:
                raise Bad(f"line {i}: {s}: {e}") from None
        if code:
            self.out.append(("d", ".p2align 4, 0xde"))
        return self.lay()

    def lay(self):
        """First with wide branches everywhere, whose targets are then known; those that are near become short, with room left
        for the padding that moves (the assembler refuses one that doesn't reach)."""
        text, far = self.place()
        for i, (kind, v) in enumerate(self.out):
            m = JUMP.match(v) if kind == "i" else None
            if m and i in far and -(240 if m[1] else 2000) < far[i] < (240 if m[1] else 2000):
                self.out[i] = (kind, f"b{m[1] or ''}.n {m[2]}")
        return self.place()[0]

    def place(self):
        """Nothing crosses a multiple of 16, calls end on one, functions begin on one. The sizes are the assembler's. Also how
        far each branch goes to a label of its own function."""
        size = self.measure()
        o, at, pos, seen, jumps, sect = [], 0, 0, {}, [], 0

        def pad(n):
            o.extend(["\tnop"] * (n % 4 // 2) + ["\tnop.w"] * (n // 4))        # the short one first: the wide ones then cross nothing
            return n
        for i, (kind, v) in enumerate(self.out):
            if kind == "fn" or (kind == "d" and v.startswith((".text", ".section"))):
                if kind == "fn":
                    o.append("\t.p2align 4, 0xde")
                else:
                    sect = i                     # (no telling where the linker puts the next one)
                at = 0
            if kind in ("i", "call", "it"):
                n = size[i]
                gap = pad((12 if n == 4 else 14) - at & 15 if kind == "call" else 16 - at if at + n > 16 else 0)
                m = JUMP.match(v) if kind == "i" else None
                if m:
                    jumps.append((i, pos + gap, m[2], sect))
                pos += gap + n
                at = (at + gap + n) & 15
                o += ["\t" + x for x in (v if kind == "it" else [v])]
            else:
                if kind == "l":
                    seen[v.split(":")[0]] = pos, sect
                elif at == 0 and pos & 15:                      # a function: on the next multiple of 16
                    pos = (pos | 15) + 1
                o.append(v if kind in ("l", "fn") else "\t" + v)
        return "\n".join(o) + "\n\t.text\n\t.p2align 4, 0xde\n", {i: seen[t][0] - p for i, p, t, s in jumps if t in seen and seen[t][1] == s}

    def measure(self):
        o = []
        for i, (kind, v) in enumerate(self.out):
            if kind in ("i", "call", "it"):
                o += [f"cfB{i}:"] + (v if kind == "it" else [v]) + [f"cfE{i}:"]
            else:
                o.append(v)
        with tempfile.TemporaryDirectory() as d:
            open(d + "/a.s", "w").write("\n".join(o) + "\n")
            r = subprocess.run([self.tool + "as", "-mcpu=cortex-m3", "-mthumb", d + "/a.s", "-o", d + "/a.o"], capture_output=True, text=True)
            if r.returncode:
                raise Bad("the assembler: " + "; ".join(r.stderr.strip().split("\n")[1:4]))
            t = subprocess.run([self.tool + "nm", d + "/a.o"], capture_output=True, text=True, check=True).stdout
        at = {m[2]: int(m[1], 16) for m in re.finditer(r"^(\w+) \w (cf[BE]\d+)$", t, re.M)}
        return {int(n[3:]): at["cfE" + n[3:]] - v for n, v in at.items() if n[2] == "B"}


def main():
    if sys.argv[1:] == ["--flags"]:
        print(" ".join(FLAGS))
        return 0
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tool", default="arm-none-eabi-", help="the prefix of as and nm")
    ap.add_argument("input")
    ap.add_argument("-o", required=True)
    ap.add_argument("--code-bits", type=int, default=15)
    ap.add_argument("--data-bits", type=int, default=15)
    ap.add_argument("--slop", type=int, default=256)
    a = ap.parse_args()
    try:
        text = Confine(a.code_bits, a.data_bits, a.slop, a.tool).run(open(a.input).read())
    except Bad as e:
        print(f"confine: {a.input}: {e}", file=sys.stderr)
        return 1
    open(a.o, "w").write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
