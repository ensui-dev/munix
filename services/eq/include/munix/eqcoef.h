/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * EQ coefficients on core A (M12a): a band (type, centre / corner frequency, gain, Q) at a sample rate becomes a
 * biquad in Q3.28 for munix/peq.h. The formulas are the peaking and shelving filters of the Audio EQ Cookbook
 * (R. Bristow-Johnson; published as a W3C Working Group Note); the arithmetic is fixed point (core A has no FPU
 * and links no libgcc float helpers): sine and cosine by Taylor series after an octant reduction, 10^x by 2^x with a
 * Taylor series of e^y, all in 64-bit integers. Host-tested against the same formulas in floating point.
 */
#ifndef MUNIX_EQCOEF_H
#define MUNIX_EQCOEF_H

#include <stdint.h>
#include "munix/peq.h"

enum eq_type { EQ_PEAK = 0, EQ_LOWSHELF = 1, EQ_HIGHSHELF = 2 };

struct eq_band {
    uint8_t type;                       /* enum eq_type */
    uint32_t f0;                        /* Hz, below fs / 2 */
    int16_t gain_db10;                  /* gain in 0.1 dB, -120 .. +120 */
    uint16_t q100;                      /* Q x 100 (peaking), 10 .. 2000; shelves use slope 1 */
};

#define EQ_GAIN_MAX 120                 /* +-12 dB: keeps |c| < 8 and their sum < 19 (munix/peq.h) */

/* 0 = ok, -1 = a parameter out of range (or so close to half a high rate that the filter would not be stable) */
int eq_coef(const struct eq_band *b, uint32_t fs, struct peq_coef *out);
/* the preamp for a gain in 0.1 dB (<= 0), Q3.28 */
int32_t eq_preamp(int16_t gain_db10);
/* the factor (Q3.28, <= 1) that keeps a full-scale sine of any frequency from 20 Hz to 20 kHz within full scale after
   the bands together: 1 / the peak of their responses' product, within 0.2 dB (tools/tests/test_peq_host.py).
   Neighbouring boosts add up, so it can be less than the largest boost asks for (M-042). The bands must be ones
   eq_coef() takes at fs. */
int32_t eq_room(const struct eq_band *b, unsigned n, uint32_t fs);

#endif
