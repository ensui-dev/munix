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
 * h = 60, 120, 240, 480 = 15 p, p = 4 .. 32 a power of 2, coprime to 15: a prime-factor FFT (Good-Thomas), so no
 * twiddles between the two factors. The buffer is p rows of 15; the input twiddle scatters a(j) to its position
 * (celt_fft_ipos, celt_gen_tables.py's pfa_maps), then a 15-point DFT per row (itself 3 x 5 prime-factor: 3-point
 * DFTs, then 5-point DFTs in Winograd's form, 2 + 8 products), then a p-point DFT per column (decimation in time,
 * radix 4 then 2, its twiddles shared by the 15 columns). The output comes in the CRT order: the output twiddle
 * reads B(p) and B(h - 1 - p) from their positions (celt_fft_opair) and writes the four c values they give straight
 * to y, windowed at the edges and scaled to Q11 (so no pass over c of its own, and no zeroing of y first).
 * Complex products by a unit twiddle take three high-word multiplies (Gauss: SMULL, high word, no rounding constant);
 * the constant products of the 3- and 5-point DFTs are rounded. Unnormalised (the sum's scale 1): the caller scales X
 * so that every intermediate value is below 2^28 (celt_dec.c), which leaves room for the 4x operands.
 *
 * Three loops have a hand-written Thumb-2 version (GCC inline assembly, built for any Thumb-2 target unless
 * CELT_NO_ASM is defined): the input twiddle's main loop, the twiddled radix-4 butterflies and the output twiddle's
 * middle; each computes exactly what the C next to it does (tools/tests/test_celt_arm.py: same PCM as the host).
 *
 * Cost per block of n = 960 bins, Cortex-M3 (instruction counts under qemu, GCC 16 -O2, the module's flags; a crude
 * cycle model): about 60 k instructions, 95 k cycles (input twiddle 13 k instructions, rows 15 k, columns 19 k,
 * output twiddle and window 14 k); it was about 146 k instructions and 200 k cycles with the radix-5/3/4/2 FFT.
 */
#include "celt_dec.h"
#include "celt_int.h"
#include "celt_fixed.h"
#include "celt_tables_gen.h"

#define K5 CELT_FFT_K5                        /* (cos(2 pi / 5) - cos(4 pi / 5)) / 2 */
#define S52 CELT_FFT_S5_2                     /* sin(4 pi / 5) */
#define S5D CELT_FFT_S5_D                     /* sin(2 pi / 5) - sin(4 pi / 5) */
#define S5S CELT_FFT_S5_S                     /* sin(2 pi / 5) + sin(4 pi / 5) */
#define S3 CELT_FFT_S3_1                      /* sin(2 pi / 3) */
#define ROW 30                                /* words per buffer row: 15 complex values */

/* the high word of a * b (SMULL): for a = 4x and b in Q30, x b truncated */
CELT_HOT static inline int32_t mh(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 32); }
/* the same, rounded (half up): the low word's top bit added (one more instruction) */
CELT_HOT static inline int32_t mhr(int32_t a, int32_t b)
{
    int64_t t = (int64_t)a * b;
    return (int32_t)(t >> 32) + (int32_t)((uint32_t)t >> 31);
}
CELT_HOT static inline int32_t x4(int32_t v) { return (int32_t)((uint32_t)v << 2); }

/* (re + i im) exp(-i theta) for w = {c, c - s, c + s}, c, s = cos, sin theta in Q30, with three products (Gauss):
   t = c (re + im), re' = t - (c - s) im, im' = t - (c + s) re. Each product's high word is truncated; the
   differences cancel the bias. |re| + |im| < 2^29 (every value here is below 2^28 in modulus: the caller's scale) */
CELT_HOT static inline void rot(int32_t *re, int32_t *im, const int32_t *w)
{
    int32_t a = x4(*re), b = x4(*im), t = mh(a + b, w[0]);
    *re = t - mh(b, w[1]);
    *im = t - mh(a, w[2]);
}

/* the 15-point DFTs of the p rows: 3 x 5 prime-factor (no twiddles): 3-point DFTs down the columns of the row seen
   as 3 x 5 (t = 5 a + b), then 5-point DFTs along its rows (the 3 x 5 split of n1 and k1: celt_gen_tables.py) */
