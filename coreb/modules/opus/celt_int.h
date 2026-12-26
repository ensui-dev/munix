/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The CELT decoder's parts (celt_dec.h): the decoded frame they share, and their entry points. */
#ifndef MUNIX_CELT_INT_H
#define MUNIX_CELT_INT_H

#include <stdint.h>
#include "opus_ec.h"
#include "celt_tables.h"

#define CELT_MAX_BINS 800                        /* M edge_21 at LM = 3: the coded bins of a channel */

/* one frame as the bitstream gives it */
struct celt_frame {
    struct ec_dec *ec;
    int32_t T;                                   /* the frame's bits (8 nb) */
    int silent;                                  /* F step 1: tell reports T from then on */
    int lm, M, C, start, end;
    int B;                                       /* short blocks: M if transient, else 1 */
    int transient, intra, spread, trim;
    int pf_on, pf_period, pf_gain, pf_tapset;    /* F step 2 (pf_gain: the 3 raw bits) */
    int8_t tf[CELT_NBANDS];                      /* F1: each band's TF change */
    int32_t boost[CELT_NBANDS];                  /* o_i */
    int32_t cap[CELT_NBANDS];                    /* A2 */
    int32_t alloc[CELT_NBANDS];                  /* A3: a_i, eighth-bits */
    uint8_t fine[CELT_NBANDS], prio[CELT_NBANDS];/* A3: Phi_i, pi_i */
    int nc, intensity, dual;                     /* A3: coded bands, I, dual stereo */
    int32_t balance;                             /* A3: gamma */
    int ac_rsv, ac_on;                           /* F steps 10 and 12: the anti-collapse reserve and bit */
    int32_t E[2][CELT_NBANDS];                   /* this frame's energies, Q24 */
    uint8_t mask[2][CELT_NBANDS];                /* B3: collapse masks */
    uint32_t seed;                               /* B3: the noise generator */
    int phase_inv;                               /* apply B2's phase flag */
};

static inline int celt_tell(const struct celt_frame *f) { return f->silent ? f->T : ec_tell(f->ec); }
static inline int32_t celt_tell8(const struct celt_frame *f)
{
    return f->silent ? f->T * 8 : (int32_t)ec_tell_frac(f->ec);
}

/* A1: the cost of index q for vectors of n bins, and q_max(n) */
int celt_pvq_cost_of(int n, int q);
int celt_pvq_qmax_of(int n);
uint32_t celt_pvq_pulses(int q);

/* A2 + A3: from the budget omega (F step 10, the anti-collapse reserve already taken); reads skip, intensity and
   dual stereo */
void celt_caps(struct celt_frame *f);
void celt_allocate(struct celt_frame *f, int32_t omega);

/* B1-B4: the band shapes, into norm (unit norm per band and channel, Q26); fold is scratch */
void celt_decode_bands(struct celt_frame *f, int32_t (*norm)[CELT_MAX_BINS], int32_t (*fold)[CELT_MAX_BINS]);
/* D2 */
void celt_anti_collapse(struct celt_frame *f, int32_t (*norm)[CELT_MAX_BINS], const int32_t (*h1)[CELT_NBANDS],
                        const int32_t (*h2)[CELT_NBANDS]);

/* S1: the windowed inverse MDCT of n bins (X[k * stride], each in units of 2^-s LSB; X[i] for i >= nz reads as zero)
   into y[0 .. n + 120), Q11: y[0 .. 120) is added to if head is set (the previous short block's tail), else stored
   like the rest. n = 120, 240, 480 or 960; tmp: n words of scratch (the FFT), apart from X and y */
void celt_imdct_add(const int32_t *X, int stride, int n, int nz, int s, int32_t *y, int32_t *tmp, int head);

#endif
