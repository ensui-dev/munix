/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* EQ coefficients in fixed point: munix/eqcoef.h. Q30 for the trigonometry, Q28 for everything else. */
#include "munix/eqcoef.h"

#define ONE30 ((int64_t)1 << 30)
#define ONE28 ((int64_t)1 << 28)
#define PI2_Q30 6746518852LL                    /* 2 pi */
#define LN2_Q30 744261118LL                     /* ln 2 */
#define DB10_LOG2_Q36 570702901LL               /* log2(10) / 400 in Q36: 0.1 dB of gain -> log2 of A = 10^(dB / 40) */
/* the exponent of 10^(g / 40) for g in 0.1 dB, Q28 (the constant kept to Q36: its rounding times the gain matters) */
static int64_t db10_log2(int64_t g10) { int64_t v = g10 * DB10_LOG2_Q36; return v < 0 ? -((-v + 128) >> 8) : (v + 128) >> 8; }
#define SQRT2_Q28 379625062LL

/* signed division, rounded to nearest, through unsigned 64-bit division (d != 0) */
static int64_t div_round(int64_t n, int64_t d)
{
    int neg = (n < 0) != (d < 0);
    uint64_t un = n < 0 ? (uint64_t)-n : (uint64_t)n, ud = d < 0 ? (uint64_t)-d : (uint64_t)d;
    uint64_t q = (un + ud / 2u) / ud;
    return neg ? -(int64_t)q : (int64_t)q;
}

/* n / d for d > 0, truncated toward zero like C, through the unsigned 64-bit division the runtime has */
static int64_t sdiv(int64_t n, uint32_t d)
{
    return n < 0 ? -(int64_t)((uint64_t)-n / d) : (int64_t)((uint64_t)n / d);
}

/* sine and cosine of x in [0, pi / 2] (Q30): Taylor series to x^17 / x^16, Horner form */
static void sincos_q30(int64_t x, int64_t *s, int64_t *c)
{
    static const int32_t ds[8] = { 6, 20, 42, 72, 110, 156, 210, 272 };     /* (2k)(2k+1) */
    static const int32_t dc[8] = { 2, 12, 30, 56, 90, 132, 182, 240 };      /* (2k-1)(2k) */
    int64_t x2 = (x * x) >> 30, ts = ONE30, tc = ONE30;
    for (int k = 7; k >= 0; k--) {
        ts = ONE30 - sdiv((x2 * ts) >> 30, (uint32_t)ds[k]);
        tc = ONE30 - sdiv((x2 * tc) >> 30, (uint32_t)dc[k]);
    }
    *s = (x * ts) >> 30;
    *c = tc;
}

/* sin and cos of 2 pi * turns / 2^32, Q28 */
static void sincos_turns(uint32_t turns, int64_t *s28, int64_t *c28)
{
    uint32_t q = turns >> 30, r = turns & 0x3FFFFFFFu;
    int64_t x = (int64_t)(((uint64_t)r * (uint64_t)PI2_Q30) >> 32), s, c;
    sincos_q30(x, &s, &c);
    int64_t sn = q == 0 ? s : q == 1 ? c : q == 2 ? -s : -c;
    int64_t cs = q == 0 ? c : q == 1 ? -s : q == 2 ? -c : s;
    *s28 = (sn + 2) >> 2;                       /* rounded */
    *c28 = (cs + 2) >> 2;
}

/* 2^e, e in Q28 (|e| < 8): 2^n * e^(f ln 2), the Taylor series of e^y kept in Q30 and rounded to Q28 once; Q28 */
static int64_t exp2_q28(int64_t e)
{
    int64_t n = e >> 28, f = e - n * ONE28;     /* arithmetic shift: f in [0, 1) */
    int64_t y = (f * LN2_Q30) >> 28, term = ONE30, sum = ONE30;     /* y in Q30, below ln 2 */
    for (int k = 1; k <= 16; k++) {
        term = sdiv((term * y) >> 30, (uint32_t)k);
        sum += term;
    }
    sum = (sum + 2) >> 2;                       /* Q28 */
    return n >= 0 ? sum << n : (sum + ((int64_t)1 << (-n - 1))) >> -n;
}

int32_t eq_preamp(int16_t gain_db10)
{
    if (gain_db10 > 0) gain_db10 = 0;
    if (gain_db10 < -240) gain_db10 = -240;
    return (int32_t)exp2_q28(db10_log2(2 * (int64_t)gain_db10));          /* 10^(dB / 20) */
}