CELT_HOT static void rows15(int32_t *d, int p)
{
    for (int r = 0; r < p; r++, d += ROW) {
        for (int b = 0; b < 5; b++) {
            int32_t *x0 = d + 2 * b, *x1 = x0 + 10, *x2 = x0 + 20;
            int32_t sr = x1[0] + x2[0], si = x1[1] + x2[1];
            int32_t er = mhr(x4(x1[0] - x2[0]), S3), ei = mhr(x4(x1[1] - x2[1]), S3);
            int32_t mr = x0[0] - (sr >> 1), mi = x0[1] - (si >> 1);
            x0[0] += sr;
            x0[1] += si;
            x1[0] = mr + ei;                     /* X1 = m - i e */
            x1[1] = mi - er;
            x2[0] = mr - ei;                     /* X2 = m + i e */
            x2[1] = mi + er;
        }
        for (int a = 0; a < 3; a++) {
            int32_t *x = d + 10 * a;
            int32_t s1r = x[2] + x[8], s1i = x[3] + x[9], d1r = x[2] - x[8], d1i = x[3] - x[9];
            int32_t s2r = x[4] + x[6], s2i = x[5] + x[7], d2r = x[4] - x[6], d2i = x[5] - x[7];
            int32_t tr = s1r + s2r, ti = s1i + s2i;
            /* C1 s1 + C2 s2 = (C1 + C2)/2 t + K (s1 - s2) and C2 s1 + C1 s2 = (C1 + C2)/2 t - K (s1 - s2), with
               (C1 + C2)/2 = -1/4; u = S1 d1 + S2 d2 = w + (S1 - S2) d1, v = S2 d1 - S1 d2 = w - (S1 + S2) d2 with
               w = S2 (d1 + d2) */
            int32_t m1r = x[0] - (tr >> 2), m1i = x[1] - (ti >> 2);
            int32_t m2r = mhr(x4(s1r - s2r), K5), m2i = mhr(x4(s1i - s2i), K5);
            int32_t ar = m1r + m2r, ai = m1i + m2i, br = m1r - m2r, bi = m1i - m2i;
            int32_t wr = mhr(x4(d1r + d2r), S52), wi = mhr(x4(d1i + d2i), S52);
            int32_t ur = wr + mhr(x4(d1r), S5D), ui = wi + mhr(x4(d1i), S5D);
            int32_t vr = wr - mhr(x4(d2r), S5S), vi = wi - mhr(x4(d2i), S5S);
            x[0] += tr;
            x[1] += ti;
            x[2] = ar + ui;                      /* X1 = a - i u, X4 = a + i u, X2 = b - i v, X3 = b + i v */
            x[3] = ai - ur;
            x[8] = ar - ui;
            x[9] = ai + ur;
            x[4] = br + vi;
            x[5] = bi - vr;
            x[6] = br - vi;
            x[7] = bi + vr;
        }
    }
}

/* the p-point DFTs down the 15 columns: decimation in time, radix-4 stages (m = 1, then 4 for p >= 16), then a
   radix-2 (m = p / 2 for p = 8 and 32); input in their digit order. A stage's twiddles are shared by the 15 columns,
   so each (stage, k) runs the 15 butterflies with the twiddles fixed; m is a constant in each copy (the row offsets
   are immediates) */
#define R4_BODY(TW)                                                                                                 \
    do {                                                                                                            \
        int32_t x0r = x[0], x0i = x[1], x1r = x[M], x1i = x[M + 1];                                                 \
        int32_t x2r = x[2 * M], x2i = x[2 * M + 1], x3r = x[3 * M], x3i = x[3 * M + 1];                             \
        TW;                                                                                                         \
        int32_t ar = x0r + x2r, ai = x0i + x2i, br = x0r - x2r, bi = x0i - x2i;                                     \
        int32_t cr = x1r + x3r, ci = x1i + x3i, er = x1r - x3r, ei = x1i - x3i;                                     \
        x[0] = ar + cr;                                                                                             \
        x[1] = ai + ci;                                                                                             \
        x[2 * M] = ar - cr;                                                                                         \
        x[2 * M + 1] = ai - ci;                                                                                     \
        x[M] = br + ei;                          /* X1 = b - i e */                                                 \
        x[M + 1] = bi - er;                                                                                         \
        x[3 * M] = br - ei;                      /* X3 = b + i e */                                                 \
        x[3 * M + 1] = bi + er;                                                                                     \
    } while (0)

