/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The CELT bit allocation (opus_celt.md A1-A3, § 4.3.3): celt_int.h. Bit-exact integer arithmetic. */
#include "celt_int.h"
#include "celt_fixed.h"
#include "celt_tables_gen.h"

int celt_pvq_qmax_of(int n) { return celt_pvq_qmax[celt_pvq_index[n]]; }
int celt_pvq_cost_of(int n, int q) { return celt_pvq_cost[celt_pvq_cost_off[celt_pvq_index[n]] + q]; }
uint32_t celt_pvq_pulses(int q) { return q < 8 ? (uint32_t)q : (8u + (q & 7u)) << ((q >> 3) - 1); }

void celt_caps(struct celt_frame *f)
{
    for (int i = 0; i < CELT_NBANDS; i++)
        f->cap[i] = ((celt_cap_table[f->lm][f->C - 1][i] + 64) * f->C * (celt_width[i] << f->lm)) >> 2;
}

struct alloc_ctx {
    const struct celt_frame *f;
    int32_t thresh[CELT_NBANDS], trim_off[CELT_NBANDS];
};

/* A3 step 3 (psi = 11: the cap stands in for the table) */
static int32_t quality_value(const struct alloc_ctx *a, int i, int psi, int with_boost)
{
    const struct celt_frame *f = a->f;
    int32_t y = psi > 10 ? f->cap[i] : (f->C * celt_width[i] * celt_alloc_table[i][psi] * f->M) >> 2;
    if (y > 0) {
        y += a->trim_off[i];
        if (y < 0) y = 0;
    }
    return y + (with_boost ? f->boost[i] : 0);
}

/* A3 step 4; *top = the highest band reaching its threshold (start - 1 if none) */
static int32_t total_of(const struct alloc_ctx *a, const int32_t *x, int *top)
{
    const struct celt_frame *f = a->f;
    int j = f->end - 1, c8 = 8 * f->C;
    while (j >= f->start && x[j] < a->thresh[j]) j--;
    int32_t s = 0;
    for (int i = f->start; i < f->end; i++)
        s += i <= j ? (x[i] < f->cap[i] ? x[i] : f->cap[i]) : (x[i] >= c8 ? c8 : 0);
    if (top) *top = j;
    return s;
}

