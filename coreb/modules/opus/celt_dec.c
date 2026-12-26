/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The CELT frame decoder: celt_dec.h. The frame's flags and budgets (opus_celt.md F, F1), the energies (E1-E5), then
 * the allocation (celt_alloc.c), the band shapes (celt_bands.c), and the synthesis: denormalisation (D1), the
 * inverse MDCT (celt_mdct.c), the post-filter (S2) and de-emphasis (S3).
 *
 * The IMDCT takes the spectrum in block floating point: one exponent per frame and channel, from the band energies
 * (log2 |X| <= max_i ceil(E_i + mu_i/16) + log2 of the energy sum), chosen so that |X| sqrt(n/2), which bounds
 * every FFT value (Cauchy-Schwarz on each partial DFT), stays below 2^28. Quiet frames thus keep more fraction
 * bits; the time-domain path is Q11 from the IMDCT's output on.
 */
#include "celt_dec.h"
#include "celt_fixed.h"
#include "celt_int.h"
#include "celt_tables_gen.h"
#include "opus_packet.h"

#define Q24(x) ((int32_t)((x) * (1 << 24)))
#define DEEMPH_Q15 27853                         /* 0.8500061035 (§ 4.3.7.2) */

/* Scratch, by lifetime:
   - norm: the normalised spectrum (B1, D2), then in place the spectrum (D1: the bins above M edge_end are not stored,
     the IMDCT reads them as zero); with one coded channel and two out, the IMDCT's raw output waits there between
     the two channels (the spectrum is used up by then);
   - work: B1's fold memory; then, in the synthesis, one channel's time line [post-filter history copy | the frame
     | the next overlap tail], whose first CELT_PF_HIST words are also the FFT's buffer while the IMDCT writes the
     frame (the history is copied in after it). */
#define LINE (CELT_PF_HIST + CELT_MAX_N + CELT_OVERLAP)
static union {
    int32_t ch[2][CELT_MAX_BINS];
    int32_t flat[2 * CELT_MAX_BINS];
} norm;
static union {
    int32_t fold[2][CELT_MAX_BINS];
    int32_t line[LINE];
} work;
_Static_assert(2 * CELT_MAX_BINS >= CELT_MAX_N + CELT_OVERLAP, "the parked IMDCT output fits norm");
_Static_assert(CELT_PF_HIST >= CELT_MAX_N, "the FFT (n/2 complex) fits the line's history part");

void celt_reset(struct celt_decoder *d)
{
    uint8_t *p = (uint8_t *)d;
    for (uint32_t i = 0; i < sizeof *d; i++) p[i] = 0;
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < CELT_NBANDS; i++) d->hist1[c][i] = d->hist2[c][i] = Q24(-28);
    d->pf_old.period = d->pf_cur.period = 15;
    d->phase_inversion = 1;
}

/* ---- E1 --------------------------------------------------------------------------------------------------- */

static int laplace(struct ec_dec *ec, unsigned f0, unsigned dec)
{
    unsigned fs = ec_decode_bin(ec, 15);
    if (fs < f0) {
        ec_dec_update(ec, 0, f0, 32768);
        return 0;
    }
    unsigned lo = f0, g = (((32736u - f0) * (16384u - dec)) >> 15) + 1u;
    int k = 1;
    while (g > 1u) {
        if (fs < lo + 2u * g) {
            int neg = fs < lo + g;
            unsigned fl = neg ? lo : lo + g, fh = fl + g;
            ec_dec_update(ec, fl, fh > 32768u ? 32768u : fh, 32768);
            return neg ? -k : k;
        }
        lo += 2u * g;
        k++;
        g = (((2u * g - 2u) * dec) >> 15) + 1u;
    }
    unsigned off = fs - lo, m = off >> 1;        /* the tail of frequency 1: reached directly */
    int neg = !(off & 1u);
    unsigned fl = lo + 2u * m + (neg ? 0u : 1u);
    ec_dec_update(ec, fl, fl + 1u, 32768);
    k += (int)m;
    return neg ? -k : k;
}

/* ---- synthesis ------------------------------------------------------------------------------------------- */

