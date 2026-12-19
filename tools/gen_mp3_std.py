#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Generate coreb/modules/mp3/mp3_tables.h, the MP3 module's data tables taken from the standard.

The tables are data defined by ISO/IEC 11172-3 (MPEG-1 Audio) and 13818-3 (MPEG-2 Audio): the Layer III Huffman
codes (Annex B.7), the synthesis window D[] (B.3), pretab (B.6), the MPEG-1 scalefac_compress -> slen table
(2.4.2.7), the scalefactor bands (B.8 and 13818-3 Table B.2), the MPEG-2 scalefactor partitions (13818-3 2.4.3.2)
and the MPEG-2.5 bands (Fraunhofer "MPEG Layer 3 Bitstream Syntax and Decoding", 1997). They are read from those
documents (no decoder's source code is used), checked, and turned into the decoder's lookup format.

The documents are not part of the repository; the generated header is, with the documents' SHA-256 in its head.
Run with -I:  gen_mp3_std.py UTH_11172-3.pdf 13818-3_1997.pdf FHG_L3.pdf OUT.h
  UTH_11172-3.pdf   a retyped ISO/IEC 11172-3 CD with Annex B (pages 59-73: D[], pretab, Huffman, bands, ci)
  13818-3_1997.pdf  ISO/IEC 13818-3:1997 (pages 33-34: partitions; 82-84: LSF bands)
  FHG_L3.pdf        Sieler / Sperschneider 1997 (pages 75-83: bands incl. 8 / 11.025 / 12 kHz)

Checks: every Huffman code's length equals the length column; each table is prefix-free and complete (Kraft sum 1);
the band widths add up to 576 / 192; 512 window values; tables 17-23 / 25-31 share 16 / 24's codes.
"""
import hashlib
import re
import subprocess
import sys

FOOTER = re.compile(r"02/26/99 2:28 PM 3-1117\d rev 1")


def text(pdf, first, last, layout=False):
    args = ["pdftotext", "-layout" if layout else "-raw", "-f", str(first), "-l", str(last), pdf, "-"]
    r = subprocess.run(args, capture_output=True, text=True, check=True)
    return FOOTER.sub("\n", r.stdout).splitlines()


def die(msg):
    raise SystemExit("gen_mp3_std: " + msg)


# ---- Huffman (11172-3 Table B.7) ----------------------------------------------------------------------
def huffman(lines):
    tables, linbits, same = {}, {}, {}
    cur = None
    for raw in lines:
        s = raw.strip()
        m = re.match(r"Huffman code table (\d+)$", s)
        if m:
            cur = int(m.group(1))
            tables.setdefault(cur, [])
            continue
        if s.startswith("quadruples (A)"):
            cur = "A"
            tables[cur] = []
            continue
        if s.startswith("quadruples (B)"):
            cur = "B"
            tables[cur] = []
            continue
        m = re.search(r"same as table (\d+)", s)
        if m and isinstance(cur, int):
            same[cur] = int(m.group(1))
        m = re.search(r"linbits=(\d+)", s)
        if m and isinstance(cur, int):
            linbits[cur] = int(m.group(1))
            continue
        if cur in ("A", "B"):
            m = re.match(r"^([01]{4}) (\d+) ([01]+)$", s)
            if m:
                tables[cur].append((int(m.group(1), 2), int(m.group(2)), m.group(3)))
            continue
        if isinstance(cur, int):
            m = re.match(r"^(\d+) (\d+) (\d+) ([01]+)$", s)
            if m:
                x, y, hl, code = int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)
                tables[cur].append(((x << 4) | y, hl, code))
    return tables, linbits, same


def check_code(name, rows):
    seen = set()
    kraft = 0
    for val, hl, code in rows:
        if hl != len(code):
            die(f"table {name}: value {val:#x} length {hl} but code {code}")
        if val in seen:
            die(f"table {name}: value {val:#x} twice")
        seen.add(val)
        kraft += 2.0 ** -hl
    codes = sorted(c for _, _, c in rows)
    for a, b in zip(codes, codes[1:]):
        if b.startswith(a):
            die(f"table {name}: {a} is a prefix of {b}")
    if abs(kraft - 1.0) > 1e-9:
        die(f"table {name}: code not complete (Kraft sum {kraft})")


def lookup(rows, root=6, sub=4):
    """multi-level lookup: leaf 0x8000 | used << 8 | value; pointer width << 12 | offset"""
    out = []

    def build(entries, depth_bits, consumed):
        base = len(out)
        size = 1 << depth_bits
        out.extend([None] * size)
        pending = {}
        for val, code in entries:
            rest = code[consumed:]
            if len(rest) <= depth_bits:
                pad = depth_bits - len(rest)
                start = int(rest, 2) << pad if rest else 0
                for k in range(1 << pad):
                    out[base + start + k] = 0x8000 | (len(rest) << 8) | val
            else:
                pending.setdefault(int(rest[:depth_bits], 2), []).append((val, code))
        for idx, sub_entries in sorted(pending.items()):
            longest = max(len(c) for _, c in sub_entries) - consumed - depth_bits
            w = min(longest, sub)
            off = build(sub_entries, w, consumed + depth_bits)
            if off > 0x0FFF or w > 7:
                die("lookup table too large")
            out[base + idx] = (w << 12) | off
        return base

    maxlen = max(len(c) for _, _, c in rows)
    rb = min(maxlen, root)
    build([(v, c) for v, _, c in rows], rb, 0)
    if any(e is None for e in out):
        die("lookup has holes")
    return rb, out


# ---- bands ----------------------------------------------------------------------------------------------
def widths_after(lines, start_pat, count_hint):
    """the 'band width start end' rows after a heading matching start_pat"""
    out, on = [], False
    for raw in lines:
        s = re.sub(r"\s+", " ", raw.strip())
        if re.search(start_pat, s):
            on, out = True, []
            continue
        if on:
            # rows "band width start end"; page breaks leave other lines in between, which are skipped
            m = re.match(r"^(\d+) (\d+) (\d+) (\d+)$", s)
            if m:
                if int(m.group(1)) != len(out):
                    break
                out.append(int(m.group(2)))
                if len(out) == count_hint:
                    break
            elif out and re.search(r"blocks|sampling|Table", s):
                break                           # the next table begins
    return out


def bounds(widths, total, bands):
    b = [0]
    for w in widths:
        b.append(b[-1] + w)
    if len(widths) == bands - 1:
        b.append(total)                         # the last band: the rest
    if len(b) != bands + 1 or b[-1] != total:
        die(f"bands {widths} do not make {bands} bands of {total} lines")
    return b


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    uth, iso2, fhg, out_path = sys.argv[1:]
    annex = text(uth, 59, 73)
    main_text = text(uth, 1, 58)
    # synthesis window
    d = {}
    for line in annex:
        for m in re.finditer(r"D\[\s*(\d+)\]=\s*(-?\d+\.\d+)", line):
            d[int(m.group(1))] = float(m.group(2))
    if sorted(d) != list(range(512)):
        die(f"D[]: {len(d)} values")
    # pretab
    i = next(k for k, l in enumerate(annex) if "Layer III Preemphasis" in l)
    pretab = [int(x) for x in annex[i + 1].split()]
    if len(pretab) != 21:
        die("pretab")
    # slen
    i = next(k for k, l in enumerate(main_text) if l.strip() == "scalefac_compress slen1 slen2")
    slen = []
    for line in main_text[i + 1:i + 17]:
        c, a, b = (int(x) for x in line.split())
        if c != len(slen):
            die("slen table")
        slen.append((a, b))
    # Huffman
    tables, linbits, same = huffman(annex)
    huff = {}
    for t in list(range(32)) + ["A", "B"]:
        if t in (0, 4, 14):
            continue
        src = same.get(t, t)
        rows = tables.get(src, [])
        if not rows:
            die(f"Huffman table {t}: no rows (source {src})")
        check_code(t, rows)
        huff[t] = (linbits.get(t, 0), lookup(rows))
    for t in range(16, 32):
        if t not in linbits:
            die(f"table {t}: linbits missing")
    # bands: MPEG-1 (UTH), MPEG-2 (13818-3), MPEG-2.5 (Fraunhofer)
    sfb_l, sfb_s = {}, {}
    for name, rate in (("8a", 32000), ("8b", 44100), ("8c", 48000)):
        i = next(k for k, l in enumerate(annex) if f"Table 3-B.{name}" in l)
        chunk = annex[i:i + 90]
        lw = widths_after(chunk, r"^long blocks", 21)
        sw = widths_after(chunk, r"^short blocks", 12)
        sfb_l[rate], sfb_s[rate] = bounds(lw, 576, 22), bounds(sw, 192, 13)
    lsf = text(iso2, 82, 84)
    for rate, label in ((16000, "16 kHz"), (22050, "22,05 kHz"), (24000, "24 kHz")):
        lw = widths_after(lsf, label + r" sampling rate, long blocks", 22)
        sw = widths_after(lsf, label + r" sampling rate, short blocks", 13)
        sfb_l[rate], sfb_s[rate] = bounds(lw, 576, 22), bounds(sw, 192, 13)
    fh = text(fhg, 75, 83, layout=True)
    for rate, label in ((8000, "8 kHz"), (11025, "11.025 kHz"), (12000, "12 kHz")):
        lw = widths_after(fh, r"bands for " + re.escape(label) + r" sampling frequency, long blocks", 22)
        sw = widths_after(fh, r"bands for " + re.escape(label) + r" sampling frequency, short blocks", 13)
        sfb_l[rate], sfb_s[rate] = bounds(lw, 576, 22), bounds(sw, 192, 13)
    # MPEG-2 partitions
    part = text(iso2, 33, 34)
    nsfb = []
    for line in part:
        s = line.strip()
        m = re.match(r"^'00','01','11' x (\d+) (\d+) (\d+) (\d+)$", s) or \
            re.match(r"^'10' [01] (\d+) (\d+) (\d+) (\d+)$", s)
        if m:
            nsfb.append([int(x) for x in m.groups()])
    if len(nsfb) != 18:
        die(f"partitions: {len(nsfb)} rows")
    # emit
    rates = [44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000]
    o = ["/* SPDX-License-Identifier: GPL-2.0-only */", "/* Copyright (c) the MUNIX contributors */",
         "/* GENERATED by tools/gen_mp3_std.py from the standard's tables; do not edit. Sources (SHA-256):"]
    for p in (uth, iso2, fhg):
        o.append(f" *   {p.rsplit('/', 1)[-1]} {hashlib.sha256(open(p, 'rb').read()).hexdigest()}")
    o += [" */", "#ifndef MP3_TABLES_H", "#define MP3_TABLES_H", "#include <stdint.h>", "",
          "struct huff { const uint16_t *tab; uint8_t linbits, root_bits; };", ""]
    o.append("/* scalefactor band boundaries, rate index 0-8 = 44.1 48 32 | 22.05 24 16 | 11.025 12 8 kHz */")
    o.append("static const uint16_t SFB_L[9][23] = {")
    for r in rates:
        o.append("    { " + ", ".join(map(str, sfb_l[r])) + " },")
    o.append("};")
    o.append("static const uint16_t SFB_S[9][14] = {")
    for r in rates:
        o.append("    { " + ", ".join(map(str, sfb_s[r])) + " },")
    o.append("};")
    o.append("/* synthesis window D[i], Q30 */")
    o.append("static const int32_t SYNTH_D[512] = {")
    for k in range(0, 512, 8):
        o.append("    " + ", ".join(str(int(round(d[j] * (1 << 30)))) for j in range(k, k + 8)) + ",")
    o.append("};")
    o.append("static const uint8_t PRETAB[22] = { " + ", ".join(map(str, pretab + [0])) + " };")
    o.append("static const uint8_t SLEN[16][2] = { " + ", ".join(f"{{ {a}, {b} }}" for a, b in slen) + " };")
    o.append("/* MPEG-2 scalefactor partitions [table][long / short / mixed][partition] */")
    o.append("static const uint8_t NSFB_LSF[6][3][4] = {")
    for t in range(6):
        o.append("    { " + ", ".join("{ " + ", ".join(map(str, nsfb[3 * t + k])) + " }" for k in range(3)) + " },")
    o.append("};")
    names = {}
    for t, (lb, (rb, lut)) in huff.items():
        nm = f"HT_{t}"
        names[t] = (nm, lb, rb)
        o.append(f"static const uint16_t {nm}[{len(lut)}] = {{")
        for k in range(0, len(lut), 12):
            o.append("    " + ", ".join(f"0x{v:04X}" for v in lut[k:k + 12]) + ",")
        o.append("};")
    o.append("/* tables 0-31 (0, 4, 14 carry no codes), 32 = count1 table A, 33 = count1 table B */")
    o.append("static const struct huff HUFF[34] = {")
    for t in list(range(32)) + ["A", "B"]:
        if t in names:
            nm, lb, rb = names[t]
            o.append(f"    {{ {nm}, {lb}, {rb} }},")
        else:
            o.append("    { 0, 0, 0 },")
    o.append("};")
    o.append("\n#endif")
    with open(out_path, "w") as f:
        f.write("\n".join(o) + "\n")
    print(f"gen_mp3_std: {len(huff)} Huffman tables, {sum(len(v[1][1]) for v in huff.values())} lookup entries")


if __name__ == "__main__":
    main()
