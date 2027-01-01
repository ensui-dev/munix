# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Join compiled objects into a firmware's program, without a compiler or a linker on the user's side.

It does what the build's own link does (GNU ld with --gc-sections, the Makefile), for what MUNIX objects contain and
nothing else, and gives the same bytes: the tests compare the two. The layout isn't written here: it is read from the
same linker scripts (tools/gen.py's image.ld and what it includes). Whatever this file doesn't know, an unknown
statement of a script or an unknown kind of relocation, is an error, never a guess.

link(script, objects, read) -> Linked; Linked.elf() is an ELF file for tools/mkimage.py, Linked.map() lists every piece
in the way a linker's map does. Only the Python standard library is used.
"""
from __future__ import annotations

import fnmatch
import re
import struct
from dataclasses import dataclass, field

PROGBITS, SYMTAB, NOBITS, REL, GROUP = 1, 2, 8, 9, 17
WRITE, ALLOC, EXEC, MERGE, STRINGS = 1, 2, 4, 0x10, 0x20
UNDEF, ABS, COMMON = 0, 0xFFF1, 0xFFF2
LOCAL, WEAK = 0, 2
T_FUNC, T_SECTION, T_FILE = 2, 3, 4
ABS32, THM_CALL, THM_JUMP24 = 2, 10, 30
NOP_W = 0x8000F3AF


class LinkError(Exception):
    pass


class Overflow(LinkError):
    """over: {region: bytes too much}"""
    def __init__(self, over, linked):
        super().__init__(", ".join(f"region {r} overflowed by {n} bytes" for r, n in over.items()))
        self.over, self.linked = over, linked


@dataclass(eq=False)
class Section:
    obj: str
    name: str
    type: int
    flags: int
    size: int
    align: int
    entsize: int
    data: bytes | None
    rels: list = field(default_factory=list)     # (offset, type, Symbol)
    live: bool = False
    out: str = ""                                # the output section
    addr: int = 0
    merged: dict | None = None                   # old offset of an entry -> (Section, new offset)


@dataclass(eq=False)
class Symbol:
    name: str
    value: int
    size: int
    info: int
    sec: Section | None                          # None: undefined or absolute
    shndx: int

    @property
    def bind(self):
        return self.info >> 4

    @property
    def type(self):
        return self.info & 15


def read_object(path, blob):
    """-> (sections, symbols) of a relocatable ARM object"""
    if blob[:6] != b"\x7fELF\x01\x01" or struct.unpack_from("<HH", blob, 16) != (1, 40):
        raise LinkError(f"{path}: not a relocatable 32-bit ARM object")
    shoff, = struct.unpack_from("<I", blob, 32)
    shes, shnum, shstr = struct.unpack_from("<HHH", blob, 46)
    sh = [struct.unpack_from("<10I", blob, shoff + i * shes) for i in range(shnum)]

    def text(tab, off):
        a = sh[tab][4] + off
        return blob[a:blob.index(b"\0", a)].decode()
    secs = []
    for name, typ, flags, _a, off, size, _l, _i, align, ent in sh:
        data = blob[off:off + size] if typ not in (NOBITS, 0) else None
        secs.append(Section(path, text(shstr, name), typ, flags, size, max(align, 1), ent, data))
        if typ == GROUP or flags & ALLOC and typ not in (PROGBITS, NOBITS) and not secs[-1].name.startswith(".ARM"):
            raise LinkError(f"{path}: section {secs[-1].name} of a kind this builder doesn't join")
    syms = []
    for typ, off, size, link in ((s[1], s[4], s[5], s[6]) for s in sh):
        if typ == SYMTAB:
            for k in range(size // 16):
                n, value, sz, info, _o, idx = struct.unpack_from("<IIIBBH", blob, off + 16 * k)
                if idx == COMMON:
                    raise LinkError(f"{path}: common symbol {text(link, n)}")
                syms.append(Symbol(text(link, n), value, sz, info, secs[idx] if 0 < idx < 0xFF00 else None, idx))
    for typ, off, size, info in ((s[1], s[4], s[5], s[7]) for s in sh):
        if typ == 4:
            raise LinkError(f"{path}: relocations with addends")
        if typ == REL and secs[info].flags & ALLOC:
            for k in range(size // 8):
                o, i = struct.unpack_from("<II", blob, off + 8 * k)
                secs[info].rels.append((o, i & 255, syms[i >> 8]))
    return secs, syms


# ---- the linker script: the statements MUNIX's scripts use -------------------------------------------------------------

TOKEN = re.compile(r'\s+|/\*.*?\*/|("[^"]*"|0[xX][0-9a-fA-F]+|/DISCARD/|<=|>=|==|!=|<<|>>|[A-Za-z0-9_.*?$-]+(?:/[A-Za-z0-9_.*?$/-]+)?|[{}();:,=+&|<>~!])', re.S)


def tokens(text):
    out, i = [], 0
    while i < len(text):
        m = TOKEN.match(text, i)
        if not m:
            raise LinkError(f"linker script: {text[i:i + 30]!r} not understood")
        if m.group(1):
            out.append(m.group(1))
        i = m.end()
    return out


class Script:
    """regions {name: (origin, length)}, entry, steps: what happens in order"""
    def __init__(self, path, read):
        self.read, self.regions, self.entry, self.steps, self.outs = read, {}, None, [], []
        self._file(path)

    def _file(self, path):
        t = self.t = tokens(self.read(path).decode())
        t.reverse()
        while t:
            self._top(t.pop())

    def want(self, *what):
        for w in what:
            got = self.t.pop() if self.t else "the end"
            if got != w:
                raise LinkError(f"linker script: {w} expected, found {got}")

    def until(self, *ends):
        """tokens up to one of ends at this depth; the end is taken too -> (tokens, end)"""
        out, depth = [], 0
        while self.t:
            x = self.t.pop()
            if not depth and x in ends:
                return out, x
            depth += (x == "(") - (x == ")")
            out.append(x)
        raise LinkError(f"linker script: {' or '.join(ends)} expected, found the end")

    def _top(self, x):
        if x == ";":
            return
        if x == "ENTRY":
            self.want("(")
            self.entry = self.until(")")[0][0]
        elif x == "INCLUDE":
            rest, path = self.t, self.t.pop()
            self._file(path)
            self.t = rest
        elif x == "MEMORY":
            self.want("{")
            while (n := self.t.pop()) != "}":
                self.want("(")
                self.until(")")
                self.want(":", "ORIGIN", "=")
                org, _ = self.until(",")
                self.want("LENGTH", "=")
                self.regions[n] = (int(org[0], 0), int(self.t.pop(), 0))
        elif x == "ASSERT":
            self._assert()
        elif x == "SECTIONS":
            self.want("{")
            while (n := self.t.pop()) != "}":
                if n == "ASSERT":
                    self._assert()
                else:
                    self._output(n)
        elif self.t and self.t[-1] == "=":
            self.want("=")
            self.steps.append(("set", x, self.until(";")[0]))
        else:
            raise LinkError(f"linker script: statement {x} not known to this builder")

    def _assert(self):
        """(looked at when everything has its place, wherever it stands)"""
        self.want("(")
        e, _ = self.until(",")
        self.steps.append(("assert", e, self.t.pop().strip('"')))
        self.want(")")

    def _output(self, name):
        head, _ = self.until(":")
        if head not in ([], ["(", "NOLOAD", ")"]):
            raise LinkError(f"linker script: {name} {' '.join(head)} not known to this builder")
        self.want("{")
        body = []
        while (x := self.t.pop()) != "}":
            if x == ";":
                continue
            keep = x == "KEEP"
            if keep:
                self.want("(")
                x = self.t.pop()
            if x == "*":
                self.want("(")
                pats, _ = self.until(")")
                by_name = pats[0] == "SORT_BY_NAME"
                pats = pats[2:-1] if by_name else pats
                if not all(re.fullmatch(r"[\w.*?$-]+", p) for p in pats):
                    raise LinkError(f"linker script: pattern {' '.join(pats)} not known to this builder")
                body.append(("take", pats, keep, by_name))
                if keep:
                    self.want(")")
            elif not keep and self.t[-1] == "=":
                self.want("=")
                body.append(("set", x, self.until(";")[0]))
            else:
                raise LinkError(f"linker script: statement {x} not known to this builder")
        region = None
        if self.t[-1] == ">":
            self.t.pop()
            region = self.t.pop()
        if region is None and name != "/DISCARD/":
            raise LinkError(f"linker script: {name} has no memory region")
        self.outs.append(name)
        self.steps.append(("output", name, body, region))


class Expr:
    """numbers, symbols, the location counter, ADDR, SIZEOF, ALIGN, ABSOLUTE(.), DEFINED; +, comparisons, a ? b : c and brackets"""
    def __init__(self, toks, dot, syms, placed):
        self.t, self.dot, self.syms, self.placed = list(reversed(toks)), dot, syms, placed

    def value(self):
        a = self._any()
        if self.t:
            raise LinkError(f"linker script: operator {self.t[-1]} not known to this builder")
        return a

    def _any(self):
        a = self._sum()
        if self.t and self.t[-1] in ("==", "<=", ">=", "<", ">", "!="):
            op, b = self.t.pop(), self._sum()
            a = int({"==": a == b, "!=": a != b, "<=": a <= b, ">=": a >= b, "<": a < b, ">": a > b}[op])
        if self.t and self.t[-1] == "?":         # the side not taken may name what isn't there
            self.t.pop()
            b = self._side(":", a)
            c = self._side(None, not a)
            a = b if a else c
        return a

    def _side(self, end, taken):
        """one side of ? :, its value only worked out when it's taken"""
        out, depth = [], 0
        while self.t and (depth or self.t[-1] not in (end, ")")):
            depth += {"(": 1, ")": -1, "?": 0}.get(self.t[-1], 0)
            out.append(self.t.pop())
        if "?" in out or end and (not self.t or self.t.pop() != end):
            raise LinkError("linker script: ? without its : or one in another, not known to this builder")
        return Expr(out, self.dot, self.syms, self.placed).value() if taken else None

    def _sum(self):
        a = self._atom()
        while self.t and self.t[-1] == "+":
            self.t.pop()
            a += self._atom()
        return a

    def _atom(self):
        x = self.t.pop()
        if x == ".":
            return self.dot
        if x == "(":
            a = self._any()
            if not self.t or self.t.pop() != ")":
                raise LinkError("linker script: ) expected")
            return a
        if x == "DEFINED":
            _, name, _ = self.t.pop(), self.t.pop(), self.t.pop()
            return int(name in self.syms)
        if x in ("ADDR", "SIZEOF", "ALIGN", "ABSOLUTE"):
            self.t.pop()
            arg = self.t.pop()
            self.t.pop()
            if x == "ABSOLUTE" and arg == ".":   # (every address is absolute here; ld counts from the section's start)
                return self.dot
            if x == "ALIGN":
                return -(-self.dot // int(arg, 0)) * int(arg, 0)
            return self.placed[arg][x == "SIZEOF"]
        if x[0].isdigit():
            return int(x, 0)
        if self.syms.get(x) is not None:
            return self.syms[x]
        raise LinkError(f"linker script: {x} is not defined")


# ---- linking ------------------------------------------------------------------------------------------------------------

@dataclass
class Linked:
    entry: int
    parts: list                                  # (name, address, flags, bytes or None, size)
    pieces: list                                 # Section, by address
    symbols: list                                # (name, value, size, info, index into parts + 1)
    defined: dict
    calls: dict = field(default_factory=dict)    # Section -> {symbol: the address its calls and jumps to it go to, None: nowhere}

    def map(self):
        """every piece with its address and size, laid out like a linker's map"""
        return "Linker script and memory map\n" + "".join(
            f" {s.name}\n                0x{s.addr:08x} {s.size:#10x} {s.obj}\n" if len(s.name) > 14 else
            f" {s.name:<15}0x{s.addr:08x} {s.size:#10x} {s.obj}\n" for s in self.pieces if s.size)

    def elf(self):
        names, strs, at = b"\0", bytearray(b"\0"), {}
        def put(n):
            if n not in at:
                at[n] = len(strs)
                strs.extend(n.encode() + b"\0")
            return at[n]
        sym = bytearray(16)
        for bind in (True, False):               # local symbols come first
            for n, v, z, info, idx in self.symbols:
                if (info >> 4 == LOCAL) == bind:
                    sym += struct.pack("<IIIBBH", put(n), v, z, info, 0, idx)
            if bind:
                locals_ = len(sym) // 16
        body, heads = bytearray(52), [bytes(40)]
        n = len(self.parts)
        rows = [(p[0], NOBITS if p[3] is None else PROGBITS, p[2], p[1], p[3] or b"", p[4], 0, 0, 4, 0) for p in self.parts]
        rows += [(".symtab", SYMTAB, 0, 0, bytes(sym), len(sym), n + 2, locals_, 4, 16),
                 (".strtab", 3, 0, 0, bytes(strs), len(strs), 0, 0, 1, 0)]
        off = []
        for r in rows + [(".shstrtab",)]:
            off.append(len(names))
            names += r[0].encode() + b"\0"
        rows.append((".shstrtab", 3, 0, 0, names, len(names), 0, 0, 1, 0))
        for o, (_, typ, fl, addr, data, size, link, info, align, ent) in zip(off, rows):
            body += bytes(-len(body) % 4)
            heads.append(struct.pack("<10I", o, typ, fl, addr, len(body), size, link, info, align, ent))
            body += data
        body += bytes(-len(body) % 4)
        body[:52] = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, 40, 1, self.entry, 0, len(body),
                                0x5000200, 52, 0, 0, 40, len(heads), len(heads) - 1)
        return bytes(body) + b"".join(heads)


def _merge(secs):
    """equal entries of mergeable sections are kept once; a string that ends another one is found inside it. All
    kept entries go to the first of the sections, in the order they came up (as GNU ld places them; 2.47)."""
    size = secs[0].entsize
    strings = bool(secs[0].flags & STRINGS)
    if strings and size != 1 or not size or not strings and size % secs[0].align:
        raise LinkError(f"{secs[0].obj}: mergeable section {secs[0].name} of a kind this builder doesn't join")
    first, uses = {}, []
    for s in secs:
        at, here = 0, []
        while at < s.size:
            end = s.data.index(b"\0", at) + 1 if strings else at + size
            e = s.data[at:end]
            first[e] = True
            here.append((at, e))
            at = end
        uses.append((s, here))
    inside = {}
    if strings:
        whole = None
        for e in sorted(first, key=lambda x: x[:-1][::-1], reverse=True):
            if whole is not None and whole.endswith(e):
                inside[e] = whole
            else:
                whole = e
    home, buf, place = secs[0], bytearray(), {}
    for e in first:
        if e not in inside:
            place[e] = (home, len(buf))
            buf += e
    for e, w in inside.items():
        s, o = place[w]
        place[e] = (s, o + len(w) - len(e))
    for s, here in uses:
        s.merged = {at: (place[e], len(e)) for at, e in here}
    for s, _ in uses:
        s.data = bytes(buf) if s is home else b""
        s.size = len(s.data)
        s.live = s is home


def _where(sym, addend):
    """the address of symbol + addend; an offset into a merged section is looked up entry by entry"""
    s = sym.sec
    if s is None:
        return sym.value + addend
    if s.merged is None:
        return s.addr + sym.value + addend
    at, rest = (sym.value + addend, 0) if sym.type == T_SECTION else (sym.value, addend)
    start = at if at in s.merged else max((k for k in s.merged if k <= at), default=None)
    if start is None or at >= start + s.merged[start][1]:
        raise LinkError(f"{s.obj}: a reference outside the entries of {s.name}")
    (t, o), _ = s.merged[start]
    return t.addr + o + at - start + rest


def link(script, objects, read):
    """script: path of the linker script; objects: paths in link order; read(path) -> bytes"""
    sc = Script(script, read)
    files, glob = [], {}
    for path in objects:
        secs, syms = read_object(path, read(path))
        files.append((secs, syms))
        for y in syms:
            if y.bind == LOCAL or y.shndx == UNDEF:
                continue
            old = glob.get(y.name)
            if old and old.bind != WEAK and y.bind != WEAK:
                raise LinkError(f"{path}: {y.name} is defined twice")
            if not old or old.bind == WEAK and y.bind != WEAK:
                glob[y.name] = y
    every = [s for secs, _ in files for s in secs if s.flags & ALLOC]
    takes = {}                                   # Section -> the statement that takes it: the first that matches
    for step in sc.steps:
        for k, b in enumerate(step[2] if step[0] == "output" else []):
            if b[0] == "take":
                rx = re.compile("|".join(fnmatch.translate(p) for p in b[1]))
                for s in every:
                    if s not in takes and rx.match(s.name):
                        takes[s] = (step[1], k, b[2])
    # what nothing reaches is left out
    todo = [s for s in every if s in takes and takes[s][2]]
    if sc.entry in glob:
        todo.append(glob[sc.entry].sec)
    else:
        raise LinkError(f"no object defines {sc.entry}")
    for s in todo:                               # (grows while it is walked)
        if not s.live:
            s.live = True
            todo += [t for t in ((glob.get(y.name, y) if y.bind != LOCAL else y).sec for _, _, y in s.rels) if t and not t.live]
    for s in every:
        s.out = takes[s][0] if s in takes else ""
        s.live = s.live and s.out != "/DISCARD/"
        if s.live and not s.out:
            raise LinkError(f"{s.obj}: the linker script has no place for {s.name}")
    groups = {}
    for s in every:
        if s.live and s.flags & MERGE:
            groups.setdefault((s.out, s.flags & (MERGE | STRINGS), s.entsize, s.align), []).append(s)
    for g in groups.values():
        _merge(g)
    # places
    # (the objects' symbols inside a section's list: an address of its own is known already, one in a section isn't yet)
    fixed = {n: _where(y, 0) if y.sec is None else None for n, y in glob.items()}
    syms, placed, parts, pieces, dots, over = {}, {}, [], [], {r: o for r, (o, _) in sc.regions.items()}, {}
    index = {}
    for step in sc.steps:
        if step[0] == "set":
            syms[step[1]] = Expr(step[2], 0, syms, placed).value()
        elif step[0] == "output" and step[1] != "/DISCARD/":
            _, name, body, region = step
            mine = [s for s in every if s.live and s.out == name]
            dot = start = -(-dots[region] // max([s.align for s in mine], default=1)) * max([s.align for s in mine], default=1)
            for k, b in enumerate(body):
                if b[0] == "set":
                    v = Expr(b[2], dot, fixed | syms, placed).value()
                    if b[1] == ".":
                        dot = v
                    else:
                        syms[b[1]] = v
                        index[b[1]] = len(parts) + 1
                    continue
                got = [s for s in mine if takes[s][1] == k]
                for s in sorted(got, key=lambda s: s.name) if b[3] else got:
                    dot = -(-dot // s.align) * s.align
                    s.addr = dot
                    dot += s.size
                    pieces.append(s)
            nobits = all(s.type == NOBITS for s in mine)
            flags = ALLOC
            for s in mine:
                flags |= s.flags & (WRITE | EXEC)
            placed[name] = (start, dot - start)
            dots[region] = dot
            org, length = sc.regions[region]
            if dot > org + length:
                over[region] = dot - org - length
            parts.append([name, start, flags, None if nobits else bytearray(dot - start), dot - start])
    out = Linked(0, parts, pieces, [], syms)
    if over:
        raise Overflow(over, out)
    # a script may ask for the objects' own symbols there (None: left out, but DEFINED all the same, as GNU ld has it)
    every_sym = {n: _where(y, 0) if y.sec is None or y.sec.live else None for n, y in glob.items()} | syms
    for step in sc.steps:
        if step[0] == "assert" and not Expr(step[1], 0, every_sym, placed).value():
            raise LinkError(step[2])
    # contents
    missing = set()

    def target(y):
        """-> (symbol, defined)"""
        if y.bind == LOCAL:
            return y, True
        if y.name in syms:
            return Symbol(y.name, syms[y.name], 0, 0x10, None, ABS), True
        g = glob.get(y.name)
        if g:
            return g, True
        if y.bind != WEAK:
            missing.add(y.name)
        return y, False
    number = {p[0]: i for i, p in enumerate(parts)}
    for s in pieces:
        if s.type == NOBITS:
            if s.rels:
                raise LinkError(f"{s.obj}: relocations in {s.name}, which has no contents")
            continue
        data = bytearray(s.data)
        for off, typ, y in s.rels:
            via = y.name or y.sec.name           # (a section's own symbol has no name)
            y, known = target(y)
            if typ == ABS32:
                add, = struct.unpack_from("<i", data, off)
                v = _where(y, add) if known else add
                v |= y.type == T_FUNC             # a Thumb function's address is odd (its symbol's value has the bit)
                struct.pack_into("<I", data, off, v & 0xFFFFFFFF)
            elif typ in (THM_CALL, THM_JUMP24):
                hi, lo = struct.unpack_from("<HH", data, off)
                if not known:
                    struct.pack_into("<I", data, off, NOP_W)
                    out.calls.setdefault(s, {})[via] = None
                    continue
                sg, j1, j2 = hi >> 10 & 1, lo >> 13 & 1, lo >> 11 & 1
                add = (hi & 0x3FF) << 12 | (lo & 0x7FF) << 1 | (~(j1 ^ sg) & 1) << 23 | (~(j2 ^ sg) & 1) << 22 | sg << 24
                add -= (add & 1 << 24) << 1
                d = (_where(y, add) & ~1) - (s.addr + off)
                if y.sec is None or not y.type == T_FUNC and not y.value & 1 and y.type != T_SECTION:
                    raise LinkError(f"{s.obj}: a call to {y.name}, which isn't a Thumb function")
                if not -(1 << 24) <= d < 1 << 24:
                    raise LinkError(f"{s.obj}: {y.name} is too far away for a call")
                out.calls.setdefault(s, {})[via] = s.addr + off + 4 + d
                sg = d >> 24 & 1
                hi = hi & 0xF800 | sg << 10 | d >> 12 & 0x3FF
                lo = lo & 0xD000 | (~(d >> 23 & 1) ^ sg) << 13 & 0x2000 | (~(d >> 22 & 1) ^ sg) << 11 & 0x800 | d >> 1 & 0x7FF
                struct.pack_into("<HH", data, off, hi, lo)
            else:
                raise LinkError(f"{s.obj}: relocation type {typ} not known to this builder")
        p = parts[number[s.out]]
        p[3][s.addr - p[1]:s.addr - p[1] + s.size] = data
    if missing:
        raise LinkError("nothing defines " + ", ".join(sorted(missing)))
    for secs, ys in files:
        for y in ys:
            if y.sec and y.sec.live and y.sec.out in number and y.type not in (T_SECTION, T_FILE) and y.name:
                if y.bind == LOCAL or glob[y.name] is y:
                    out.symbols.append((y.name, _where(y, 0) if y.sec.data or y.sec.type == NOBITS else y.sec.addr + y.value, y.size, y.info, number[y.sec.out] + 1))
    marked = {y.sec for _, ys in files for y in ys if y.sec and re.match(r"\$[adt](\.|$)", y.name)}
    for s in pieces:                             # contents without a mapping symbol are data (as GNU ld marks them)
        if s.size and s.type == PROGBITS and s not in marked:
            out.symbols.append(("$d", s.addr, 0, 0, number[s.out] + 1))
    out.symbols += [(n, v, 0, 0x10, index.get(n, ABS)) for n, v in syms.items() if n != "."]
    g = glob[sc.entry]
    out.entry = g.sec.addr + g.value
    return out