/* a band amplitude 2^(E + mu/16), exponent capped at 32 (E4): mantissa Q30, exponent */
static int32_t band_amp(int32_t e_q24, int band, int *ex)
{
    int64_t x = (int64_t)e_q24 + ((int32_t)celt_band_mean[band] << 20);
    if (x > Q24(32)) x = Q24(32);
    if (x < Q24(-64)) x = Q24(-64);
    return celt_exp2((int32_t)x, ex);
}

/* the exponent s of the spectrum (units of 2^-s LSB) for these channels' energies and blocks of n bins */
static int spectrum_shift(const struct celt_frame *f, int c0, int c1, int n)
{
    int em = -1000;
    for (int c = c0; c <= c1; c++)
        for (int i = f->start; i < f->end; i++) {
            int64_t x = (int64_t)f->E[c][i] + ((int32_t)celt_band_mean[i] << 20);
            if (x > Q24(32)) x = Q24(32);
            int e = (int)((x + (1 << 24) - 1) >> 24);
            if (e > em) em = e;
        }
    if (em == -1000) return 28;
    uint32_t tot = 21;
    for (int c = c0; c <= c1; c++)
        for (int i = f->start; i < f->end; i++) {
            int64_t x = (int64_t)f->E[c][i] + ((int32_t)celt_band_mean[i] << 20);
            if (x > Q24(32)) x = Q24(32);
            int d = 2 * (em - (int)((x + (1 << 24) - 1) >> 24));
            if (d < 17) tot += 65536u >> d;
        }
    int half = (ec_ilog(tot) - 16 + 1) >> 1;
    int lgn = n == 120 ? 3 : n == 960 ? 5 : 4;   /* ceil(log2 sqrt(n/2)) */
    int s = 28 - (em + half + lgn);
    return s < -19 ? -19 : s > 60 ? 60 : s;
}

/* D1 for channel c: its shapes X into out (in place when out = X), scale 2^s. mode 0 writes the spectrum, 1 writes
   half of it, 2 adds half of it (1 then 2: the mean of two channels, in place in channel 0's array) */
CELT_HOT static void denormalise(const struct celt_frame *f, int c, int s, const int32_t *X, int32_t *out, int mode)
{
    const int M = f->M, half = mode != 0;
    for (int k = 0; k < M * celt_edge[f->start]; k++)
        if (mode != 2) out[k] = 0;
    for (int i = f->start; i < f->end; i++) {
        int e;
        int32_t m = band_amp(f->E[c][i], i, &e);
        int sh = 56 - e - s + half;              /* Q26 x Q30 -> 2^-s */
        int lo = M * celt_edge[i], hi = M * celt_edge[i + 1];
        if (sh > 62) {
            if (mode != 2)
                for (int k = lo; k < hi; k++) out[k] = 0;
            continue;
        }
        if (sh >= 33 && mode != 2) {            /* the usual case: the high word, then a 32-bit shift (exact) */
            const int32_t r = 1 << (sh - 33), s2 = sh - 32;
            for (int k = lo; k < hi; k++) out[k] = ((int32_t)(((int64_t)X[k] * m) >> 32) + r) >> s2;
            continue;
        }
        if (sh < 1) sh = 1;                      /* not reached: s keeps sh >= 28 */
        int64_t rnd = (int64_t)1 << (sh - 1);
        for (int k = lo; k < hi; k++) {
            int32_t v = celt_sat32(((int64_t)X[k] * m + rnd) >> sh);
            out[k] = mode == 2 ? celt_sat32((int64_t)out[k] + v) : v;
        }
    }
}

/* S2's tap sum G (g0 p[0] + g1 (p[1] + p[-1]) + g2 (p[2] + p[-2])), rounded: below 0.75 2^30 in modulus (G <= 3/4,
   g0 + 2 g1 + 2 g2 <= 1); the samples are within [-2^30, 2^30), so each pair sum fits 32 bits */
CELT_HOT static inline int32_t pf_taps(const int32_t *p, const int32_t *c)
{
    int64_t t = (int64_t)c[0] * p[0] + (int64_t)c[1] * (p[1] + p[-1]) + (int64_t)c[2] * (p[2] + p[-2]) + (1 << 29);
    return (int32_t)(t >> 30);
}

/* S2 over samples [from, to) of y (y[-1024 ..] is history), fading from set a to set b over the first 120:
   (1 - w) T_a + w T_b = T_a + w (T_b - T_a) */
