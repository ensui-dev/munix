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
    *out = (struct peq_coef){ (int32_t)c[0], (int32_t)c[1], (int32_t)c[2], (int32_t)c[3], (int32_t)c[4] };
    return 0;
}