#if defined(__thumb2__) && defined(__GNUC__) && !defined(CELT_NO_ASM)
/* R4_BODY with the three rotations for the 15 columns of the rows x, x + 120, x + 240, x + 360 (the only twiddled
   radix-4 stage: m = 4), by hand: the twiddles copied next to each other first, each rotation done as soon as its
   input is loaded (61 instructions a column against GCC's 90). The same arithmetic as rot() and R4_BODY. */
#define ROT_ASM(ADDR, WOFF, RE, IM)                                                                                 \
    "ldrd   r1, r2, " ADDR "\n\t"                                                                                 \
    "lsl    r1, r1, #2\n\t"                       /* a */                                                         \
    "lsl    r2, r2, #2\n\t"                       /* b */                                                         \
    "ldrd   r4, r5, [%[w], #" WOFF "]\n\t"        /* c, c - s */                                                  \
    "add    r3, r1, r2\n\t"                                                                                       \
    "smull  r4, r3, r3, r4\n\t"                   /* t */                                                         \
    "smull  r4, r5, r2, r5\n\t"                   /* hi(b (c - s)) */                                             \
    "ldr    r4, [%[w], #" WOFF "+8]\n\t"          /* c + s */                                                     \
    "smull  r2, r4, r1, r4\n\t"                   /* hi(a (c + s)) */                                             \
    "sub    " RE ", r3, r5\n\t"                                                                                   \
    "sub    " IM ", r3, r4\n\t"
CELT_HOT static void r4_twiddled(int32_t *x, const int32_t *w1, const int32_t *w2, const int32_t *w3)
{
    int32_t w[9] = {w1[0], w1[1], w1[2], w2[0], w2[1], w2[2], w3[0], w3[1], w3[2]};
    int32_t *end = x + 2 * 15;
    __asm__ volatile(
        "1:\n\t"
        "add    r0, %[x], #1440\n\t"                 /* row 3 */
        ROT_ASM("[%[x], #480]", "0", "r6", "r8")      /* x1 */
        ROT_ASM("[%[x], #960]", "12", "r9", "r10")    /* x2 */
        ROT_ASM("[r0]", "24", "r1", "r2")             /* x3 */
        "ldrd   r3, r4, [%[x]]\n\t"                  /* x0 */
        "add    r5, r3, r9\n\t"                      /* ar = x0r + x2r */
        "sub    r3, r3, r9\n\t"                      /* br */
        "add    r9, r4, r10\n\t"                     /* ai */
        "sub    r4, r4, r10\n\t"                     /* bi */
        "add    r10, r6, r1\n\t"                     /* cr = x1r + x3r */
        "sub    r6, r6, r1\n\t"                      /* er */
        "add    r1, r8, r2\n\t"                      /* ci */
        "sub    r8, r8, r2\n\t"                      /* ei */
        "add    r2, r5, r10\n\t"
        "sub    r5, r5, r10\n\t"
        "add    r10, r9, r1\n\t"
        "sub    r9, r9, r1\n\t"
        "strd   r2, r10, [%[x]]\n\t"                 /* X0 = a + c */
        "strd   r5, r9, [%[x], #960]\n\t"            /* X2 = a - c */
        "add    r1, r3, r8\n\t"
        "sub    r2, r4, r6\n\t"
        "strd   r1, r2, [%[x], #480]\n\t"            /* X1 = b - i e */
        "sub    r1, r3, r8\n\t"
        "add    r2, r4, r6\n\t"
        "strd   r1, r2, [r0]\n\t"                    /* X3 = b + i e */
        "add    %[x], %[x], #8\n\t"
        "cmp    %[x], %[end]\n\t"
        "bne    1b\n\t"
        : [x] "+r"(x)
        : [w] "r"(w), [end] "r"(end)
        : "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r8", "r9", "r10", "cc", "memory");
}
#undef ROT_ASM
#endif