int eq_coef(const struct eq_band *b, uint32_t fs, struct peq_coef *out)
{
    if (fs < 8000u || fs > 384000u || b->f0 < 10u || b->f0 >= fs / 2u || b->gain_db10 > EQ_GAIN_MAX ||
        b->gain_db10 < -EQ_GAIN_MAX || b->type > EQ_HIGHSHELF || (b->type == EQ_PEAK && (b->q100 < 10u || b->q100 > 2000u)))
        return -1;
    int64_t sn, cs;
    sincos_turns((uint32_t)(((uint64_t)b->f0 << 32) / fs), &sn, &cs);
    int64_t A = exp2_q28(db10_log2(b->gain_db10));                /* 10^(dB / 40) */
    /* numerators in Q56 (a product of two Q28 values, not shifted back), denominators in Q28: each coefficient is
       one rounded division, so the error stays within a few Q28 steps */
    int64_t n0, n1, n2, d1, d2, a0;             /* n*, d* Q56; a0 Q28 */
    if (b->type == EQ_PEAK) {
        int64_t alpha = div_round(sn * 100, 2 * (int64_t)b->q100);
        int64_t aA = alpha * A, adA = div_round(alpha * ONE28, A);
        n0 = ONE28 * ONE28 + aA; n1 = -2 * cs * ONE28; n2 = ONE28 * ONE28 - aA;
        a0 = ONE28 + adA; d1 = -2 * cs * ONE28; d2 = (ONE28 - adA) * ONE28;
    } else {
        int64_t alpha = (sn * SQRT2_Q28 + (ONE28 << 1) / 2) >> 29;  /* shelf slope 1: sin / 2 * sqrt(2), rounded */
        int64_t sA = exp2_q28(db10_log2(b->gain_db10) / 2);
        int64_t t = (2 * sA * alpha + ONE28 / 2) >> 28, ap = A + ONE28, am = A - ONE28;
        int64_t amc = (am * cs + ONE28 / 2) >> 28, apc = (ap * cs + ONE28 / 2) >> 28;
        if (b->type == EQ_LOWSHELF) {
            n0 = A * (ap - amc + t); n1 = 2 * A * (am - apc); n2 = A * (ap - amc - t);
            a0 = ap + amc + t; d1 = -2 * (am + apc) * ONE28; d2 = (ap + amc - t) * ONE28;
        } else {
            n0 = A * (ap + amc + t); n1 = -2 * A * (am + apc); n2 = A * (ap + amc - t);
            a0 = ap - amc + t; d1 = 2 * (am - apc) * ONE28; d2 = (ap - amc - t) * ONE28;
        }
    }
    int64_t c[5] = { div_round(n0, a0), div_round(n1, a0), div_round(n2, a0), div_round(d1, a0), div_round(d2, a0) };
    for (int i = 0; i < 5; i++)
        if (c[i] >= INT32_MAX || c[i] <= INT32_MIN)
            return -1;
    /* poles inside the unit circle: a frequency within some Hz of half a very high rate rounds to one that never rests */
    if (c[4] >= ONE28 || ONE28 + c[3] + c[4] <= 0 || ONE28 - c[3] + c[4] <= 0)
        return -1;
    *out = (struct peq_coef){ (int32_t)c[0], (int32_t)c[1], (int32_t)c[2], (int32_t)c[3], (int32_t)c[4] };
    return 0;
}

/* The bands' summed response, from their analogue prototypes: the bilinear transform with its frequency warping makes a
   biquad's gain at f the prototype's at x = (tan(pi f / fs) / tan(pi f0 / fs))^2. With x = a / b and A = 10^(dB / 40):
     peak         (Q^2 (b - a)^2 + A^2 a b) / (Q^2 (b - a)^2 + a b / A^2)
     low shelf    A^2 (A^2 b^2 + a^2) / (b^2 + A^2 a^2)          (slope 1)
     high shelf   A^2 (b^2 + A^2 a^2) / (A^2 b^2 + a^2)
   as a power. No differences of nearly equal numbers, so low corners at high rates are as exact as the others. */
struct pw { uint32_t m; int e; };               /* m / 2^31 * 2^e, m >= 2^31 */

static uint32_t top32(uint64_t v, int *e)       /* v = the result * 2^*e, the result's bit 31 set (v != 0) */
{
    int s = 32 - __builtin_clzll(v);
    *e = s;
    return (uint32_t)(s >= 0 ? v >> s : v << -s);
}
static struct pw pw_ratio(uint64_t n, uint64_t d)
{
    int en, ed;
    uint64_t nm = top32(n, &en), dm = top32(d, &ed), q = (nm << 31) / dm;     /* 2^30 .. 2^32 */
    int e = en - ed;
    if (q >> 32) q = 0xFFFFFFFFu;
    if (!(q >> 31)) { q <<= 1; e--; }
    return (struct pw){ (uint32_t)q, e };
}
static struct pw pw_mul(struct pw x, struct pw y)
{
    uint64_t p = ((uint64_t)x.m * y.m) >> 31;   /* 2^31 .. 2^33 */
    int e = x.e + y.e;
    if (p >> 32) { p >>= 1; e++; }
    return (struct pw){ (uint32_t)p, e };
}
static uint32_t isqrt(uint64_t v)
{
    uint32_t r = 0;
    for (uint32_t bit = 1u << 31; bit; bit >>= 1)
        if ((uint64_t)(r | bit) * (r | bit) <= v) r |= bit;
    return r;
}