CELT_HOT static void comb(int32_t *y, int from, int to, const struct celt_pf_set *a, const struct celt_pf_set *b, int fade)
{
    int az = !a->c[0] && !a->c[1] && !a->c[2], bz = !b->c[0] && !b->c[1] && !b->c[2];
    if (bz && (az || !fade)) return;
    if (!fade) {                                 /* the steady part: one set, two taps (tapsets 1 and 2) or three */
        const int32_t *p = y - b->period, c0 = b->c[0], c1 = b->c[1], c2 = b->c[2];
        /* two samples a pass, the taps sliding in registers (the period is at least 15: no tap reads the pair) */
        int n = from;
        if (!c2)
            for (; n + 1 < to; n += 2) {
                int32_t a = p[n - 1], b = p[n], c = p[n + 1], e = p[n + 2];
                int64_t t0 = (int64_t)c0 * b + (int64_t)c1 * (a + c) + (1 << 29);
                int64_t t1 = (int64_t)c0 * c + (int64_t)c1 * (b + e) + (1 << 29);
                y[n] = celt_sat_time(y[n] + (int32_t)(t0 >> 30));
                y[n + 1] = celt_sat_time(y[n + 1] + (int32_t)(t1 >> 30));
            }
        else
            for (; n + 1 < to; n += 2) {
                int32_t a = p[n - 2], b = p[n - 1], c = p[n], e = p[n + 1], g = p[n + 2], h = p[n + 3];
                int64_t t0 = (int64_t)c0 * c + (int64_t)c1 * (b + e) + (int64_t)c2 * (a + g) + (1 << 29);
                int64_t t1 = (int64_t)c0 * e + (int64_t)c1 * (c + g) + (int64_t)c2 * (b + h) + (1 << 29);
                y[n] = celt_sat_time(y[n] + (int32_t)(t0 >> 30));
                y[n + 1] = celt_sat_time(y[n + 1] + (int32_t)(t1 >> 30));
            }
        for (; n < to; n++) y[n] = celt_sat_time(y[n] + pf_taps(p + n, b->c));
        return;
    }
    for (int n = from; n < to; n++) {
        int32_t ta = az ? 0 : pf_taps(y + n - a->period, a->c), tb = bz ? 0 : pf_taps(y + n - b->period, b->c);
        int32_t term = ta + (int32_t)(((int64_t)(tb - ta) * celt_window_sq[n - from] + (1 << 29)) >> 30);
        y[n] = celt_sat_time(y[n] + term);
    }
}

static void pf_set_of(const struct celt_frame *f, struct celt_pf_set *s)
{
    s->period = 15;
    s->c[0] = s->c[1] = s->c[2] = 0;
    if (!f->pf_on) return;
    s->period = f->pf_period;
    for (int k = 0; k < 3; k++) s->c[k] = 3 * (f->pf_gain + 1) * celt_pf_taps[f->pf_tapset][k] * (1 << 13);
}

/* channel ch from the frame's IMDCT output at y = work.line + CELT_PF_HIST: the overlap-add, the post-filter over the
   channel's history (copied in front), de-emphasis, the 16-bit output; then the history back */
CELT_HOT static void output_channel(struct celt_decoder *d, int ch, int N, int lm, const struct celt_pf_set *pnew,
                           int16_t *pcm, int och)
{
    int32_t *line = work.line, *y = line + CELT_PF_HIST;
    /* the history the post-filter reads (back to the longest period in use + 2), and at least the part that stays
       history after this frame (the copy back below) */
    int need = N < CELT_PF_HIST ? CELT_PF_HIST - N : 0;
    const struct celt_pf_set *sets[3] = {&d->pf_old, &d->pf_cur, pnew};
    for (int k = 0; k < 3; k++)
        if ((sets[k]->c[0] | sets[k]->c[1] | sets[k]->c[2]) && sets[k]->period + 2 > need) need = sets[k]->period + 2;
    __builtin_memcpy(y - need, d->pf_buf[ch] + CELT_PF_HIST - need, (uint32_t)need * sizeof(int32_t));
    for (int t = 0; t < CELT_OVERLAP; t++) {
        y[t] = celt_sat_time(y[t] + d->overlap[ch][t]);
        d->overlap[ch][t] = y[N + t];
    }
    comb(y, 0, CELT_OVERLAP, &d->pf_old, &d->pf_cur, 1);
    if (lm > 0) {
        comb(y, CELT_OVERLAP, 2 * CELT_OVERLAP, &d->pf_cur, pnew, 1);
        comb(y, 2 * CELT_OVERLAP, N, pnew, pnew, 0);
    }
    int32_t mem = d->deemph[ch];
    for (int t = 0; t < N; t++) {
        /* 0.85 mem rounded, (DEEMPH mem + 2^14) >> 15, as the high word of (2 mem) (DEEMPH 2^16) plus the low
           word's top bit (exact: |2 mem| < 2^31) */
        int64_t q = (int64_t)(int32_t)((uint32_t)mem << 1) * (DEEMPH_Q15 << 16);
        mem = celt_sat_time(y[t] + (int32_t)(q >> 32) + (int32_t)((uint32_t)q >> 31));
        int32_t v = (mem + (1 << 10)) >> 11;
        pcm[t * och + ch] = (int16_t)celt_sat16(v);
    }
    d->deemph[ch] = mem;
    __builtin_memcpy(d->pf_buf[ch], line + N, sizeof d->pf_buf[ch]);
}

