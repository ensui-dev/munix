/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Parametric EQ on core B: munix/peq.h (the filter; peq_stage.c makes it a DSP stage). */
#include "munix/peq.h"

void peq_reset(struct peq *q)
{
    for (unsigned c = 0; c < 2u; c++)
        for (unsigned b = 0; b < PEQ_BANDS; b++)
            for (unsigned k = 0; k < 5u; k++)
                q->st[c][b][k] = 0;
}

void peq_init(struct peq *q)
{
    q->nbands = 0;
    q->pre = PEQ_ONE;
    peq_reset(q);
}

static inline int32_t sat32(int64_t v)
{
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* One band over one channel of a block, its state and coefficients in registers: the hot path on core B (compiled
 * for speed; the rest of the stage for size). Per sample one load, one store, five multiply-accumulates into 64 bits,
 * one shift and the saturation test. What the shift cuts off goes into the next sample's sum (error feedback): the
 * rounding error is then shaped by 1 - z^-1, which takes it away where a bass band's recursion would raise it most, and
 * the filter comes to rest after the music. Two samples a round, so that the older values need no moving; the loop runs
 * to an end pointer, which keeps what it needs in the core's registers. Stereo has a copy for peaking bands, whose b1
 * and a1 are the same number: one multiplication less for the same sum (x1 - y1 fits, both are within +-HALF). */
#if defined(__arm__) && defined(__GNUC__) && !defined(__clang__)
#define PEQ_HOT __attribute__((optimize("O2")))
#else
#define PEQ_HOT
#endif
#define HALF (1 << 30)                          /* full scale inside the chain */
/* one sample: in from *at, out to it and into y2, which is y1 for the next sample; x2 likewise becomes its x1 */
#define BAND_STEP(at, x1, x2, y1, y2) do { \
        const int32_t x = (at); \
        int64_t acc = (int64_t)b2 * (x2) + (int64_t)na2 * (y2) + e; \
        acc += peak ? (int64_t)b1 * ((x1) - (y1)) : (int64_t)b1 * (x1) + (int64_t)na1 * (y1); \
        (x2) = x; \
        acc += (int64_t)b0 * x; \
        const int32_t hi = (int32_t)(acc >> 32); \
        e = (uint32_t)acc & 0x0FFFFFFFu; \
        if (hi >= (1 << 26) || hi < -(1 << 26))         /* acc >> 28 beyond +-HALF: saturate */ \
            (y2) = hi < 0 ? -HALF : HALF - 1; \
        else \
            (y2) = (int32_t)(acc >> 28); \
        (at) = (y2); \
    } while (0)
static inline __attribute__((always_inline)) void band_loop(const struct peq_coef *k, int32_t *stp, int32_t *p,
                                                            uint32_t n, const unsigned step, const int peak)
{
    const int32_t b0 = k->b0, b1 = k->b1, b2 = k->b2, na1 = -k->a1, na2 = -k->a2;
    int32_t x1 = stp[0], x2 = stp[1], y1 = stp[2], y2 = stp[3];
    uint32_t e = (uint32_t)stp[4];
    int32_t *volatile st_out = stp;             /* on the stack during the loop: its register goes to the filter */
    const uint32_t odd = n & 1u;
    for (int32_t *end = p + (n - odd) * step; p != end; p += 2u * step) {     /* two at a time: no values to move */
        BAND_STEP(p[0], x1, x2, y1, y2);
        BAND_STEP(p[step], x2, x1, y2, y1);
    }
    stp = st_out;
    if (odd) {
        BAND_STEP(p[0], x1, x2, y1, y2);
        stp[0] = x2; stp[1] = x1; stp[2] = y2; stp[3] = y1;
    } else {
        stp[0] = x1; stp[1] = x2; stp[2] = y1; stp[3] = y2;
    }
    stp[4] = (int32_t)e;
}

static PEQ_HOT void band_peak(const struct peq_coef *k, int32_t *stp, int32_t *p, uint32_t n)
{
    band_loop(k, stp, p, n, 2u, 1);
}

static PEQ_HOT void band_shelf(const struct peq_coef *k, int32_t *stp, int32_t *p, uint32_t n)
{
    band_loop(k, stp, p, n, 2u, 0);
}

/* any band, any stride, one at a time: small, for mono */
static PEQ_HOT void band_any(const struct peq_coef *k, int32_t *stp, int32_t *p, uint32_t n, uint32_t step)
{
    const int32_t b0 = k->b0, b1 = k->b1, b2 = k->b2, na1 = -k->a1, na2 = -k->a2;
    const int peak = 0;
    uint32_t e = (uint32_t)stp[4];
    for (; n; n--, p += step) {
        BAND_STEP(p[0], stp[0], stp[1], stp[2], stp[3]);
        int32_t t = stp[0]; stp[0] = stp[1]; stp[1] = t;
        t = stp[2]; stp[2] = stp[3]; stp[3] = t;
    }
    stp[4] = (int32_t)e;
}

void peq_run(struct peq *q, int32_t *s, uint32_t n, unsigned ch)
{
    if (!peq_active(q) || ch < 1u || ch > 2u)
        return;
    uint32_t nb = q->nbands < PEQ_BANDS ? q->nbands : PEQ_BANDS, all = n * ch;
    const int64_t pre = q->pre;
    if (!nb) {
        for (uint32_t i = 0; i < all; i++)
            s[i] = sat32((s[i] * pre + (1 << 27)) >> 28);
        return;
    }
    /* the chain runs at half scale: see munix/peq.h */
    if (pre != PEQ_ONE)
        for (uint32_t i = 0; i < all; i++) {
            int64_t v = (s[i] * pre + (1 << 28)) >> 29;
            s[i] = v >= HALF ? HALF - 1 : v < -HALF ? -HALF : (int32_t)v;
        }
    else
        for (uint32_t i = 0; i < all; i++) s[i] >>= 1;
    for (unsigned c = 0; c < ch; c++)
        for (uint32_t b = 0; b < nb; b++)
            if (ch == 2u && q->c[b].b1 == q->c[b].a1) band_peak(&q->c[b], q->st[c][b], s + c, n);
            else if (ch == 2u) band_shelf(&q->c[b], q->st[c][b], s + c, n);
            else band_any(&q->c[b], q->st[c][b], s + c, n, ch);
    for (uint32_t i = 0; i < all; i++) s[i] = (int32_t)((uint32_t)s[i] << 1);    /* (within +-HALF after a band) */
}
