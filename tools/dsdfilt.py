#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Design the DSD -> PCM decimation filters of the core-B DSD module and write coreb/modules/dsd/dsd_coef.h.

Linear-phase windowed-sinc designs with a Kaiser window (J. F. Kaiser's formulas for the window shape and length;
standard DSP textbook material), Python standard library only. Per channel:

  S1  1-bit -> multi-bit FIR at the DSD rate, decimating by 16: DSD64 -> 176.4 kHz, DSD128 -> 352.8 kHz (and DSD256
      -> 705.6 kHz, not used yet). Computed with byte tables (the module sums one precomputed entry per 8 input bits),
      so its cost is a table lookup per 8 taps and no multiplies.
  S2  half-band, 352.8 -> 176.4 kHz (DSD128 only).
  S3  half-band, 176.4 -> 88.2 kHz.
  (The 48 kHz family scales: 3.072 MHz -> 96 kHz.)

Requirements (88.2 kHz output):
  * pass band 0 .. 20 kHz flat within 0.001 dB over the stages;
  * nothing aliases into 0 .. 20 kHz above -ATT dB: each stage stops from its output rate - 20 kHz.
  Content between 20 and 44.1 kHz (the recording's own and the DSD modulator's rising noise, plus what the stages'
  transition bands let alias there) stays ultrasonic, as it would through a DAC playing the DSD natively behind a
  ~50 kHz analogue filter. Protecting only the audible band is what keeps DSD64 at one table stage plus one
  half-band (a first version kept 0 .. 44.1 kHz clean and needed about twice the core-B time).