void celt_allocate(struct celt_frame *f, int32_t omega)
{
    struct alloc_ctx a;
    a.f = f;
    struct ec_dec *ec = f->ec;
    const int C = f->C, LM = f->lm, st = f->start, en = f->end, c8 = 8 * C;
    int32_t x1[CELT_NBANDS], dx[CELT_NBANDS], x[CELT_NBANDS];
    int32_t *al = f->alloc;

    /* step 1: reserves */
    if (omega < 0) omega = 0;
    int32_t rs = omega >= 8 ? 8 : 0, ri = 0, rd = 0;
    omega -= rs;
    if (C == 2) {
        ri = celt_log2_count[en - st];
        if (ri > omega) ri = 0;
        else {
            omega -= ri;
            rd = omega >= 8 ? 8 : 0;
            omega -= rd;
        }
    }
    /* step 2 */
    for (int i = st; i < en; i++) {
        int n = celt_width[i] << LM;
        a.thresh[i] = celt_imax(c8, (3 * n) >> 1);
        a.trim_off[i] = celt_floordiv(C * celt_width[i] * (f->trim - 5 - LM) * (en - i - 1) * (1 << (LM + 3)), 64);
        if (n == 1) a.trim_off[i] -= c8;
    }
    /* step 5: the quality */
    int hi = 1;
    for (; hi <= 10; hi++) {
        for (int i = st; i < en; i++) x[i] = quality_value(&a, i, hi, 1);
        if (total_of(&a, x, 0) > omega) break;
    }
    int lo = hi - 1;
    /* step 6 */
    int z = st;
    for (int i = st; i < en; i++) {
        x1[i] = lo == 0 ? 0 : quality_value(&a, i, lo, 1);
        int32_t x2 = quality_value(&a, i, hi, 1);
        dx[i] = x2 > x1[i] ? x2 - x1[i] : 0;
        if (f->boost[i] > 0) z = i;
    }
    /* step 7: the interpolation (S grows with m, so bisection finds the largest m) */
    int m = 0;
    for (int bit = 32; bit; bit >>= 1) {
        for (int i = st; i < en; i++) x[i] = x1[i] + (((m + bit) * dx[i]) >> 6);
        if (total_of(&a, x, 0) <= omega) m += bit;
    }
    int top;
    for (int i = st; i < en; i++) x[i] = x1[i] + ((m * dx[i]) >> 6);
    total_of(&a, x, &top);
    int32_t used = 0;
    for (int i = st; i < en; i++) {
        int32_t v = i <= top ? x[i] : (x[i] >= c8 ? c8 : 0);
        al[i] = v < f->cap[i] ? v : f->cap[i];
        used += al[i];
    }
    /* step 8: skipping from the top */
    int nc = en;
    for (;;) {
        int j = nc - 1;
        if (j <= z) {
            omega += rs;
            break;
        }
        int de = celt_edge[nc] - celt_edge[st];
        int32_t left = omega - used;
        int32_t per = celt_floordiv(left, de);
        int32_t rem = left - per * de - (celt_edge[j] - celt_edge[st]);
        if (rem < 0) rem = 0;
        int32_t bb = al[j] + per * celt_width[j] + rem;
        if (bb >= celt_imax(a.thresh[j], c8 + 8)) {
            if (ec_dec_bit_logp(ec, 1)) break;
            used += 8;
            bb -= 8;
        }
        used -= al[j];
        if (ri > 0) {
            int32_t nri = celt_log2_count[j - st];
            omega += ri - nri;
            ri = nri;
        }
        al[j] = bb >= c8 ? c8 : 0;
        used += al[j];
        nc--;
    }
    /* step 9: stereo parameters */
    int I = 0;
    if (ri > 0) I = st + (int)ec_dec_uint(ec, (uint32_t)(nc + 1 - st));
    if (I <= st) {
        omega += rd;
        rd = 0;
    }
    f->dual = rd > 0 ? ec_dec_bit_logp(ec, 1) : 0;
    f->intensity = I;
    f->nc = nc;
    /* step 10: the rest */
    {
        int32_t left = omega - used;
        int de = celt_edge[nc] - celt_edge[st];
        int32_t per = celt_floordiv(left, de);
        for (int j = st; j < nc; j++) al[j] += per * celt_width[j];
        left -= per * de;
        for (int j = st; j < nc && left > 0; j++) {
            int t = left < celt_width[j] ? left : celt_width[j];
            al[j] += t;
            left -= t;
        }
    }
    /* step 11: fine bits */
    int32_t chi0 = 0;
    for (int j = st; j < nc; j++) {
        int n = celt_width[j] << LM;
        int32_t chi, phi;
        int prio;
        al[j] += chi0;
        if (n > 1) {
            chi = al[j] - f->cap[j];
            if (chi < 0) chi = 0;
            al[j] -= chi;
            int32_t eta = C * n + (C == 2 && n > 2 && !f->dual && j < I);
            int32_t lam = eta * (celt_log2_width[j] + 8 * LM);
            int32_t om = (lam >> 1) - 21 * eta;
            if (n == 2) om += 2 * eta;
            if (al[j] + om < 16 * eta) om += lam >> 2;
            else if (al[j] + om < 24 * eta) om += lam >> 3;
            phi = (al[j] + om + 4 * eta) / (8 * eta);
            if (phi < 0) phi = 0;
            if (C * phi > (al[j] >> 3)) phi = (al[j] >> 3) / C;
            if (phi > 8) phi = 8;
            prio = 8 * eta * phi >= al[j] + om;
            al[j] -= c8 * phi;
        } else {
            chi = al[j] - c8;
            if (chi < 0) chi = 0;
            al[j] -= chi;
            phi = 0;
            prio = 1;
        }
        if (chi > 0) {
            int32_t e = chi / c8;
            if (e > 8 - phi) e = 8 - phi;
            phi += e;
            prio = c8 * e >= chi - chi0;
            chi -= c8 * e;
        }
        chi0 = chi;
        f->fine[j] = (uint8_t)phi;
        f->prio[j] = (uint8_t)prio;
    }
    f->balance = chi0;
    /* step 12 */
    for (int j = nc; j < en; j++) {
        int32_t phi = (al[j] >> 3) / C;
        f->fine[j] = (uint8_t)phi;
        f->prio[j] = phi < 1;
        al[j] = 0;
    }
}