CELT_HOT static inline __attribute__((always_inline)) void radix4(int32_t *d, int p, const int m)
{
    const int M = m * ROW, ws = 3 * (32 / (4 * m));      /* W_4m^k = W_32^(k 32 / 4m) */
    for (int g = 0; g < p; g += 4 * m) {
        int32_t *x = d + g * ROW;
        for (int t = 0; t < 15; t++, x += 2) R4_BODY((void)0);
        for (int k = 1; k < m; k++) {
            const int32_t *w1 = celt_fft_tw + k * ws, *w2 = w1 + k * ws, *w3 = w2 + k * ws;
            x = d + (g + k) * ROW;
#if defined(__thumb2__) && defined(__GNUC__) && !defined(CELT_NO_ASM)
            _Static_assert(ROW == 30, "r4_twiddled's row offsets");
            if (m == 4) r4_twiddled(x, w1, w2, w3);
#else
            for (int t = 0; t < 15; t++, x += 2)
                R4_BODY(rot(&x1r, &x1i, w1); rot(&x2r, &x2i, w2); rot(&x3r, &x3i, w3));
#endif
        }
    }
}

CELT_HOT static inline __attribute__((always_inline)) void radix2(int32_t *d, const int m)
{
    const int M = m * ROW, ws = 3 * (32 / (2 * m));
    for (int k = 0; k < m; k++) {
        const int32_t *w = celt_fft_tw + k * ws;
        int32_t *x = d + k * ROW;
        for (int t = 0; t < 15; t++, x += 2) {
            int32_t br = x[M], bi = x[M + 1];
            if (k) rot(&br, &bi, w);
            int32_t ar = x[0], ai = x[1];
            x[0] = ar + br;
            x[1] = ai + bi;
            x[M] = ar - br;
            x[M + 1] = ai - bi;
        }
    }
}

CELT_HOT static void cols(int32_t *d, int p)
{
    radix4(d, p, 1);
    if (p >= 16) radix4(d, p, 4);
    if (p == 8) radix2(d, 4);
    if (p == 32) radix2(d, 16);
}

/* the output stage: the post-twiddle Z(p) = B(p) exp(-i pi (p + 1/8) / n), c(2p) = Re Z(p), c(n - 1 - 2p) = -Im Z(p)
   (p with q = h - 1 - p: c at 2p, 2p + 1, n - 2 - 2p, n - 1 - 2p), then straight into y (S1's symmetric extension):
     c(m), 60 <= m < n - 60:  y(n + 59 - m) = -c(m)
     c(m), m >= n - 60:       y(m - n + 60) = W(m - n + 60) c(m),  y(n + 59 - m) = -W(n + 59 - m) c(m)
     c(m), m < 60:            y(n + 59 - m) = -W(60 + m) c(m),     y(n + 60 + m) = -W(59 - m) c(m)
   so p >= 30 fills the middle and p < 30 the two windowed edges. Q11 from units of 2^-s LSB: OUT. y(u < 120) is
   added to when head is set (the previous short block's tail), else stored, like every other y. */
#define POST(Z, W, ZR, ZI)                                                                                          \
    do {                                                                                                            \
        int32_t a_ = x4((Z)[0]), b_ = x4((Z)[1]), t_ = mh(a_ + b_, (W)[0]);                                         \
        ZR = t_ - mh(b_, (W)[1]);                                                                                   \
        ZI = t_ - mh(a_, (W)[2]);                                                                                   \
    } while (0)

/* s >= 11: v 2^(11 - s), rounded; no value reaches 2^28 (the caller's scale), so nothing to clamp */
#define OUT_FAST(v) (((v) + rnd) >> sh)
/* s < 11: v 2^(11 - s), held within [-2^30, 2^30) */
#define OUT_SLOW(v) celt_sat_time64((int64_t)(v) * ((int64_t)1 << ls))

