/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The CELT inverse MDCT (opus_celt.md S1): celt_int.h. Our own derivation:
 *
 * S1's block output is y(u) = w(u) c(u + n - 60), u < n + 120, where c is the DCT-IV
 *     c(m) = sum_k X(k) cos(pi/n (m + 1/2)(k + 1/2))
 * extended by its symmetries c(2n - 1 - m) = -c(m) and c(m + 2n) = -c(m). So u < 60 reads c(n - 60 + u),
 * 60 <= u < n + 60 reads -c(n + 59 - u) and u >= n + 60 reads -c(u - n - 60).
 *
 * The DCT-IV of n = 2h bins is one complex FFT of h points. Pair the even bins with the odd ones from the top,
 * a(j) = X(2j) + i X(n - 1 - 2j). Splitting the sum over k into k = 2j and k = n - 1 - 2j and using
 * cos(pi (m + 1/2) - x) = (-1)^m sin x gives, for p < h,
 *     Z(p) = sum_j a(j) exp(-i pi (2p + 1/2)(2j + 1/2) / n),   c(2p) = Re Z(p),   c(n - 1 - 2p) = -Im Z(p);
 * and (2p + 1/2)(2j + 1/2) = 4pj + (p + 1/8) + (j + 1/8) splits the exponential into a twiddle on the input
 * (exp(-i pi (j + 1/8) / n)), an h-point DFT (exp(-2 pi i pj / h)) and a twiddle on the output.
 *
 * h = 60, 120, 240, 480 = 15 * 2^k: an in-place decimation-in-time FFT with radix 5, then 3 (their stage has no
 * twiddles), then 4s and a final 2; the input is gathered in digit-reversed order (celt_fft_perm) by the first
 * twiddle. Unnormalised (the sum's scale 1): the caller scales X so that every intermediate value fits (celt_dec.c).
 *
 * Cost per block of n = 960 bins, Cortex-M3: about 100 k cycles (480-point FFT 70 k, twiddles 20 k, window 10 k).
 */
#include "celt_dec.h"
#include "celt_int.h"
#include "celt_fixed.h"
#include "celt_tables_gen.h"

#define C5_1 CELT_FFT_C5_1                    /* cos(2 pi / 5) */
#define C5_2 CELT_FFT_C5_2                    /* cos(4 pi / 5) */
#define S5_1 CELT_FFT_S5_1                    /* sin(2 pi / 5) */
#define S5_2 CELT_FFT_S5_2                    /* sin(4 pi / 5) */
#define S3_1 CELT_FFT_S3_1                    /* sin(2 pi / 3) */

/* y + r, held within +-2^30 (Q11 samples) */
CELT_HOT static inline int32_t celt_sat_add(int32_t y, int64_t r)
{
    int64_t t = (int64_t)y + r;
    return (int32_t)(t > (1 << 30) ? (1 << 30) : t < -(1 << 30) ? -(1 << 30) : t);
}

CELT_HOT static inline int32_t mq(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b + (1 << 29)) >> 30); }

/* (re + i im)(c - i s) for Q30 c, s: the rounded high words of 64-bit products of 4 x and c (SMULL / SMLAL, an
   add, no shifts; truncating instead would add up coherently through the FFT). Every value multiplied here is below 2^28 (the caller's scale), so 4 x fits. */
CELT_HOT static inline void cmul_conj(int32_t *re, int32_t *im, int32_t c, int32_t s)
{
    int32_t r4 = (int32_t)((uint32_t)*re << 2), i4 = (int32_t)((uint32_t)*im << 2);
    *re = (int32_t)(((int64_t)r4 * c + (int64_t)i4 * s + 0x80000000LL) >> 32);
    *im = (int32_t)(((int64_t)i4 * c - (int64_t)r4 * s + 0x80000000LL) >> 32);
}

/* x * exp(-2 pi i j / 480) */
CELT_HOT static inline void twiddle(int32_t *re, int32_t *im, int j)
{
    cmul_conj(re, im, celt_fft_tw[2 * j], celt_fft_tw[2 * j + 1]);
}