/* the inverse MDCT of spec (all blocks; bins from nz up are zero) into the line's frame part */
static void inverse_transform(const struct celt_frame *f, const int32_t *spec, int nz, int s)
{
    const int N = 120 * f->M;
    int32_t *y = work.line + CELT_PF_HIST;
    if (f->silent) {
        for (int t = 0; t < N + CELT_OVERLAP; t++) y[t] = 0;
        return;
    }
    if (f->B > 1)
        for (int b = 0; b < f->B; b++) celt_imdct_add(spec + b, f->B, 120, nz - b, s, y + 120 * b, work.line, b > 0);
    else
        celt_imdct_add(spec, 1, N, nz, s, y, work.line, 0);
}

static void synthesise(struct celt_decoder *d, struct celt_frame *f, int16_t *pcm, int och)
{
    const int N = 120 * f->M, n = f->B > 1 ? 120 : N, nz = f->M * celt_edge[f->end];
    struct celt_pf_set pnew;
    pf_set_of(f, &pnew);
    if (f->C == 2 && och == 2) {
        for (int c = 0; c < 2; c++) {
            int s = spectrum_shift(f, c, c, n);
            if (!f->silent) denormalise(f, c, s, norm.ch[c], norm.ch[c], 0);
            inverse_transform(f, norm.ch[c], nz, s);
            output_channel(d, c, N, f->lm, &pnew, pcm, och);
        }
    } else {
        int s = spectrum_shift(f, 0, f->C - 1, n);
        if (!f->silent) {
            denormalise(f, 0, s, norm.ch[0], norm.ch[0], f->C == 2);
            if (f->C == 2) denormalise(f, 1, s, norm.ch[1], norm.ch[0], 2);
        }
        inverse_transform(f, norm.ch[0], nz, s);
        int32_t *y = work.line + CELT_PF_HIST;
        if (och == 2)
            for (int t = 0; t < N + CELT_OVERLAP; t++) norm.flat[t] = y[t];
        for (int c = 0; c < och; c++) {
            if (c)
                for (int t = 0; t < N + CELT_OVERLAP; t++) y[t] = norm.flat[t];
            output_channel(d, c, N, f->lm, &pnew, pcm, och);
        }
    }
    d->pf_old = d->pf_cur;
    d->pf_cur = pnew;
    if (f->lm > 0) d->pf_old = pnew;
}

/* ---- the frame ------------------------------------------------------------------------------------------- */

