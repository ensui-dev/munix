/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Parametric EQ on core B: munix/peq.h (the filter; peq_stage.c makes it a DSP stage). */
#include "munix/peq.h"

void peq_reset(struct peq *q)
{
    for (unsigned c = 0; c < 2u; c++)
        for (unsigned b = 0; b < PEQ_BANDS; b++)
            for (unsigned k = 0; k < 4u; k++)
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
 * one rounding shift and the saturation test. The stride is a constant (two copies, mono and stereo) and the loop runs
 * to an end pointer, and the state pointer waits on the stack, so the five coefficients, the four state words, the
 * two pointers and the accumulator fit in the core's registers: no stack access inside the loop. */
#if defined(__arm__) && defined(__GNUC__) && !defined(__clang__)
#define PEQ_HOT __attribute__((optimize("O2")))
#else
#define PEQ_HOT
#endif
static inline __attribute__((always_inline)) void band_loop(const struct peq_coef *k, int32_t *stp, int32_t *p,
                                                            uint32_t n, const unsigned step)
{
    const int32_t b0 = k->b0, b1 = k->b1, b2 = k->b2, na1 = -k->a1, na2 = -k->a2;
    int32_t x1 = stp[0], x2 = stp[1], y1 = stp[2], y2 = stp[3];
    int32_t *volatile st_out = stp;             /* on the stack during the loop: its register goes to the filter */
    for (int32_t *end = p + n * step; p != end; p += step) {
        int32_t x = *p;
        int64_t acc = (int64_t)b0 * x + (int64_t)b1 * x1 + (int64_t)b2 * x2 + (int64_t)na1 * y1 + (int64_t)na2 * y2
                      + (1 << 27);
        int32_t hi = (int32_t)(acc >> 32);
        int32_t y;
        if (hi >= (1 << 27) || hi < -(1 << 27))  /* |acc >> 28| beyond 32 bits: saturate */
            y = hi < 0 ? INT32_MIN : INT32_MAX;
        else
            y = (int32_t)(acc >> 28);
        x2 = x1; x1 = x;
        y2 = y1; y1 = y;
        *p = y;
    }
    stp = st_out;
    stp[0] = x1; stp[1] = x2; stp[2] = y1; stp[3] = y2;
}

static PEQ_HOT void band_run1(const struct peq_coef *k, int32_t *stp, int32_t *p, uint32_t n)
{
    band_loop(k, stp, p, n, 1u);
}

static PEQ_HOT void band_run2(const struct peq_coef *k, int32_t *stp, int32_t *p, uint32_t n)
{
    band_loop(k, stp, p, n, 2u);
}

void peq_run(struct peq *q, int32_t *s, uint32_t n, unsigned ch)
{
    if (!peq_active(q) || ch < 1u || ch > 2u)
        return;
    uint32_t nb = q->nbands < PEQ_BANDS ? q->nbands : PEQ_BANDS;
    if (q->pre != PEQ_ONE) {
        const int64_t pre = q->pre;
        for (uint32_t i = 0; i < n * ch; i++)
            s[i] = sat32((s[i] * pre + (1 << 27)) >> 28);
    }
    for (unsigned c = 0; c < ch; c++)
        for (uint32_t b = 0; b < nb; b++)
            (ch == 2u ? band_run2 : band_run1)(&q->c[b], q->st[c][b], s + c, n);
}
