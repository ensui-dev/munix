#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) the MUNIX contributors
"""Design the DSD -> PCM decimation filters of the core-B DSD module and write coreb/modules/dsd/dsd_coef.h.

Linear phase, Python standard library only. Per channel:

  S1   1-bit -> multi-bit FIR at the DSD rate, down to 176.4 kHz: decimating by 16 (DSD64) or 32 (DSD128). Computed with
       byte tables (the module sums one precomputed entry per 8 input bits): a table entry per 8 taps, no multiply.
  S2   half-band, 176.4 -> 88.2 kHz.
  EQ   at 88.2 kHz: lifts what S1 and S2 take off the treble (1 dB at 20 kHz).
  (The 48 kHz family scales: 3.072 MHz -> 96 kHz.)

Requirements (88.2 kHz output):
  * 0 .. 20 kHz flat within 0.001 dB over the whole chain;
  * nothing aliases into 0 .. 20 kHz above -ATT dB.

How they stay short. What lands in 0 .. 20 kHz when a stage drops samples comes only from the 20 kHz on either side of each
multiple of its output rate. So S1 need not stop everything above its pass band, as an ordinary low-pass does (152 taps for
DSD64 until 2027-01-01): it has zeros in those narrow bands and nowhere else, ZEROS of them in each, 76 taps, and 156 for
DSD128. The half-band stops 20 kHz below half its input rate by symmetry. In each band the zeros lie at Chebyshev's points,
which makes the error's peaks about equal; the correction goes through Chebyshev's points of 0 .. 20 kHz in the same way.
Content between 20 and 44.1 kHz (the recording's own and the DSD modulator's rising noise, plus what aliases there)
stays ultrasonic, as it would through a DAC playing the DSD natively behind a ~50 kHz analogue filter.

Usage: tools/dsdfilt.py [--check]   (--check: compare with the committed header, write nothing)
"""
import cmath
import math
import os
import sys

ATT = 110.0                       # stop-band attenuation asked for, dB
FS64 = 2822400.0                  # DSD64 (64 x 44.1 kHz)
D1 = {1: 16, 2: 32}               # S1 decimation, DSD64 and DSD128
OUT = 88200.0
PASS = 20000.0
ZEROS = 5                         # S1: zeros per alias band
SIDE2, SIDE_EQ = 6, 3             # taps of one side: half-band (non-zero ones), correction
Q_S1 = 28                         # S1 DC gain 2^28 (a +-1 bit stream -> Q28 samples)
Q_HB = 31                         # S2 coefficients Q31
Q_EQ = 30                         # the correction's (its middle one is above 1)
HERE = os.path.dirname(os.path.abspath(__file__))
OUT_H = os.path.join(HERE, "..", "coreb", "modules", "dsd", "dsd_coef.h")


def cheb(a, b, n):
    """Chebyshev's n points of a .. b"""
    return [(a + b) / 2.0 + (b - a) / 2.0 * math.cos(math.pi * (2 * k + 1) / (2 * n)) for k in range(n)]


def solve(rows, rhs):
    """linear equations, Gauss with row exchange"""
    n = len(rhs)
    m = [list(r) + [v] for r, v in zip(rows, rhs)]
    for i in range(n):
        p = max(range(i, n), key=lambda r: abs(m[r][i]))
        m[i], m[p] = m[p], m[i]
        for r in range(n):
            if r != i:
                f = m[r][i] / m[i][i]
                for c in range(i, n + 1):
                    m[r][c] -= f * m[i][c]
    return [m[i][n] / m[i][i] for i in range(n)]


def resp(h, f):
    """H(f) of a symmetric filter about its middle, f in cycles per sample"""
    c = (len(h) - 1) / 2.0
    return sum(v * math.cos(2.0 * math.pi * f * (i - c)) for i, v in enumerate(h))


def db(x):
    return 20.0 * math.log10(max(abs(x), 1e-30))


def grid(a, b, n):
    return [a + (b - a) * k / (n - 1) for k in range(n)]


