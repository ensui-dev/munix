/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Parametric EQ on core B (M12a; specs architecture.md § 7.4, services.md § 10): a preamp and up to PEQ_BANDS
 * cascaded biquads per channel, run on each decoded block before it is packed into the PCM ring. Built as the DSP
 * stage `PEQB` (coreb/dsp/peq); its core-A half (services/eq) makes the coefficients. Direct form I, coefficients in Q3.28
 * (|c| < 8), samples as the modules produce them (32-bit, left-justified), 64-bit accumulation. Between the bands the
 * samples are at half scale (+-2^30): with gains up to +12 dB the five |coefficients| of a band add up to less than 19
 * (a shelf's |b1| comes close to 8), so a step stays below 19 * 2^58 < 2^63 whatever the music is. Each result is cut
 * to 31 bits, what is cut off goes into the next one, and it saturates at full scale. Off (no bands, unity preamp) the
 * samples pass untouched: bit-perfect.
 * Portable C: the stage and the host tests (tools/tests/test_peq_host.py) build the same file.
 */
#ifndef MUNIX_PEQ_H
#define MUNIX_PEQ_H

#include <stdint.h>
#include "munix/coreb_module.h"

#define PEQ_BANDS 10u
#define PEQ_ONE   (1 << 28)             /* 1.0 in Q3.28 */

struct peq_coef { int32_t b0, b1, b2, a1, a2; };    /* y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2 (a0 = 1) */

struct peq {
    uint32_t nbands;                    /* active bands, 0 = none */
    int32_t pre;                        /* preamp, Q3.28 (PEQ_ONE = unity) */
    struct peq_coef c[PEQ_BANDS];
    int32_t st[2][PEQ_BANDS][5];        /* per channel and band: x1, x2, y1, y2, the last step's remainder */
};

/* the stage's parameter block (COREB_R_DSP CONFIG): PEQ_PARAMS_LEN(nbands) bytes */
#define PEQ_ID FOURCC('P', 'E', 'Q', 'B')
struct peq_params {
    uint32_t nbands;                    /* 0 .. PEQ_BANDS */
    int32_t pre;                        /* Q3.28 */
    struct peq_coef c[PEQ_BANDS];       /* the first nbands are sent */
};
#define PEQ_PARAMS_LEN(n) (8u + 20u * (n))

void peq_init(struct peq *q);
void peq_reset(struct peq *q);          /* zero the filter state (after a flush or a seek) */
/* n frames of interleaved samples (ch = 1 or 2), in place */
void peq_run(struct peq *q, int32_t *s, uint32_t n, unsigned ch);
static inline int peq_active(const struct peq *q) { return q->nbands || q->pre != PEQ_ONE; }

#endif
