# SPDX-License-Identifier: Apache-2.0
# Copyright (c) the MUNIX contributors
"""Per-object .text / .rodata / .data / .bss actually linked (after --gc-sections), from a GNU ld map file.

usage: python3 -I tools/mapsizes.py build/lc.map"""
import re, sys
lines = open(sys.argv[1]).read().split("Linker script and memory map", 1)[1].splitlines()
tot = {}
pend = None
for l in lines:
    m = re.match(r"^ (\.(text|rodata|data|bss)[^\s]*)\s*$", l)
    if m:
        pend = m.group(2); continue
    m = re.match(r"^ (\.(text|rodata|data|bss)[^\s]*)?\s+0x[0-9a-f]+\s+0x([0-9a-f]+)\s+(\S+)", l)
    if m and (m.group(2) or pend):
        kind = m.group(2) or pend
        obj = re.sub(r".*/build/|^build/", "", m.group(4))
        obj = re.sub(r".*/(lib\w+\.a)\(.*", r"\1", obj)
        tot.setdefault(obj, {"text": 0, "rodata": 0, "data": 0, "bss": 0})[kind] += int(m.group(3), 16)
    pend = None
print(f"{'object':48} {'text':>7} {'rodata':>7} {'data':>5} {'bss':>5}")
T = {"text": 0, "rodata": 0, "data": 0, "bss": 0}
for o, s in sorted(tot.items(), key=lambda kv: -(kv[1]["text"] + kv[1]["rodata"])):
    print(f"{o:48} {s['text']:7} {s['rodata']:7} {s['data']:5} {s['bss']:5}")
    for k in T: T[k] += s[k]
print(f"{'TOTAL':48} {T['text']:7} {T['rodata']:7} {T['data']:5} {T['bss']:5}")