def alias_db(h, fs, d):
    """the least attenuation of what decimating by d folds into 0 .. PASS"""
    return -max(db(resp(h, f / fs)) for k in range(1, d // 2 + 1)
                for f in grid(k * fs / d - PASS, min(k * fs / d + PASS, fs / 2.0), 161))


def design_s1(m):
    fs, d = FS64 * m, D1[m]
    z = [f / fs for k in range(1, d) for f in cheb(k * fs / d - PASS, k * fs / d + PASS, ZEROS)]
    step = next(s for s in range(37, 999) if math.gcd(s, len(z)) == 1)
    h = [1.0 + 0j]
    for i in range(len(z)):       # the product of (1 - z0 / z), far-apart zeros in turn: partial products stay small
        r = cmath.exp(2j * math.pi * z[i * step % len(z)])
        h = [(h[k] if k < len(h) else 0) - (r * h[k - 1] if k else 0) for k in range(len(h) + 1)]
    g = sum(v.real for v in h)
    h = [v.real / g for v in h]
    h = [(a + b) / 2.0 for a, b in zip(h, h[::-1])]
    q = quant(h, Q_S1)
    q[len(q) // 2] += (1 << Q_S1) - sum(q)           # all ones = exactly full scale
    return q, [v / (1 << Q_S1) for v in q]


def design_hb(fs_in, n):
    """half-band, 4n - 1 taps; every second tap away from the centre is zero"""
    f = [math.acos(math.sqrt(u)) / (2.0 * math.pi) for u in cheb(math.cos(2.0 * math.pi * PASS / fs_in) ** 2, 1.0, n)]
    side = solve([[2.0 * math.cos(2.0 * math.pi * x * (2 * k + 1)) for k in range(n)] for x in f], [0.5] * n)
    q = [0] * (4 * n - 1)
    c = 2 * n - 1
    q[c] = 1 << (Q_HB - 1)
    for k, v in enumerate(side):
        q[c - 2 * k - 1] = q[c + 2 * k + 1] = int(round(v * (1 << Q_HB)))
    return q, [v / (1 << Q_HB) for v in q]


def design_eq(gain, n):
    """2n + 1 taps at OUT: 1 / gain(f) at n + 1 points of 0 .. PASS"""
    f = [math.acos(u) / (2.0 * math.pi) for u in cheb(math.cos(2.0 * math.pi * PASS / OUT), 1.0, n + 1)]
    c = solve([[1.0] + [2.0 * math.cos(2.0 * math.pi * x * k) for k in range(1, n + 1)] for x in f],
              [1.0 / gain(x * OUT) for x in f])
    q = quant(c[:0:-1] + c, Q_EQ)
    return q, [v / (1 << Q_EQ) for v in q]


def quant(h, qbits):
    q = [int(round(v * (1 << qbits))) for v in h]
    return q


def carr(name, ctype, vals, per=8):
    rows = []
    for i in range(0, len(vals), per):
        rows.append("    " + ", ".join("%d" % v for v in vals[i:i + per]) + ",")
    return "static const %s %s[%d] = {\n%s\n};\n" % (ctype, name, len(vals), "\n".join(rows))


def main():
    rep, s1, eq = [], {}, {}
    s2q, s2h = design_hb(2 * OUT, SIDE2)
    ok = True
    for m in (1, 2):
        fs = FS64 * m
        s1[m] = design_s1(m)
        a = alias_db(s1[m][1], fs, D1[m])
        ok = ok and a >= ATT
        rep.append("S1 DSD%d: %d taps -> %.1f kHz, aliases into 0 .. 20 kHz %.1f dB down"
                   % (64 * m, len(s1[m][0]), fs / D1[m] / 1e3, a))
    a = alias_db(s2h, 2 * OUT, 2)
    ok = ok and a >= ATT
    rep.append("S2: %d taps, aliases %.1f dB down" % (len(s2h), a))
    for m in (1, 2):
        def raw(f):
            return resp(s1[m][1], f / (FS64 * m)) * resp(s2h, f / (2 * OUT))
        eq[m] = design_eq(raw, SIDE_EQ)
        def chain(f):
            return db(raw(f) * resp(eq[m][1], f / OUT))
        dev = max(abs(chain(f)) for f in grid(0.0, PASS, 201))
        ok = ok and dev <= 0.001
        rep.append("chain DSD%d: within %.5f dB to 20 kHz; %.2f / %.2f / %.1f dB at 25 / 35 / 44.1 kHz"
                   % (64 * m, dev, chain(25000.0), chain(35000.0), chain(44100.0)))
    if not ok:
        print("\n".join(rep))
        print("the requirements are not met")
        return 1

    out = ["/* SPDX-License-Identifier: GPL-2.0-only */\n/* Copyright (c) the MUNIX contributors */\n"]
    out.append("/* GENERATED by tools/dsdfilt.py: do not edit.\n")
    for r in rep:
        out.append(" * " + r + "\n")
    out.append(" */\n#ifndef DSD_COEF_H\n#define DSD_COEF_H\n#include <stdint.h>\n\n")
    out.append("#define DSD_S1_Q %d\n#define DSD_HB_Q %d\n#define DSD_EQ_Q %d\n" % (Q_S1, Q_HB, Q_EQ))
    for m in (1, 2):              # filled up with zeros to a multiple of an output's step
        q = s1[m][0]
        n = -len(q) % D1[m]
        q = [0] * (n // 2) + q + [0] * (n - n // 2)
        out.append("#define DSD_S1_TAPS_%d %d\n" % (m, len(q)))
        out.append(carr("dsd_s1_%d" % m, "int32_t", q))
    out.append("#define DSD_S2_TAPS %d\n" % len(s2q))
    # half-band: the centre tap is 1/2; the non-zero taps of one side (1, 3, 5, ... from the centre)
    out.append(carr("dsd_s2_side", "int32_t", s2q[len(s2q) // 2 + 1::2]))
    # the correction: the middle tap, then one side
    out.append("#define DSD_EQ_TAPS %d\n" % (2 * SIDE_EQ + 1))
    for m in (1, 2):
        out.append(carr("dsd_eq_%d" % m, "int32_t", eq[m][0][SIDE_EQ:]))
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