Usage: tools/dsdfilt.py [--check] [--att DB]   (--check: compare with the committed header, write nothing)
"""
import math
import os
import sys

ATT = 110.0                       # stop-band attenuation, dB
FS64 = 2822400.0                  # DSD64 (64 x 44.1 kHz)
D1 = 16                           # S1 decimation
OUT = 88200.0
PASS = 20000.0
Q_S1 = 28                         # S1 DC gain 2^28 (a +-1 bit stream -> Q28 samples)
Q_HB = 31                         # S2 / S3 coefficients Q31
HERE = os.path.dirname(os.path.abspath(__file__))
OUT_H = os.path.join(HERE, "..", "coreb", "modules", "dsd", "dsd_coef.h")


def i0(x):
    s, t, k = 1.0, 1.0, 1
    while t > 1e-17 * s:
        t *= (x / (2.0 * k)) ** 2
        s += t
        k += 1
    return s


def kaiser_beta(a):
    if a > 50.0:
        return 0.1102 * (a - 8.7)
    if a >= 21.0:
        return 0.5842 * (a - 21.0) ** 0.4 + 0.07886 * (a - 21.0)
    return 0.0


def lowpass(n, fc, beta):
    """n taps, cut-off fc (cycles per sample), Kaiser window"""
    c = (n - 1) / 2.0
    h = []
    for i in range(n):
        x = i - c
        s = 2.0 * fc if x == 0 else math.sin(2.0 * math.pi * fc * x) / (math.pi * x)
        w = i0(beta * math.sqrt(max(0.0, 1.0 - (x / c) ** 2))) / i0(beta)
        h.append(s * w)
    g = sum(h)
    return [v / g for v in h]


def resp(h, f):
    """|H(f)|, f in cycles per sample"""
    re = im = 0.0
    for i, v in enumerate(h):
        re += v * math.cos(2.0 * math.pi * f * i)
        im -= v * math.sin(2.0 * math.pi * f * i)
    return math.hypot(re, im)


def grid(a, b, n):
    return [a + (b - a) * k / (n - 1) for k in range(n)]


def stop_db(h, f0, f1=0.5, n=400):
    return -20.0 * math.log10(max(max(resp(h, f) for f in grid(f0, f1, n)), 1e-30))


def pass_dev_db(h, f1, n=60):
    return max(abs(20.0 * math.log10(resp(h, f))) for f in grid(0.0, f1, n))


def design_s1(m, att):
    fs = FS64 * m
    fp, fstop = PASS / fs, (fs / D1 - PASS) / fs
    beta = kaiser_beta(att)
    n = 8
    while True:
        h = lowpass(n, (fp + fstop) / 2.0, beta)
        q = quant(h, Q_S1)
        hq = [v / (1 << Q_S1) for v in q]
        if stop_db(hq, fstop) >= att and pass_dev_db(hq, fp) <= 0.0003:
            return q, hq
        n += 8


def design_hb(fs_in, fstop, att):
    """half-band: length 4k + 3, cut-off fs/4; every second tap away from the centre is zero"""
    fp, fsn = (fs_in / 2.0 - fstop) / fs_in, fstop / fs_in
    beta = kaiser_beta(att)
    k = 1
    while True:
        n = 4 * k + 3
        h = lowpass(n, 0.25, beta)
        q = quant(h, Q_HB)
        c = n // 2
        for i in range(n):
            if i != c and (i - c) % 2 == 0:
                q[i] = 0
        hq = [v / (1 << Q_HB) for v in q]
        if stop_db(hq, fsn) >= att and pass_dev_db(hq, fp) <= 0.0003:
            return q, hq
        k += 1


def quant(h, qbits):
    q = [int(round(v * (1 << qbits))) for v in h]
    return q


def carr(name, ctype, vals, per=8):
    rows = []
    for i in range(0, len(vals), per):
        rows.append("    " + ", ".join("%d" % v for v in vals[i:i + per]) + ",")
    return "static const %s %s[%d] = {\n%s\n};\n" % (ctype, name, len(vals), "\n".join(rows))


def main():
    att = ATT
    if "--att" in sys.argv:
        att = float(sys.argv[sys.argv.index("--att") + 1])
    out = []
    rep = []
    s1 = {}
    for m in (1, 2, 4):
        q, hq = design_s1(m, att)
        s1[m] = (q, hq)
        fs = FS64 * m
        rep.append("S1 DSD%d: %d taps (%d byte tables) -> %.1f kHz, stop %.1f dB from %.1f kHz, pass dev %.5f dB"
                   % (64 * m, len(q), len(q) // 8, fs / D1 / 1e3, stop_db(hq, (fs / D1 - PASS) / fs),
                      (fs / D1 - PASS) / 1e3, pass_dev_db(hq, PASS / fs)))
    s2q, s2h = design_hb(4 * OUT, 2 * OUT - PASS, att)
    s3q, s3h = design_hb(2 * OUT, OUT - PASS, att)
    rep.append("S2: %d taps, stop %.1f dB from %.1f kHz" % (len(s2q), stop_db(s2h, (2 * OUT - PASS) / (4 * OUT)),
                                                           (2 * OUT - PASS) / 1e3))
    rep.append("S3: %d taps, stop %.1f dB from %.1f kHz" % (len(s3q), stop_db(s3h, (OUT - PASS) / (2 * OUT)),
                                                           (OUT - PASS) / 1e3))
    def chain(f, m):
        g = resp(s1[m][1], f / (FS64 * m)) * resp(s3h, f / (2 * OUT))
        return g * resp(s2h, f / (4 * OUT)) if m == 2 else g
    for m in (1, 2):
        dev = max(abs(20 * math.log10(chain(f, m))) for f in grid(1.0, PASS, 80))
        rep.append("chain DSD%d: pass dev %.5f dB to 20 kHz; %.1f / %.1f / %.1f dB at 25 / 35 / 44.1 kHz"
                   % (64 * m, dev, 20 * math.log10(chain(25000.0, m)), 20 * math.log10(chain(35000.0, m)),
                      20 * math.log10(chain(44100.0, m))))

    out.append("/* SPDX-License-Identifier: GPL-2.0-only */\n/* Copyright (c) the MUNIX contributors */\n")
    out.append("/* GENERATED by tools/dsdfilt.py (Kaiser-window designs, %.0f dB): do not edit.\n" % att)
    for r in rep:
        out.append(" * " + r + "\n")
    out.append(" */\n#ifndef DSD_COEF_H\n#define DSD_COEF_H\n#include <stdint.h>\n\n")
    out.append("#define DSD_S1_Q %d\n#define DSD_HB_Q %d\n" % (Q_S1, Q_HB))
    for m in (1, 2, 4):
        out.append("#define DSD_S1_TAPS_%d %d\n" % (m, len(s1[m][0])))
    out.append("#define DSD_S2_TAPS %d\n#define DSD_S3_TAPS %d\n\n" % (len(s2q), len(s3q)))
    for m in (1, 2):
        out.append(carr("dsd_s1_%d" % m, "int32_t", s1[m][0]))
    out.append("#ifdef DSD_WITH_256\n" + carr("dsd_s1_4", "int32_t", s1[4][0]) + "#endif\n")
    # half-bands: the centre tap and the non-zero taps of one side (odd offsets 1, 3, 5, ... from the centre)
    for name, q in (("s2", s2q), ("s3", s3q)):
        c = len(q) // 2
        side = [q[c + o] for o in range(1, c + 1, 2)]
        out.append("#define DSD_%s_CENTRE %d\n" % (name.upper(), q[c]))
        out.append(carr("dsd_%s_side" % name, "int32_t", side))
    out.append("\n#endif /* DSD_COEF_H */\n")
    text = "".join(out)
    for r in rep:
        print(r)
    if "--check" in sys.argv:
        old = open(OUT_H).read() if os.path.exists(OUT_H) else ""
        print("header up to date" if old == text else "header DIFFERS")
        return 0 if old == text else 1
    os.makedirs(os.path.dirname(OUT_H), exist_ok=True)
    with open(OUT_H, "w") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