/* the middle (p from 30 up to h / 2) with OUT_FAST: y(60 + 2p) = OUT(Im Z(p)), y(61 + 2p) = OUT(-Re Z(q)),
   y(n + 58 - 2p) = OUT(Im Z(q)), y(n + 59 - 2p) = OUT(-Re Z(p)), q = h - 1 - p. wp: Z(p)'s twiddle (the first p),
   wq: one past Z(q)'s; ya = y + 60 + 2p, yb = y + n + 58 - 2p, until ya passes yb. A Thumb-2 version for the target
   (the same arithmetic, register-allocated by hand: 44 instructions a pair against GCC's 60) and this C one. */
CELT_HOT static void post_middle(const int32_t *d, const uint32_t *op, const int32_t *wp, const int32_t *wq,
                                 int32_t *ya, int32_t *yb, int sh, int32_t rnd)
{
#if defined(__thumb2__) && defined(__GNUC__) && !defined(CELT_NO_ASM)
    if (ya >= yb) return;
    __asm__ volatile(
        "1:\n\t"
        "ldr    r8, [%[op]], #4\n\t"
        "uxth   r9, r8\n\t"
        "lsr    r8, r8, #16\n\t"
        "add    r9, %[d], r9, lsl #3\n\t"
        "ldrd   r10, r11, [r9]\n\t"
        "lsl    r10, r10, #2\n\t"            /* a = 4 Re B(p) */
        "lsl    r11, r11, #2\n\t"            /* b = 4 Im B(p) */
        "add    r9, r10, r11\n\t"
        "ldr    r12, [%[wp]]\n\t"
        "smull  lr, r9, r9, r12\n\t"         /* t */
        "ldr    r12, [%[wp], #4]\n\t"
        "smull  lr, r12, r11, r12\n\t"       /* hi(b (c - s)) */
        "ldr    lr, [%[wp], #8]\n\t"
        "smull  r11, lr, r10, lr\n\t"        /* hi(a (c + s)) */
        "add    %[wp], %[wp], #12\n\t"
        "sub    r10, r9, lr\n\t"             /* Im Z(p) */
        "add    r10, r10, %[rnd]\n\t"
        "asr    r10, r10, %[sh]\n\t"
        "sub    r11, r12, r9\n\t"            /* -Re Z(p) */
        "add    r11, r11, %[rnd]\n\t"
        "asr    r11, r11, %[sh]\n\t"
        "str    r10, [%[ya]]\n\t"
        "str    r11, [%[yb], #4]\n\t"
        "add    r9, %[d], r8, lsl #3\n\t"
        "ldrd   r10, r11, [r9]\n\t"
        "lsl    r10, r10, #2\n\t"
        "lsl    r11, r11, #2\n\t"
        "add    r9, r10, r11\n\t"
        "ldmdb  %[wq]!, {r8, r12, lr}\n\t"
        "smull  r8, r9, r9, r8\n\t"
        "smull  r8, r12, r11, r12\n\t"
        "smull  r8, lr, r10, lr\n\t"
        "sub    r10, r12, r9\n\t"            /* -Re Z(q) */
        "add    r10, r10, %[rnd]\n\t"
        "asr    r10, r10, %[sh]\n\t"
        "sub    r11, r9, lr\n\t"             /* Im Z(q) */
        "add    r11, r11, %[rnd]\n\t"
        "asr    r11, r11, %[sh]\n\t"
        "str    r10, [%[ya], #4]\n\t"
        "str    r11, [%[yb]]\n\t"
        "add    %[ya], %[ya], #8\n\t"
        "sub    %[yb], %[yb], #8\n\t"
        "cmp    %[ya], %[yb]\n\t"
        "blo    1b\n\t"
        : [op] "+r"(op), [wp] "+r"(wp), [wq] "+r"(wq), [ya] "+r"(ya), [yb] "+r"(yb)
        : [d] "r"(d), [sh] "r"(sh), [rnd] "r"(rnd)
        : "r8", "r9", "r10", "r11", "r12", "lr", "cc", "memory");
#else
    for (; ya < yb; ya += 2, yb -= 2, wp += 3, wq -= 3) {
        uint32_t o_ = *op++;
        int32_t pr, pi, qr, qi;
        POST(d + 2 * (o_ & 0xFFFFu), wp, pr, pi);
        POST(d + 2 * (o_ >> 16), wq - 3, qr, qi);
        ya[0] = (pi + rnd) >> sh;
        ya[1] = (-qr + rnd) >> sh;
        yb[0] = (qi + rnd) >> sh;
        yb[1] = (-pr + rnd) >> sh;
    }
#endif
}