CELT_HOT static void stage5(int32_t *d, int h)            /* the first stage: m = 1, no twiddles */
{
    for (int g = 0; g < h; g += 5) {
        int32_t *x = d + 2 * g;
        int32_t s1r = x[2] + x[8], s1i = x[3] + x[9], d1r = x[2] - x[8], d1i = x[3] - x[9];
        int32_t s2r = x[4] + x[6], s2i = x[5] + x[7], d2r = x[4] - x[6], d2i = x[5] - x[7];
        int32_t ar = x[0] + mq(C5_1, s1r) + mq(C5_2, s2r), ai = x[1] + mq(C5_1, s1i) + mq(C5_2, s2i);
        int32_t br = x[0] + mq(C5_2, s1r) + mq(C5_1, s2r), bi = x[1] + mq(C5_2, s1i) + mq(C5_1, s2i);
        /* u = S1 d1 + S2 d2, v = S2 d1 - S1 d2; X1 = a - i u, X4 = a + i u, X2 = b - i v, X3 = b + i v */
        int32_t ur = mq(S5_1, d1r) + mq(S5_2, d2r), ui = mq(S5_1, d1i) + mq(S5_2, d2i);
        int32_t vr = mq(S5_2, d1r) - mq(S5_1, d2r), vi = mq(S5_2, d1i) - mq(S5_1, d2i);
        x[0] += s1r + s2r;
        x[1] += s1i + s2i;
        x[2] = ar + ui;
        x[3] = ai - ur;
        x[8] = ar - ui;
        x[9] = ai + ur;
        x[4] = br + vi;
        x[5] = bi - vr;
        x[6] = br - vi;
        x[7] = bi + vr;
    }
}

CELT_HOT static void stage3(int32_t *d, int h, int m)
{
    int L = 3 * m, ts = 480 / L;
    for (int g = 0; g < h; g += L)
        for (int k = 0; k < m; k++) {
            int32_t *p0 = d + 2 * (g + k), *p1 = p0 + 2 * m, *p2 = p1 + 2 * m;
            int32_t ar = p0[0], ai = p0[1], br = p1[0], bi = p1[1], cr = p2[0], ci = p2[1];
            if (k) {
                twiddle(&br, &bi, k * ts);
                twiddle(&cr, &ci, 2 * k * ts);
            }
            int32_t tr = br + cr, ti = bi + ci, er = mq(S3_1, br - cr), ei = mq(S3_1, bi - ci);
            int32_t mr = ar - (tr >> 1), mi = ai - (ti >> 1);
            p0[0] = ar + tr;
            p0[1] = ai + ti;
            p1[0] = mr + ei;                     /* X1 = m - i e */
            p1[1] = mi - er;
            p2[0] = mr - ei;                     /* X2 = m + i e */
            p2[1] = mi + er;
        }
}

CELT_HOT static void stage4(int32_t *d, int h, int m)
{
    int L = 4 * m, ts = 480 / L;
    for (int g = 0; g < h; g += L)
        for (int k = 0; k < m; k++) {
            int32_t *p0 = d + 2 * (g + k), *p1 = p0 + 2 * m, *p2 = p1 + 2 * m, *p3 = p2 + 2 * m;
            int32_t x0r = p0[0], x0i = p0[1], x1r = p1[0], x1i = p1[1];
            int32_t x2r = p2[0], x2i = p2[1], x3r = p3[0], x3i = p3[1];
            if (k) {
                twiddle(&x1r, &x1i, k * ts);
                twiddle(&x2r, &x2i, 2 * k * ts);
                twiddle(&x3r, &x3i, 3 * k * ts);
            }
            int32_t ar = x0r + x2r, ai = x0i + x2i, br = x0r - x2r, bi = x0i - x2i;
            int32_t cr = x1r + x3r, ci = x1i + x3i, er = x1r - x3r, ei = x1i - x3i;
            p0[0] = ar + cr;
            p0[1] = ai + ci;
            p2[0] = ar - cr;
            p2[1] = ai - ci;
            p1[0] = br + ei;                     /* X1 = b - i e */
            p1[1] = bi - er;
            p3[0] = br - ei;                     /* X3 = b + i e */
            p3[1] = bi + er;
        }
}

