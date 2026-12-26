/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Fixed-point helpers of the CELT decoder: celt_fixed.h. */
#include "celt_fixed.h"
#include "celt_tables_gen.h"

#define LN2_Q30 744261118                        /* ln 2 */
#define SIXTH_Q30 178956971                      /* 1/6 */

/* 2^x = 2^floor(x) * 2^(k/32) * 2^r, r < 1/32: the table, then e^(r ln 2) by its Taylor series to t^3
   (t < 0.022, so the next term is below 1e-8) */
int32_t celt_exp2(int32_t x, int *e)
{
    *e = x >> 24;
    uint32_t f = (uint32_t)x & 0xFFFFFFu;
    int64_t t = ((int64_t)(f & 0x7FFFFu) * LN2_Q30) >> 24;            /* Q30 */
    int64_t t2 = (t * t) >> 30, t3 = (t2 * t) >> 30;
    int64_t p = CELT_Q30_ONE + t + (t2 >> 1) + ((t3 * SIXTH_Q30) >> 30);
    return (int32_t)(((int64_t)celt_exp2_tab[f >> 19] * p + (1 << 29)) >> 30);
}

/* normalise v to n = v * 4^(z/2) in [2^62, 2^64), take x = top 32 bits / 2^32 in [1/4, 1), seed 1/sqrt(x) from the
   table (within 1.6 %) and refine with two Newton steps y <- y (3 - x y^2) / 2 (error about 2e-7); then
   1/sqrt(v) = y 2^(z/2 - 62) */
uint32_t celt_rsqrt(uint64_t v, int *sh)
{
    int z = __builtin_clzll(v) & ~1;
    uint32_t u = (uint32_t)((v << z) >> 32);
    uint32_t y = celt_rsqrt_seed[(u >> 26) - 16u];
    for (int it = 0; it < 2; it++) {
        uint64_t y2 = ((uint64_t)y * y) >> 30;                     /* Q30, < 2^32 */
        uint32_t xy2 = (uint32_t)((y2 * u) >> 32);                 /* x y^2, Q30 */
        uint32_t h = 3u * (1u << 30) - xy2;
        y = (uint32_t)(((uint64_t)y * h) >> 31);
    }
    *sh = 62 - z / 2;
    return y;
}

CELT_HOT void celt_renorm(int32_t *v, int n, int32_t g)
{
    uint64_t e = 0;
    for (int i = 0; i < n; i++) e += (uint64_t)((int64_t)v[i] * v[i]);
    if (!e) return;
    int sh;
    uint32_t m = celt_rsqrt(e, &sh);
    int32_t gm = (int32_t)(((uint64_t)(uint32_t)g * m) >> 31);    /* g / sqrt(e) * 2^(sh - 31) */
    int s = sh - 27;                                               /* to Q26: 4 .. 35 */
    int64_t rnd = (int64_t)1 << (s - 1);
    if (s < 32)                                                    /* the 64-bit shift as two 32-bit ones */
        for (int i = 0; i < n; i++) {
            uint64_t t = (uint64_t)((int64_t)v[i] * gm + rnd);
            v[i] = (int32_t)((uint32_t)t >> s | (uint32_t)(t >> 32) << (32 - s));
        }
    else
        for (int i = 0; i < n; i++) v[i] = (int32_t)(((int64_t)v[i] * gm + rnd) >> s);
}

/* Taylor series in Horner form, to theta^13 / 13! (below 1e-11 at pi/4); 1/(k (k + 1)) in Q30 */
void celt_sincos(int32_t th, int32_t *c, int32_t *s)
{
    static const int32_t inv_s[6] = {178956971, 53687091, 25565282, 14913081, 9761289, 6882960};  /* 1/6, 1/20 .. 1/156 */
    static const int32_t inv_c[6] = {536870912, 89478485, 35791394, 19173961, 11930465, 8134408}; /* 1/2, 1/12 .. 1/132 */
    int32_t t2 = celt_mul30(th, th);
    int32_t as = CELT_Q30_ONE, ac = CELT_Q30_ONE;
    for (int k = 5; k >= 0; k--) {
        as = CELT_Q30_ONE - celt_mul30(celt_mul30(t2, inv_s[k]), as);
        ac = CELT_Q30_ONE - celt_mul30(celt_mul30(t2, inv_c[k]), ac);
    }
    *s = celt_mul30(th, as);
    *c = ac;
}

uint32_t celt_isqrt(uint32_t v)
{
    if (!v) return 0;
    uint32_t r = 0, bit = 1u << ((31 - __builtin_clz(v)) & ~1);   /* the highest power of 4 <= v */
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}
