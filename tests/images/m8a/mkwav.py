#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Test WAV set for M8a / M8b (docs/m8a.md, docs/m8b.md): python3 -I mkwav.py OUTDIR [FOLDER]
  ->  OUTDIR/FOLDER/*.WAV (FOLDER defaults to M8A; M8b reads M8B)

01-03  one continuous 441 Hz tone split over three files (44.1 kHz, 16 bit, stereo, 20 s each). Every file holds a
       whole number of periods, so the tone runs on unbroken across the joins: a gap or a repeated block shows up
       as a click.
04-08  one file per format the image plays: 48 kHz 24 bit EXTENSIBLE, 88.2 kHz 32 bit, 96 kHz 24 bit,
       192 kHz 24 bit, 44.1 kHz 16 bit mono. 1 kHz (882 Hz at 88.2 kHz), 10 s each.
09-11  files the image must skip with a reason: 32-bit float, not a RIFF file, 22.05 kHz.
Level -20 dBFS. Each file has an odd-sized LIST chunk before "data" (the parser must honour the pad byte).
"""
import math
import os
import struct
import sys

LEVEL = 0.1                                      # -20 dBFS
KSDATAFORMAT_TAIL = bytes.fromhex("000000001000800000aa00389b71")


def wav(path, fs, ch, bits, secs, freq, ext=False, fmt=1):
    n = int(fs * secs)
    bpf = ch * bits // 8
    out = bytearray()
    for i in range(n):
        v = LEVEL * math.sin(2 * math.pi * freq * i / fs)
        for _ in range(ch):
            if fmt == 3:
                out += struct.pack("<f", v)
            else:
                out += int(round(v * (2 ** (bits - 1) - 1))).to_bytes(bits // 8, "little", signed=True)
    if ext:
        f = struct.pack("<HHIIHHHHIH14s", 0xFFFE, ch, fs, fs * bpf, bpf, bits, 22, bits, 3 if ch == 2 else 4, fmt,
                        KSDATAFORMAT_TAIL)
    else:
        f = struct.pack("<HHIIHH", fmt, ch, fs, fs * bpf, bpf, bits)
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(f)) + f
    body += b"LIST" + struct.pack("<I", 5) + b"INFOx\x00"
    body += b"data" + struct.pack("<I", len(out)) + out
    with open(path, "wb") as fh:
        fh.write(b"RIFF" + struct.pack("<I", len(body)) + body)


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    d = os.path.join(sys.argv[1], sys.argv[2] if len(sys.argv) == 3 else "M8A")
    os.makedirs(d, exist_ok=True)
    for name in ("01_GAPLESS_A", "02_GAPLESS_B", "03_GAPLESS_C"):
        wav(os.path.join(d, name + ".WAV"), 44100, 2, 16, 20.0, 441)   # 100 frames per period
    wav(os.path.join(d, "04_48K24_EXT.WAV"), 48000, 2, 24, 10.0, 1000, ext=True)
    wav(os.path.join(d, "05_88K32.WAV"), 88200, 2, 32, 10.0, 882)
    wav(os.path.join(d, "06_96K24.WAV"), 96000, 2, 24, 10.0, 1000)
    wav(os.path.join(d, "07_192K24.WAV"), 192000, 2, 24, 10.0, 1000)
    wav(os.path.join(d, "08_44K16_MONO.WAV"), 44100, 1, 16, 10.0, 441)
    wav(os.path.join(d, "09_FLOAT.WAV"), 48000, 2, 32, 1.0, 1000, fmt=3)
    with open(os.path.join(d, "10_BROKEN.WAV"), "wb") as fh:
        fh.write(b"RIFF\x10\x00\x00\x00JUNKjunkjunkjunk")
    wav(os.path.join(d, "11_22K.WAV"), 22050, 2, 16, 1.0, 441)
    print("wrote", d)


if __name__ == "__main__":
    main()