int32_t eq_room(const struct eq_band *b, unsigned n, uint32_t fs)
{
    static const uint32_t eighth[8] = { 65536u, 71468u, 77936u, 84990u, 92682u, 101070u, 110218u, 120194u };  /* 2^(k / 8) */
    int64_t s0[PEQ_BANDS], c0[PEQ_BANDS];
    uint32_t a2[PEQ_BANDS];                     /* A^2, Q12 */
    if (n > PEQ_BANDS) n = PEQ_BANDS;
    for (unsigned i = 0; i < n; i++) {
        sincos_turns((uint32_t)(((uint64_t)b[i].f0 << 31) / fs), &s0[i], &c0[i]);     /* half the angle */
        a2[i] = (uint32_t)((exp2_q28(db10_log2(2 * (int64_t)b[i].gain_db10)) + (1 << 15)) >> 16);
    }
    const uint64_t most = (uint64_t)(fs / 2u > 20000u ? 20000u : fs / 2u - 1u) << 16;      /* the last frequency */
    struct pw top = { 1u << 31, 0 };            /* at least 1: the EQ is never made louder */
    /* 20 Hz up in eighths of an octave, then each band's own frequency and one on each side, a sixth of its width away (a
       neighbour's slope moves a narrow peak a little) */
    for (unsigned k = 0; k < 81u + 3u * n; k++) {
        uint64_t f16;
        if (k < 81u) {
            f16 = (uint64_t)eighth[k & 7u] * (20u << (k >> 3));
        } else {
            const struct eq_band *o = &b[(k - 81u) / 3u];
            uint32_t q = o->type == EQ_PEAK ? o->q100 : 70u, side = 65536u * 100u / (6u * (q < 50u ? 50u : q));
            f16 = (uint64_t)o->f0 * ((k - 81u) % 3u == 0 ? 65536u : (k - 81u) % 3u == 1 ? 65536u - side : 65536u + side);
        }
        if (f16 > most) f16 = most;
        if (f16 < (uint64_t)20u << 16) continue;
        int64_t sn, cs;
        sincos_turns((uint32_t)((f16 << 15) / fs), &sn, &cs);
        struct pw p = { 1u << 31, 0 };
        for (unsigned i = 0; i < n; i++) {
            uint64_t u = (uint64_t)((sn * c0[i]) >> 28), v = (uint64_t)((cs * s0[i]) >> 28);
            uint64_t a = u * u, c = v * v, m = a > c ? a : c;     /* x = a / c */
            if (!m) continue;
            int s = 50 - __builtin_clzll(m);    /* the larger one to 14 bits */
            if (s >= 0) { a >>= s; c >>= s; } else { a <<= -s; c <<= -s; }
            uint64_t A2 = a2[i], hi, lo;
            if (b[i].type == EQ_PEAK) {
                uint64_t d = a > c ? a - c : c - a, q2 = ((uint64_t)b[i].q100 * b[i].q100 * (d * d)) << 12;
                hi = q2 + 10000u * A2 * (a * c);
                lo = q2 + 10000u * ((1u << 24) / A2) * (a * c);
            } else {
                hi = A2 * (c * c) + ((a * a) << 12);
                lo = A2 * (a * a) + ((c * c) << 12);
                if (b[i].type == EQ_HIGHSHELF) { uint64_t t = hi; hi = lo; lo = t; }
                hi *= A2;
                lo <<= 12;
            }
            if (hi && lo) p = pw_mul(p, pw_ratio(hi, lo));
        }
        if (p.e > top.e || (p.e == top.e && p.m > top.m)) top = p;
    }
    if (top.e == 0 && top.m == 1u << 31) return (int32_t)ONE28;
    uint64_t m = (uint64_t)top.m << (top.e & 1);                  /* the peak = m / 2^31 * 2^(an even exponent) */
    uint32_t root = isqrt(m << 30);                               /* sqrt(m / 2^31) * 2^30.5 */
    return (int32_t)((((uint64_t)SQRT2_Q28 << 30) / root) >> (top.e >> 1));
}