CELT_HOT static void stage2(int32_t *d, int h, int m)
{
    int ts = 480 / (2 * m);
    for (int k = 0; k < m; k++) {
        int32_t *p0 = d + 2 * k, *p1 = p0 + 2 * m;
        int32_t br = p1[0], bi = p1[1];
        if (k) twiddle(&br, &bi, k * ts);
        int32_t ar = p0[0], ai = p0[1];
        p0[0] = ar + br;
        p0[1] = ai + bi;
        p1[0] = ar - br;
        p1[1] = ai - bi;
    }
    (void)h;
}

CELT_HOT void celt_imdct_add(const int32_t *X, int stride, int n, int nz, int s, int32_t *y, int32_t *tmp)
{
    const int h = n >> 1, ni = n == 120 ? 0 : n == 240 ? 1 : n == 480 ? 2 : 3;
    const int32_t *tw = celt_dct_tw + 2 * celt_dct_tw_off[ni];
    const uint16_t *perm = celt_fft_perm + celt_fft_perm_off[ni];
    int32_t *d = tmp;

    for (int pos = 0; pos < h; pos++) {          /* a(j) exp(-i pi (j + 1/8) / n), in the FFT's input order */
        int j = perm[pos];
        int ir = 2 * j * stride, ii = (n - 1 - 2 * j) * stride;
        int32_t xr = ir < nz ? X[ir] : 0, xi = ii < nz ? X[ii] : 0;
        cmul_conj(&xr, &xi, tw[2 * j], tw[2 * j + 1]);
        d[2 * pos] = xr;
        d[2 * pos + 1] = xi;
    }
    stage5(d, h);
    stage3(d, h, 5);
    int m = 15;
    while (m * 4 <= h) {
        stage4(d, h, m);
        m *= 4;
    }
    if (m < h) stage2(d, h, m);
    /* Z(p) = B(p) exp(-i pi (p + 1/8) / n); c(2p) = Re Z(p), c(n - 1 - 2p) = -Im Z(p): p and h - 1 - p together
       so that c overwrites only what has been read */
    for (int p = 0; p < (h + 1) / 2; p++) {
        int q = h - 1 - p;
        int32_t zpr = d[2 * p], zpi = d[2 * p + 1], zqr = d[2 * q], zqi = d[2 * q + 1];
        cmul_conj(&zpr, &zpi, tw[2 * p], tw[2 * p + 1]);
        cmul_conj(&zqr, &zqi, tw[2 * q], tw[2 * q + 1]);
        d[2 * p] = zpr;                          /* c(2p) */
        d[n - 1 - 2 * p] = -zpi;                 /* c(n - 1 - 2p) */
        d[2 * q] = zqr;
        d[n - 1 - 2 * q] = -zqi;
    }
    /* window, symmetric extension, scale to Q11, add: the two 120-sample edges take the window (sh = 30 + s - 11),
       the middle only the scale */
    const int sh = 19 + s;
    const int64_t rnd = sh > 0 ? (int64_t)1 << (sh - 1) : 0;
    for (int u = 0; u < CELT_OVERLAP; u++) {
        int32_t v1 = u < 60 ? d[n - 60 + u] : -d[n + 59 - u];
        int32_t v2 = u < 60 ? -d[59 - u] : -d[u - 60];   /* u + n: -c(59 - u), then -c(u - 60) */
        int64_t p1 = (int64_t)v1 * celt_window[u], p2 = (int64_t)v2 * celt_window[119 - u];
        if (sh > 62) p1 = p2 = 0;
        else if (sh > 0) {
            p1 = (p1 + rnd) >> sh;
            p2 = (p2 + rnd) >> sh;
        }
        y[u] = celt_sat_add(y[u], p1);
        y[n + u] = celt_sat_add(y[n + u], p2);
    }
    const int ms = s - 11;                       /* the middle: v 2^-ms */
    for (int u = CELT_OVERLAP; u < n; u++) {
        int64_t v = -(int64_t)d[n + 59 - u];
        v = ms > 40 ? 0 : ms > 0 ? (v + ((int64_t)1 << (ms - 1))) >> ms : v * ((int64_t)1 << -ms);
        y[u] = celt_sat_add(y[u], v);
    }
}
