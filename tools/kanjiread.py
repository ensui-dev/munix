#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""The readings of kanji for the library's search (munix/kanjiread.h), from KANJIDIC2 (EDRDG, CC BY-SA 4.0). Both the text
and the table are works made from it and keep its licence. In the table: kana as the search compares them, without marks.

    tools/kanjiread.py extract kanjidic2.xml[.gz] --out readings.txt      only the readings: kanji, on, kun, those of names
    tools/kanjiread.py build readings.txt --out kanji.mkrd                the table in the image
"""
import argparse
import gzip
import os
import struct
import sys
import unicodedata
import xml.etree.ElementTree as ET

MAGIC, VERSION, SECTOR = b"MKRD", 1, 512
FIRST, LAST, MOST = 0x4E00, 0x9FFF, 250
SMALL = dict(zip("ぁぃぅぇぉっゃゅょゎゕゖ", "あいうえおつやゆよわかけ"))
VOWEL = {c: v for v, row in zip("あいうえお", ("あかさたなはまやらわ", "いきしちにひみり", "うくすつぬふむゆる", "えけせてねへめれ",
                                          "おこそとのほもよろを")) for c in row}


def plain(s):
    """kana without their marks, a long mark as the vowel in front of it; anything else is left out"""
    out = ""
    for c in unicodedata.normalize("NFD", "".join(chr(ord(c) - 0x60) if "ァ" <= c <= "ヶ" else c for c in s)):
        c = SMALL.get(c, c)
        if c == "ー" and out:
            c = VOWEL.get(out[-1], c)
        if "あ" <= c <= "ん":
            out += c
    return out


def extract(path):
    """(version, {kanji: its readings as they are written there}), for every kanji that can have a place in the table"""
    table, version = {}, ""
    with (gzip.open if path.endswith(".gz") else open)(path, "rb") as f:
        for _, e in ET.iterparse(f):
            if e.tag == "database_version":
                version = e.text
            if e.tag != "character":
                continue
            c = e.findtext("literal")
            r = [x.text for t in ("ja_on", "ja_kun") for x in e.iter("reading") if x.get("r_type") == t] + [x.text for x in e.iter("nanori")]
            if len(c) == 1 and FIRST <= ord(c) <= LAST and r:
                table[c] = r
            e.clear()
    return version, table


def readings(path):
    """{code: readings} of a text that extract made: a stem's own reading too (what stands before the dot)"""
    table = {}
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if line.startswith("#") or not line.strip():
                continue
            c, *r = line.split()
            if len(c) != 1 or not FIRST <= ord(c) <= LAST or ord(c) in table:
                sys.exit("%s:%d: not a kanji of its own: %s" % (path, n, c))
            r = [x for t in (y.strip("-") for y in r) for x in (t.split(".")[0], t.replace(".", ""))]
            r = [x for x in dict.fromkeys(map(plain, r)) if x]
            if r:
                table[ord(c)] = r
    return table


def build(table):
    """Sector 0 on: magic, version, sectors of the head, sectors of entries, 0; then each entry sector's first kanji (u16).
    An entry: kanji less the one in front of it in the sector (the first: 1), bytes that follow, its readings' kana less
    U+3040, the last of each + 0x80. A zero ends a sector."""
    sectors, firsts, last = [], [], 0
    for code in sorted(table):
        body = b""
        for r in table[code]:
            one = bytes(ord(c) - 0x3040 for c in r[:-1]) + bytes([ord(r[-1]) - 0x3040 | 0x80])
            if len(body) + len(one) <= MOST:
                body += one
        if not sectors or len(sectors[-1]) + 2 + len(body) > SECTOR - 1 or code - last > 255:
            sectors.append(b"")
            firsts.append(code)
            last = code - 1
        sectors[-1] += bytes([code - last, len(body)]) + body
        last = code
    head = (12 + 2 * len(firsts) + SECTOR - 1) // SECTOR
    out = MAGIC + struct.pack("<HHHH", VERSION, head, len(sectors), 0) + struct.pack("<%dH" % len(firsts), *firsts)
    return out.ljust(head * SECTOR, b"\0") + b"".join(s.ljust(SECTOR, b"\0") for s in sectors)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    for cmd in ("extract", "build"):
        s = sub.add_parser(cmd)
        s.add_argument("source")
        s.add_argument("--out", required=True)
    a = p.parse_args(argv)
    if a.cmd == "extract":
        version, table = extract(a.source)
        text = "# SPDX-License-Identifier: CC-BY-SA-4.0\n# The readings of %d kanji, from KANJIDIC2 %s (EDRDG). See NOTICE.\n" % (len(table), version)
        data = (text + "".join("%s %s\n" % (c, " ".join(table[c])) for c in sorted(table))).encode()
    else:
        table = readings(a.source)
        data = build(table)
    if not table:
        sys.exit("%s: no kanji with a reading in it" % a.source)
    os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
    with open(a.out, "wb") as f:
        f.write(data)
    print("%s: %d kanji, %d bytes" % (a.out, len(table), len(data)))


if __name__ == "__main__":
    main()