int celt_decode_frame(struct celt_decoder *d, struct ec_dec *ec, uint32_t nbytes, int lm, int channels, int start,
                      int end, int16_t *pcm, int out_channels)
{
    if (lm < 0 || lm > 3 || channels < 1 || channels > 2 || out_channels < 1 || out_channels > 2 || start < 0 ||
        end > CELT_NBANDS || start >= end || nbytes > 1275u)
        return -1;
    struct celt_frame fr, *f = &fr;
    __builtin_memset(f, 0, sizeof fr);
    f->ec = ec;
    f->T = (int32_t)nbytes * 8;
    f->lm = lm;
    f->M = 1 << lm;
    f->C = channels;
    f->start = start;
    f->end = end;
    f->phase_inv = d->phase_inversion;
    const int C = channels, T = f->T;

    /* E5 step 1 */
    if (C == 1)
        for (int i = 0; i < CELT_NBANDS; i++)
            if (d->energy[1][i] > d->energy[0][i]) d->energy[0][i] = d->energy[1][i];

    /* F step 1: silence */
    int tell = ec_tell(ec);
    if (tell >= T) f->silent = 1;
    else if (tell == 1) f->silent = ec_dec_bit_logp(ec, 15);
    /* F step 2: post-filter */
    if (start == 0 && celt_tell(f) + 16 <= T && ec_dec_bit_logp(ec, 1)) {
        int oct = (int)ec_dec_uint(ec, 6);
        f->pf_period = (16 << oct) + (int)ec_dec_bits(ec, 4u + (unsigned)oct) - 1;
        f->pf_gain = (int)ec_dec_bits(ec, 3);
        f->pf_tapset = celt_tell(f) + 2 <= T ? ec_dec_icdf(ec, celt_icdf_tapset, 2) : 0;
        f->pf_on = 1;
    }
    /* F steps 3, 4 */
    f->transient = lm > 0 && celt_tell(f) + 3 <= T ? ec_dec_bit_logp(ec, 3) : 0;
    f->intra = celt_tell(f) + 3 <= T ? ec_dec_bit_logp(ec, 3) : 0;
    f->B = f->transient ? f->M : 1;

    /* F step 5: coarse energy (E2) */
    {
        int64_t p[2] = {0, 0};
        const int32_t alpha = f->intra ? 0 : celt_alpha[lm], beta = f->intra ? 4915 : celt_beta[lm];
        for (int i = start; i < end; i++)
            for (int c = 0; c < C; c++) {
                int r = T - celt_tell(f), v;
                if (r >= 15) {
                    const uint8_t *pm = celt_energy_model[lm][f->intra][i < 20 ? i : 20];
                    v = laplace(ec, (unsigned)pm[0] << 7, (unsigned)pm[1] << 6);
                } else if (r >= 2) {
                    int s = ec_dec_icdf(ec, celt_icdf_tapset, 2);
                    v = s == 0 ? 0 : s == 1 ? -1 : 1;
                } else if (r >= 1) {
                    v = -ec_dec_bit_logp(ec, 1);
                } else {
                    v = -1;
                }
                int32_t eh = d->energy[c][i] < Q24(-9) ? Q24(-9) : d->energy[c][i];
                int64_t e = (((int64_t)alpha * eh) >> 15) + p[c] + (int64_t)v * (1 << 24);
                f->E[c][i] = e < Q24(-28) ? Q24(-28) : e > Q24(96) ? Q24(96) : (int32_t)e;
                p[c] += (int64_t)(32768 - beta) * v * 512;
            }
    }
    /* F step 6: TF (F1) */
    {
        const int lp0 = f->transient ? 2 : 4, lp1 = f->transient ? 4 : 5;
        const int rsv = lm > 0 && celt_tell(f) + lp0 + 1 <= T;
        int cur = 0, any = 0;
        uint8_t raw[CELT_NBANDS];
        for (int i = start; i < end; i++) {
            int lp = i == start ? lp0 : lp1;
            if (celt_tell(f) + lp <= T - rsv) cur ^= ec_dec_bit_logp(ec, (unsigned)lp);
            raw[i] = (uint8_t)cur;
            any |= cur;
        }
        int sel = 0;
        if (rsv && celt_tf_table[lm][f->transient][0][any] != celt_tf_table[lm][f->transient][1][any])
            sel = ec_dec_bit_logp(ec, 1);
        for (int i = start; i < end; i++) f->tf[i] = celt_tf_table[lm][f->transient][sel][raw[i]];
    }
    /* F step 7: spread */
    f->spread = celt_tell(f) + 4 <= T ? ec_dec_icdf(ec, celt_icdf_spread, 5) : 2;
    /* F step 8: band boosts */
    celt_caps(f);
    int32_t T8 = 8 * T;
    {
        int logp = 6;
        for (int i = start; i < end; i++) {
            int n = celt_width[i] << lm, lp = logp;
            int32_t quanta = celt_imin(8 * C * n, celt_imax(48, C * n)), boost = 0;
            while (celt_tell8(f) + 8 * lp < T8 && boost < f->cap[i]) {
                if (!ec_dec_bit_logp(ec, (unsigned)lp)) break;
                boost += quanta;
                T8 -= quanta;
                lp = 1;
            }
            f->boost[i] = boost;
            if (boost > 0 && logp > 2) logp--;
        }
    }
    /* F step 9: trim */
    f->trim = celt_tell8(f) + 48 <= T8 ? ec_dec_icdf(ec, celt_icdf_trim, 7) : 5;
    /* F step 10: the budget, the anti-collapse reserve, the allocation */
    int32_t omega = 8 * T - celt_tell8(f) - 1;
    f->ac_rsv = f->transient && lm >= 2 && omega >= 8 * (lm + 2) ? 8 : 0;
    omega -= f->ac_rsv;
    celt_allocate(f, omega);
    /* F step 11: fine energy (E3), then the band shapes (B1) */
    for (int i = start; i < end; i++)
        if (f->fine[i])
            for (int c = 0; c < C; c++) {
                int32_t q = (int32_t)ec_dec_bits(ec, f->fine[i]);
                f->E[c][i] += ((2 * q + 1) << (23 - f->fine[i])) - (1 << 23);
            }
    f->seed = d->prev_range;
    celt_decode_bands(f, norm.ch, work.fold);
    /* F step 12: anti-collapse */
    if (f->ac_rsv) f->ac_on = (int)ec_dec_bits(ec, 1);
    /* F step 13: final fine energy (E3) */
    {
        int left = T - celt_tell(f);
        for (int pr = 0; pr < 2; pr++)
            for (int i = start; i < end && left >= C; i++)
                if (f->fine[i] < 8 && f->prio[i] == pr) {
                    for (int c = 0; c < C; c++) {
                        int32_t q = (int32_t)ec_dec_bits(ec, 1);
                        f->E[c][i] += (2 * q - 1) * (1 << (22 - f->fine[i]));
                    }
                    left -= C;
                }
    }
    if (f->ac_on) celt_anti_collapse(f, norm.ch, (const int32_t (*)[CELT_NBANDS])d->hist1,
                                     (const int32_t (*)[CELT_NBANDS])d->hist2);
    if (f->silent)                               /* E5 step 2 */
        for (int c = 0; c < C; c++)
            for (int i = 0; i < CELT_NBANDS; i++) f->E[c][i] = Q24(-28);

    synthesise(d, f, pcm, out_channels);

    /* E5 step 3 */
    if (C == 1)
        for (int i = 0; i < CELT_NBANDS; i++) f->E[1][i] = f->E[0][i];
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < CELT_NBANDS; i++) {
            if (i < start || i >= end) {
                d->energy[c][i] = 0;
                d->hist1[c][i] = d->hist2[c][i] = Q24(-28);
                continue;
            }
            if (!f->transient) {
                d->hist2[c][i] = d->hist1[c][i];
                d->hist1[c][i] = f->E[c][i];
            } else if (f->E[c][i] < d->hist1[c][i]) {
                d->hist1[c][i] = f->E[c][i];
            }
            d->energy[c][i] = f->E[c][i];
        }
    d->prev_range = ec->rng;
    return 0;
}

int celt_decode_packet(struct celt_decoder *d, const uint8_t *pkt, uint32_t len, int16_t *pcm, int out_channels,
                       uint32_t *final_range)
{
    struct opus_packet pk;
    if (opus_packet_parse(pkt, len, len, &pk)) return -1;
    if (pk.mode != OPUS_MODE_CELT) return -2;
    static const uint8_t end_of[5] = {13, 17, 17, 19, 21};
    int lm = 0;
    while ((120 << lm) < pk.frame_samples) lm++;
    const int N = pk.frame_samples;
    uint32_t rng = 0;
    for (int k = 0; k < pk.nframes; k++) {
        struct ec_dec ec;
        ec_dec_init(&ec, pkt + pk.off[k], pk.len[k]);
        if (celt_decode_frame(d, &ec, pk.len[k], lm, pk.stereo + 1, 0, end_of[pk.bandwidth], pcm + k * N * out_channels,
                              out_channels))
            return -1;
        rng = ec.rng;
    }
    *final_range = rng;
    return pk.nframes * N;
}
