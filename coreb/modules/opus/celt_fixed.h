/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Fixed-point helpers of the CELT decoder (celt_dec.h). Integer only: the Cortex-M3 has 32 x 32 -> 64 multiplies
 * (SMULL / SMLAL, 3-7 cycles) and no FPU, so the signal path keeps 32-bit values and takes 64-bit products.
 *
 * Q formats used across the decoder:
 *   Q30  gains, cos/sin, window, twiddles (1.0 = 2^30)
 *   Q26  band shapes, the fold memory and fold sources (range +-32: a fold value is at most sqrt(176) * sqrt(2))
 *   Q24  band energies in log2 units (range +-128)
 *   Q11  time-domain samples before the 16-bit output (1 LSB = 2^11; held within [-2^30, 2^30))
 * Right shifts of negative values are arithmetic (floor), as GCC and Clang define them.
 */
#ifndef MUNIX_CELT_FIXED_H
#define MUNIX_CELT_FIXED_H

#include <stdint.h>

#define CELT_Q30_ONE (1 << 30)
#define CELT_Q26_ONE (1 << 26)

_Static_assert((-3 >> 1) == -2, "arithmetic right shift needed");

/* The module is built -Os; the loops that carry the decoder's time are built -O2, as flac.c does */
#if defined(__GNUC__) && !defined(__clang__)
#define CELT_HOT __attribute__((optimize("O2")))
#else
#define CELT_HOT
#endif

static inline int32_t celt_sat32(int64_t v)
{
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* Q11 time samples are held within [-2^30, 2^30) (+-524288 LSB): SSAT #31, and the sum of two always fits */
#define CELT_TIME_MAX ((1 << 30) - 1)
#if defined(__ARM_FEATURE_SAT) && defined(__GNUC__)
static inline int32_t celt_sat_time(int32_t v) { return __builtin_arm_ssat(v, 31); }
static inline int32_t celt_sat16(int32_t v) { return __builtin_arm_ssat(v, 16); }
#else
static inline int32_t celt_sat_time(int32_t v)
{
    return v > CELT_TIME_MAX ? CELT_TIME_MAX : v < -CELT_TIME_MAX - 1 ? -CELT_TIME_MAX - 1 : v;
}
static inline int32_t celt_sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
#endif
static inline int32_t celt_sat_time64(int64_t v)
{
    return v > CELT_TIME_MAX ? CELT_TIME_MAX : v < -CELT_TIME_MAX - 1 ? -CELT_TIME_MAX - 1 : (int32_t)v;
}

static inline int32_t celt_clamp(int32_t v, int32_t lim)
{
    return v > lim ? lim : v < -lim ? -lim : v;
}

/* a * b / 2^sh, rounded (sh 1 .. 62); the result must fit (callers keep it in range) */
static inline int32_t celt_mulr(int32_t a, int32_t b, int sh)
{
    return (int32_t)(((int64_t)a * b + ((int64_t)1 << (sh - 1))) >> sh);
}

static inline int32_t celt_mul30(int32_t a, int32_t b) { return celt_mulr(a, b, 30); }

static inline int celt_imin(int a, int b) { return a < b ? a : b; }
static inline int celt_imax(int a, int b) { return a > b ? a : b; }

/* the floor of a / b for b > 0 (opus_celt.md's floor, also for negative a) */
static inline int celt_floordiv(int a, int b)
{
    int q = a / b;
    return (a % b != 0 && a < 0) ? q - 1 : q;
}

/* opus_celt.md B3: the noise generator */
static inline uint32_t celt_lcg(uint32_t s) { return 1664525u * s + 1013904223u; }

/* 2^x for x in Q24: the mantissa in Q30 (2^30 .. 2^31 - 1) and *e = floor(x) */
int32_t celt_exp2(int32_t x_q24, int *e);
/* 1 / sqrt(v) = m * 2^-sh for v > 0: m in (2^30, 2^31] (returned), sh in 31 .. 62 */
uint32_t celt_rsqrt(uint64_t v, int *sh);
/* scales v[0 .. n) (any integer scale) to Euclidean norm g (Q30), result in Q26; an all-zero v stays zero */
void celt_renorm(int32_t *v, int n, int32_t g_q30);
/* cos and sin of theta in [0, pi/4] (Q30), Q30 */
void celt_sincos(int32_t theta_q30, int32_t *c, int32_t *s);
/* floor(sqrt(v)) */
uint32_t celt_isqrt(uint32_t v);

#endif