#define OUTPUT_STAGE(OUT, ADD, FAST)                                                                                \
    do {                                                                                                            \
        if (FAST)                                                                                                   \
            post_middle(d, op + 30, tw + 3 * 30, tw + 3 * (h - 30), y + 120, y + n - 2, sh, rnd);                   \
        else {                                                                                                      \
            const int32_t *wp = tw + 3 * 30, *wq = tw + 3 * (h - 31);                                              \
            int32_t *ya = y + 120, *yb = y + n - 2; /* y(60 + 2p), y(n + 58 - 2p) */                                \
            for (int p = 30; p < h / 2; p++, wp += 3, wq -= 3, ya += 2, yb -= 2) {                                  \
                uint32_t o_ = op[p];                                                                                \
                int32_t pr, pi, qr, qi;                                                                             \
                POST(d + 2 * (o_ & 0xFFFFu), wp, pr, pi);                                                           \
                POST(d + 2 * (o_ >> 16), wq, qr, qi);                                                               \
                ya[0] = OUT(pi);                 /* -c(n - 1 - 2p) */                                               \
                ya[1] = OUT(-qr);                /* -c(n - 2 - 2p) */                                               \
                yb[0] = OUT(qi);                 /* -c(2p + 1) */                                                   \
                yb[1] = OUT(-pr);                /* -c(2p) */                                                       \
            }                                                                                                       \
        }                                                                                                           \
        for (int p = 0; p < 30; p++) {                                                                              \
            uint32_t o_ = op[p];                                                                                    \
            int32_t c0, c1, c2, c3;                                                                                 \
            POST(d + 2 * (o_ & 0xFFFFu), tw + 3 * p, c0, c1);       /* c0 = c(2p), c1 = -c(n - 1 - 2p) */           \
            POST(d + 2 * (o_ >> 16), tw + 3 * (h - 1 - p), c2, c3); /* c2 = c(n - 2 - 2p), c3 = -c(2p + 1) */       \
            int32_t n0 = x4(-c0), n1 = x4(c1), p2 = x4(c2), n2 = -p2, n3 = x4(c3);                                  \
            y[n + 59 - 2 * p] = OUT(mhr(n0, celt_window[60 + 2 * p]));                                               \
            y[n + 60 + 2 * p] = OUT(mhr(n0, celt_window[59 - 2 * p]));                                               \
            y[n + 58 - 2 * p] = OUT(mhr(n3, celt_window[61 + 2 * p]));                                               \
            y[n + 61 + 2 * p] = OUT(mhr(n3, celt_window[58 - 2 * p]));                                               \
            ADD(59 - 2 * p, OUT(mhr(-n1, celt_window[59 - 2 * p])));                                                 \
            ADD(60 + 2 * p, OUT(mhr(n1, celt_window[60 + 2 * p])));                                                  \
            ADD(58 - 2 * p, OUT(mhr(p2, celt_window[58 - 2 * p])));                                                  \
            ADD(61 + 2 * p, OUT(mhr(n2, celt_window[61 + 2 * p])));                                                  \
        }                                                                                                           \
    } while (0)

#define ADD_FAST(u, v) (y[u] = (y[u] & hm) + (v))
#define ADD_SLOW(u, v) (y[u] = celt_sat_time64((int64_t)(y[u] & hm) + (v)))

CELT_HOT void celt_imdct_add(const int32_t *X, int stride, int n, int nz, int s, int32_t *y, int32_t *tmp, int head)
{
    const int h = n >> 1, p = h / 15, ni = n == 120 ? 0 : n == 240 ? 1 : n == 480 ? 2 : 3;
    const int32_t *tw = celt_dct_tw + 3 * celt_dct_tw_off[ni];
    const uint16_t *ip = celt_fft_ipos + celt_fft_perm_off[ni];
    const uint32_t *op = celt_fft_opair + celt_fft_perm_off[ni] / 2;
    int32_t *d = tmp;

    /* a(j) = X(2j) + i X(n - 1 - 2j) times exp(-i pi (j + 1/8) / n), to its buffer position; X(k) is zero from
       k = kz on: the real part is there for j < j1, the imaginary part for j >= j0 */
    const int kz = nz <= 0 ? 0 : celt_imin(n, (nz + stride - 1) / stride);
    const int j1 = celt_imin(h, (kz + 1) >> 1), j0 = celt_imax(0, (n - kz + 1) >> 1);
    const int st2 = 2 * stride;
    const int32_t *w = tw;
    const uint16_t *ipj = ip;
    int j = 0;
    {
        const int32_t *xr = X;
        for (const int je = celt_imin(j0, j1); j < je; j++, xr += st2, w += 3) {    /* real part only */
            int32_t a = x4(*xr), t = mhr(a, w[0]);
            int32_t *o = d + 2 * *ipj++;
            o[0] = t;
            o[1] = t - mhr(a, w[2]);
        }
        if (j < j1) {                                                               /* both (j0 <= j < j1) */
            const int32_t *xi = X + (n - 1 - 2 * j) * stride;
#if defined(__thumb2__) && defined(__GNUC__) && !defined(CELT_NO_ASM)
            /* the loop below by hand (18 instructions an input against GCC's 26) */
            const uint16_t *ipe = ipj + (j1 - j);
            const int stb = st2 * 4;
            __asm__ volatile(
                "1:\n\t"
                "ldr    r11, [%[xr]]\n\t"
                "add    %[xr], %[xr], %[st]\n\t"
                "ldr    r12, [%[xi]]\n\t"
                "sub    %[xi], %[xi], %[st]\n\t"
                "lsl    r11, r11, #2\n\t"           /* a */
                "lsl    r12, r12, #2\n\t"           /* b */
                "ldmia  %[w]!, {r8, r9, r10}\n\t"
                "add    lr, r11, r12\n\t"
                "smull  r8, lr, lr, r8\n\t"         /* t */
                "smull  r8, r9, r12, r9\n\t"
                "smull  r8, r10, r11, r10\n\t"
                "sub    r9, lr, r9\n\t"
                "sub    r10, lr, r10\n\t"
                "ldrh   r8, [%[ip]], #2\n\t"
                "add    r8, %[d], r8, lsl #3\n\t"
                "strd   r9, r10, [r8]\n\t"
                "cmp    %[ip], %[ipe]\n\t"
                "bne    1b\n\t"
                : [xr] "+r"(xr), [xi] "+r"(xi), [w] "+r"(w), [ip] "+r"(ipj)
                : [st] "r"(stb), [d] "r"(d), [ipe] "r"(ipe)
                : "r8", "r9", "r10", "r11", "r12", "lr", "cc", "memory");
            j = j1;
#else
            for (; j < j1; j++, xr += st2, xi -= st2, w += 3) {
                int32_t a = x4(*xr), b = x4(*xi), t = mh(a + b, w[0]);
                int32_t *o = d + 2 * *ipj++;
                o[0] = t - mh(b, w[1]);
                o[1] = t - mh(a, w[2]);
            }
#endif
        }
    }
    for (; j < j0; j++, w += 3) {                                                   /* neither (j1 <= j < j0) */
        int32_t *o = d + 2 * *ipj++;
        o[0] = 0;
        o[1] = 0;
    }
    if (j < h) {                                                                    /* imaginary part only */
        const int32_t *xi = X + (n - 1 - 2 * j) * stride;
        for (; j < h; j++, xi -= st2, w += 3) {
            int32_t b = x4(*xi), t = mhr(b, w[0]);
            int32_t *o = d + 2 * *ipj++;
            o[0] = t - mhr(b, w[1]);
            o[1] = t;
        }
    }
    rows15(d, p);
    cols(d, p);
    const int32_t hm = head ? -1 : 0;
    if (s >= 11) {
        const int sh = s - 11 > 31 ? 31 : s - 11;
        const int32_t rnd = (int32_t)(((uint32_t)1 << sh) >> 1);
        OUTPUT_STAGE(OUT_FAST, ADD_FAST, 1);
    } else {
        const int ls = 11 - s;
        const int sh = 0;
        const int32_t rnd = 0;
        OUTPUT_STAGE(OUT_SLOW, ADD_SLOW, 0);
    }
}
