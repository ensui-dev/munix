/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The CELT band shapes (opus_celt.md B1-B4 and D2; § 4.3.4, § 4.3.5): celt_int.h.
 *
 * Every step that touches the range decoder (budgets, splits, angles, pulse counts, codewords) is exact integer
 * arithmetic as B1-B2 state it. The vectors are Q26 (celt_fixed.h); gains are Q30. The recursion ("a call" of B2)
 * is bounded: a joint stereo call splits once into two depth-0 mono calls, a mono call splits only while its level
 * nu >= 0 (nu starts at LM <= 3), so at most 1 + 4 nested splits, 6 frames on the stack.
 */
#include "celt_int.h"
#include "celt_fixed.h"
#include "celt_tables_gen.h"

#define MAXN 176                                 /* the widest band: 22 bins x 8 */
#define INV_SQRT2_Q31 1518500250
#define PI4_Q30 843314857                        /* pi / 4 */
#define STEREO_FLOOR_Q52 2702159776422LL         /* 6e-4 in Q52 (B2, joint stereo) */

/* scratch: one depth-0 mono call is active at a time (B2: the TF transforms act on a private copy of the source) */
static int32_t src_copy[MAXN], shuffle_tmp[MAXN];

struct band_ctx {
    struct celt_frame *f;
    struct ec_dec *ec;
    int32_t R;                                   /* B1: shape bits still free in this band */
    int band, tf;
};

/* ---- the transforms of B2 ---------------------------------------------------------------------------------- */

/* H(n, s): a Haar step on s interleaved sub-vectors of n values */
CELT_HOT static void haar(int32_t *v, int n, int s)
{
    for (int k = 0; k < s; k++)
        for (int j = 0; j < n / 2; j++) {
            int32_t *a = v + s * 2 * j + k, *b = v + s * (2 * j + 1) + k;
            /* (x +- y) / sqrt 2 as the high word of (x +- y) 2^31 / sqrt 2, doubled (the values are below 2^29.8,
               B1's fold sources, so x +- y fits) */
            int32_t x = *a, y = *b;
            *a = (int32_t)((uint32_t)(int32_t)(((int64_t)(x + y) * INV_SQRT2_Q31) >> 32) << 1);
            *b = (int32_t)((uint32_t)(int32_t)(((int64_t)(x - y) * INV_SQRT2_Q31) >> 32) << 1);
        }
}

static int order_of(int k, int s, int seq)
{
    return seq ? celt_seq_order[__builtin_ctz((unsigned)s) - 1][k] : k;
}

/* Gamma(n, s, h): v[j s + k] -> u[ord(k) n + j]; and its inverse */
CELT_HOT static void gather(int32_t *v, int n, int s, int seq)
{
    for (int k = 0; k < s; k++) {
        int o = order_of(k, s, seq) * n;
        for (int j = 0; j < n; j++) shuffle_tmp[o + j] = v[j * s + k];
    }
    for (int i = 0; i < n * s; i++) v[i] = shuffle_tmp[i];
}

CELT_HOT static void scatter(int32_t *v, int n, int s, int seq)
{
    for (int k = 0; k < s; k++) {
        int o = order_of(k, s, seq) * n;
        for (int j = 0; j < n; j++) shuffle_tmp[j * s + k] = v[o + j];
    }
    for (int i = 0; i < n * s; i++) v[i] = shuffle_tmp[i];
}

/* new bit j = old bit 2j | old bit 2j + 1 */
static unsigned merge_pairs(unsigned F)
{
    unsigned r = 0;
    for (int j = 0; F >> (2 * j); j++) r |= ((F >> (2 * j)) & 3u ? 1u : 0u) << j;
    return r;
}

/* bit j -> bits 2j and 2j + 1 */
static unsigned double_bits(unsigned F)
{
    unsigned r = 0;
    for (int j = 0; F >> j; j++)
        if (F >> j & 1u) r |= 3u << (2 * j);
    return r;
}

/* ---- the angle's integer functions (B2 step 3) ------------------------------------------------------------- */

static int32_t s16(int32_t v) { return (int32_t)(((uint32_t)v & 0xFFFFu) ^ 0x8000u) - 0x8000; }
static int32_t mu16(int32_t a, int32_t b) { return (16384 + s16(a) * s16(b)) >> 15; }

static int32_t cq(int32_t x)
{
    int32_t x2 = (4096 + x * x) >> 13;
    return 1 + (32767 - x2) + mu16(x2, -7651 + mu16(x2, 8277 + mu16(-626, x2)));
}

static int32_t lt(int32_t s, int32_t m)
{
    int ls = ec_ilog((uint32_t)s), lm = ec_ilog((uint32_t)m);
    s <<= 15 - ls;
    m <<= 15 - lm;
    return 2048 * (ls - lm) + mu16(s, mu16(s, -2597) + 7932) - mu16(m, mu16(m, -2597) + 7932);
}

/* ---- pulses (A1, § 4.3.4.1-2) ------------------------------------------------------------------------------ */

/* the index whose cost is nearest to b, ties to the smaller (costs never fall with q) */
static int bits_to_pulses(int n, int32_t b)
{
    if (b <= 0) return 0;
    const uint16_t *c = celt_pvq_cost + celt_pvq_cost_off[celt_pvq_index[n]];
    int qm = celt_pvq_qmax[celt_pvq_index[n]];
    if (b > c[qm]) return qm;
    int lo = 0, hi = qm;                         /* the first q with c[q] >= b, in (0, qm] */
    while (hi - lo > 1) {
        int mid = (lo + hi) >> 1;
        if (c[mid] >= b) hi = mid;
        else lo = mid;
    }
    return b - c[hi - 1] <= c[hi] - b ? hi - 1 : hi;
}

/* V(n, k) of § 4.3.4.2 (opus_celt.md A1) for V(n, k) < 2^32. Closed forms (the coefficients of the recursion's
   generating function ((1 + x) / (1 - x))^n): V(n, 0) = 1, V(0, k > 0) = 0, V(1, k > 0) = 2, V(n, 1) = 2n,
   V(n, 2) = 2n^2, V(2, k) = 4k, V(3, k) = 4k^2 + 2, V(4, k) = 8k (k^2 + 2) / 3, V(5, k) = (4k^4 + 20k^2 + 6) / 3
   (exact divisions: the inverse of 3 mod 2^32, the numerators taken mod 2^32); else the table (celt_gen_tables.py) */
#define INV3 0xAAAAAAABu
static inline uint32_t pvq_v(uint32_t n, uint32_t k)
{
    if (n >= 6 && k >= 3) return celt_pvq_v[celt_pvq_v_off[n - 6] + (int)k];
    if (!k) return 1;
    if (n <= 1) return 2u * n;                   /* 0 or 2 */
    if (k <= 2) return 2u * n * (k == 1 ? 1u : n);
    uint32_t k2 = k * k;
    switch (n) {
    case 2: return 4u * k;
    case 3: return 4u * k2 + 2u;
    case 4: return 8u * k * (k2 + 2u) * INV3;
    default: return (4u * k2 * k2 + 20u * k2 + 6u) * INV3;
    }
}

/* § 4.3.4.2: the codeword of K pulses in n bins. Position j (n - j positions left, k pulses left): with a =
   V(n - j - 1, k) codewords having no pulse here, the first half of the rest (V(n - j, k) - a) / 2 the positive
   ones; the magnitude by stepping k down through V(n - j - 1, k'). V(n - j, k) for the next position is the last
   V(n - j - 1, k') looked up. Every value is <= V(n, K) < 2^32 (A1). */
CELT_HOT static void pvq_vector(int n, uint32_t K, uint32_t i, int32_t *iy)
{
    uint32_t vc = pvq_v((uint32_t)n, K), k = K;
    int j = 0;
    for (; j < n && k; j++) {
        const uint32_t m = (uint32_t)(n - j - 1);
        uint32_t a = pvq_v(m, k), p = a + ((vc - a) >> 1), last = a;
        int sgn = 1;
        if (i >= p) {
            sgn = -1;
            i -= p;
        }
        uint32_t k0 = k;
        p -= a;
        /* the magnitude: V(m, k') in a loop specialised on m (the closed forms, or the table row) */
#define SEARCH(VK)                                                                                                  \
    while (p > i && k > 0) {                                                                                        \
        k--;                                                                                                        \
        last = (VK);                                                                                                \
        p -= last;                                                                                                  \
    }
        switch (m) {
        case 0:                                  /* the last position takes every pulse left */
            k = 0;
            p = 0;
            break;
        case 1:                                  /* V(1, k') = 2 (k' >= 1), 1 (k' = 0): the steps at once */
            if (p > i) {
                uint32_t st = (p - i + 1u) >> 1;
                if (st < k) {
                    k -= st;
                    p -= 2u * st;
                    last = 2u;
                } else {
                    p -= 2u * k - 1u;
                    k = 0;
                    last = 1u;
                }
            }
            break;
        case 2: SEARCH(k ? 4u * k : 1u); break;
        case 3: SEARCH(k ? 4u * k * k + 2u : 1u); break;
        case 4: SEARCH(k ? 8u * k * (k * k + 2u) * INV3 : 1u); break;
        case 5: SEARCH(k ? (4u * k * k * k * k + 20u * k * k + 6u) * INV3 : 1u); break;
        default: {
            const int row = celt_pvq_v_off[m - 6];           /* (its entry for k = 0: none is there below k = 3) */
            SEARCH(k >= 3 ? celt_pvq_v[row + (int)k] : k == 2 ? 2u * m * m : k ? 2u * m : 1u);
        }
        }
#undef SEARCH
        iy[j] = sgn * (int32_t)(k0 - k);
        i -= p;
        vc = last;
    }
    for (; j < n; j++) iy[j] = 0;
}

static void pvq_decode(struct ec_dec *ec, int n, uint32_t K, int32_t *iy)
{
    pvq_vector(n, K, ec_dec_uint(ec, pvq_v((uint32_t)n, K)), iy);
}

/* B4: undo the spreading */
/* x' = ca x - sa y, y' = sa x + ca y (ca, sa Q30; x, y Q26 below 2^27, so 4x and 4(x + y) fit) with three products
   (Gauss): k = ca (x + y), x' = k - (ca + sa) y, y' = k + (sa - ca) x; each the high word of a product with 4x */
CELT_HOT static void rotate_pass(int32_t *v, int n, int st, int32_t ca, int32_t sa)
{
    const int32_t cps = ca + sa, smc = sa - ca;
#define ROT(I)                                                                                                      \
    do {                                                                                                            \
        int32_t x = (int32_t)((uint32_t)v[I] << 2), y = (int32_t)((uint32_t)v[(I) + st] << 2);                      \
        int32_t k = (int32_t)(((int64_t)(x + y) * ca) >> 32);                                                       \
        v[I] = k - (int32_t)(((int64_t)y * cps) >> 32);                                                             \
        v[(I) + st] = k + (int32_t)(((int64_t)x * smc) >> 32);                                                      \
    } while (0)
    for (int i = 0; i < n - st; i++) ROT(i);
    for (int i = n - 2 * st - 1; i >= 0; i--) ROT(i);
#undef ROT
}

static void spread_undo(int32_t *X, int n, uint32_t K, int B, int spread)
{
    static const uint8_t factor[4] = {0, 15, 10, 5};    /* Table 59 */
    if (spread == 0 || 2 * K >= (uint32_t)n) return;
    uint32_t g = ((uint32_t)n << 23) / ((uint32_t)n + factor[spread] * K);   /* g_r, Q23 */
    int32_t g2 = (int32_t)(((uint64_t)g * g) >> 16);                         /* Q30 */
    int32_t c, s;
    celt_sincos(celt_mul30(g2, PI4_Q30), &c, &s);                            /* theta_r = pi g_r^2 / 4 */
    int nb = n / B, ks = 0;
    if (n >= 8 * B) {
        ks = 1;
        while ((ks * ks + ks) * B + (B >> 2) < n) ks++;
    }
    for (int b = 0; b < B; b++) {
        if (ks) rotate_pass(X + b * nb, nb, ks, s, c);
        rotate_pass(X + b * nb, nb, 1, c, s);
    }
}

/* ---- joint stereo after the split (B2 "After the split or the leaf") --------------------------------------- */

CELT_HOT static void mid_side_to_lr(int32_t *X, int32_t *Y, int n, int32_t mg)
{
    int64_t dot = 0, yy = 0;
    for (int k = 0; k < n; k++) {
        dot += (int64_t)X[k] * Y[k];
        yy += (int64_t)Y[k] * Y[k];
    }
    int64_t m2 = ((int64_t)mg * mg) << 22, xy = (dot >> 15) * mg;           /* Q52 */
    int64_t ql = m2 + yy - 2 * xy, qr = m2 + yy + 2 * xy;
    if (ql < STEREO_FLOOR_Q52 || qr < STEREO_FLOOR_Q52) {
        for (int k = 0; k < n; k++) Y[k] = X[k];
        return;
    }
    int shl, shr;
    uint32_t il = celt_rsqrt((uint64_t)ql, &shl), ir = celt_rsqrt((uint64_t)qr, &shr);
    /* L = (m x - y) il 2^(26 - shl) in Q26 as high words: m x = hi(2x * m 2^16); with u = 8 (m x - y) (|m x - y| <=
       2^27) and il / 2, hi(u il / 2) = (m x - y) il 2^-30, then 2^(30 + 26 - shl) (a shift either way) */
    const int32_t m16 = mg << 16, gl = (int32_t)(il >> 1), gr = (int32_t)(ir >> 1);
    const int dl = shl - 56, dr = shr - 56;      /* -25 .. 6 (sh 31 .. 62) */
    const int al = dl < 0 ? -dl : 0, bl = dl > 0 ? dl : 0, ar = dr < 0 ? -dr : 0, br = dr > 0 ? dr : 0;
    const int32_t rl = (int32_t)(((uint32_t)1 << bl) >> 1), rr = (int32_t)(((uint32_t)1 << br) >> 1);
    for (int k = 0; k < n; k++) {
        int32_t mx = (int32_t)(((int64_t)(int32_t)((uint32_t)X[k] << 1) * m16) >> 32);
        int32_t u = (int32_t)((uint32_t)(mx - Y[k]) << 3), w = (int32_t)((uint32_t)(mx + Y[k]) << 3);
        X[k] = ((int32_t)((uint32_t)(int32_t)(((int64_t)u * gl) >> 32) << al) + rl) >> bl;
        Y[k] = ((int32_t)((uint32_t)(int32_t)(((int64_t)w * gr) >> 32) << ar) + rr) >> br;
    }
}

/* ---- B2: one band or part of a band ------------------------------------------------------------------------ */

static unsigned band_call(struct band_ctx *bc, int32_t *X, int32_t *Y, int N, int32_t b, int B, const int32_t *L,
                          int32_t *O, int depth, int32_t g, unsigned F, int nu)
{
    struct celt_frame *f = bc->f;
    struct ec_dec *ec = bc->ec;

    if (N == 1) {
        int32_t *v[2] = {X, Y};
        for (int c = 0; c < (Y ? 2 : 1); c++) {
            int32_t val = CELT_Q26_ONE;
            if (bc->R >= 8) {
                if (ec_dec_bits(ec, 1)) val = -val;
                bc->R -= 8;
                b -= 8;
            }
            v[c][0] = val;
        }
        if (O) O[0] = X[0];
        return 1;
    }

    const int stereo = Y != 0, N0 = N, Bin = B;
    int rho = 0, nd = 0, J = N, Bstar = B;
    const int32_t *src = L;
    if (depth == 0 && !stereo) {                 /* TF at depth 0 */
        rho = bc->tf > 0 ? bc->tf : 0;
        if (rho > __builtin_ctz((unsigned)B)) rho = __builtin_ctz((unsigned)B);
        if (bc->tf < 0) nd = celt_imin(-bc->tf, __builtin_ctz((unsigned)(N / (B >> rho))));
        /* the transforms below act on a private copy of the source; without any (no TF change, one block) the
           source is only read, in place */
        if (L && (rho || nd || (B >> rho << nd) > 1)) {
            __builtin_memcpy(src_copy, L, (uint32_t)N * sizeof *L);
            src = src_copy;
        }
        for (int k = 0; k < rho; k++) {
            if (src) haar(src_copy, N >> k, 1 << k);
            F = merge_pairs(F);
        }
        B >>= rho;
        J = N / B;
        for (int k = 0; k < nd; k++) {
            if (src) haar(src_copy, J >> k, B << k);
            F |= F << (B << k);
        }
        B <<= nd;
        J >>= nd;
        Bstar = B;
        if (Bstar > 1 && src) gather(src_copy, J >> rho, Bstar << rho, Bin == 1);
    }

    int split = 0;
    int32_t *Y2 = Y;
    /* B2: split when b >= cost(N, q_max(N)) + 12 */
    if (!stereo && nu != -1 && N > 2 && !(N & 1) &&
        b >= celt_pvq_cost_of(N, celt_pvq_qmax_of(N)) + 12) {
        split = 1;
        N >>= 1;
        Y2 = X + N;
        nu--;
        if (B == 1) F = (F & 1u) | (F << 1);
        B = (B + 1) >> 1;
    }

    unsigned mask;
    int phase = 0;
    int32_t mg = 32767;
    if (split || stereo) {
        /* step 1: the angle's resolution */
        int zeta = celt_log2_width[bc->band] + 8 * nu, sn2 = stereo && N == 2;
        int sigma = (zeta >> 1) - (sn2 ? 16 : 4), N2 = sn2 ? 2 * N - 2 : 2 * N - 1;
        int32_t ub = b - zeta - 32, u2 = (b + N2 * sigma) / N2;
        if (u2 < ub) ub = u2;
        if (ub > 64) ub = 64;
        int Q = ub < 4 ? 1 : (int)(((celt_angle_exp[ub & 7] >> (14 - (ub >> 3))) + 1) & ~1u);
        if (stereo && bc->band >= f->intensity) Q = 1;
        /* step 2: the angle */
        int32_t t8 = celt_tell8(f);
        int theta = 0;
        if (Q > 1) {
            int t, h = Q >> 1;
            if (stereo && N > 2) {
                unsigned ft = 3u * (h + 1) + h, fs = ec_decode(ec, ft), fl;
                if (fs < 3u * (h + 1)) {
                    t = (int)(fs / 3u);
                    fl = 3u * t;
                    ec_dec_update(ec, fl, fl + 3u, ft);
                } else {
                    t = h + 1 + (int)(fs - 3u * (h + 1));
                    fl = 3u * (h + 1) + (t - h - 1);
                    ec_dec_update(ec, fl, fl + 1u, ft);
                }
            } else if (Bstar > 1 || stereo) {
                t = (int)ec_dec_uint(ec, (uint32_t)Q + 1u);
            } else {                             /* triangular */
                unsigned ft = (unsigned)(h + 1) * (h + 1), fs = ec_decode(ec, ft), fl, fr;
                if (fs < (unsigned)(h + 1) * (h + 2) / 2u) {
                    t = (int)((celt_isqrt(8u * fs + 1u) - 1u) >> 1);
                    fl = (unsigned)t * (t + 1) / 2u;
                    fr = (unsigned)t + 1u;
                } else {
                    unsigned top = ft - 1u - fs;
                    unsigned u = ((celt_isqrt(8u * top + 1u) - 1u) >> 1) + 1u;
                    t = Q + 1 - (int)u;
                    fl = ft - u * (u + 1u) / 2u;
                    fr = u;
                }
                ec_dec_update(ec, fl, fl + fr, ft);
            }
            theta = (16384 * t) / Q;
        } else if (stereo && b > 16 && bc->R > 16) {
            phase = ec_dec_bit_logp(ec, 2);
        }
        int32_t qa = celt_tell8(f) - t8;
        b -= qa;
        const unsigned F0 = F, bm_mask = (1u << B) - 1u;
        /* step 3: the gains */
        int32_t sg, delta;
        if (theta == 0) {
            mg = 32767;
            sg = 0;
            F &= bm_mask;
            delta = -16384;
        } else if (theta == 16384) {
            mg = 0;
            sg = 32767;
            F &= bm_mask << B;
            delta = 16384;
        } else {
            mg = cq(theta);
            sg = cq(16384 - theta);
            delta = mu16((N - 1) * 128, lt(sg, mg));
        }
        if (stereo && N == 2) {                  /* step 4 */
            int32_t bs = (theta != 0 && theta != 16384) ? 8 : 0, bmid = b - bs;
            bc->R -= qa + bs;
            int32_t *vh = theta > 8192 ? Y : X, *vo = theta > 8192 ? X : Y;
            int32_t zs = 1;
            if (bs > 0 && ec_dec_bits(ec, 1)) zs = -1;
            mask = band_call(bc, vh, 0, N, bmid, B, L, O, depth, g, F0, nu);
            vo[0] = -zs * vh[1];
            vo[1] = zs * vh[0];
            for (int k = 0; k < 2; k++) {
                int32_t x = celt_mulr(X[k], mg, 15), y = celt_mulr(Y[k], sg, 15);
                X[k] = x - y;
                Y[k] = x + y;
            }
        } else {                                 /* step 5 */
            if (!stereo && Bstar > 1 && theta != 0 && theta != 16384) {
                if (theta > 8192) delta -= delta >> (4 - nu);
                else {
                    delta += (N << 3) >> (5 - nu);
                    if (delta > 0) delta = 0;
                }
            }
            int32_t bmid = (b - delta) / 2;
            if (bmid > b) bmid = b;
            if (bmid < 0) bmid = 0;
            int32_t bside = b - bmid;
            bc->R -= qa;
            const int32_t *Ls = (!stereo && src) ? src + N : 0;
            int32_t gmid = stereo ? CELT_Q30_ONE : celt_mulr(g, mg, 15), gside = celt_mulr(g, sg, 15);
            int dsub = stereo ? depth : depth + 1;
            int32_t *Om = stereo ? O : 0;
            unsigned mm, sm;
            if (bmid >= bside) {
                int32_t r0 = bc->R;
                mm = band_call(bc, X, 0, N, bmid, B, src, Om, dsub, gmid, F, nu);
                int32_t rebal = bmid - (r0 - bc->R);
                if (rebal > 24 && theta != 0) bside += rebal - 24;
                sm = band_call(bc, Y2, 0, N, bside, B, Ls, 0, dsub, gside, F >> B, nu);
            } else {
                int32_t r0 = bc->R;
                sm = band_call(bc, Y2, 0, N, bside, B, Ls, 0, dsub, gside, F >> B, nu);
                int32_t rebal = bside - (r0 - bc->R);
                if (rebal > 24 && theta != 16384) bmid += rebal - 24;
                mm = band_call(bc, X, 0, N, bmid, B, src, Om, dsub, gmid, F, nu);
            }
            mask = mm | (sm << (stereo ? 0 : Bstar >> 1));
        }
    } else {                                     /* a leaf */
        int q = bits_to_pulses(N, b);
        while (q > 0 && celt_pvq_cost_of(N, q) > bc->R) q--;
        bc->R -= celt_pvq_cost_of(N, q);
        if (q > 0) {
            uint32_t K = celt_pvq_pulses(q);
            pvq_decode(ec, N, K, X);
            if (B <= 1) mask = 1;                /* the collapse mask from the pulses, before they are scaled */
            else {
                mask = 0;
                int nb = N / B;
                for (int k = 0; k < B; k++)
                    for (int j = 0; j < nb; j++)
                        if (X[k * nb + j]) {
                            mask |= 1u << k;
                            break;
                        }
            }
            celt_renorm(X, N, g);
            spread_undo(X, N, K, B, f->spread);
        } else {
            F &= (1u << B) - 1u;
            if (!F) {
                for (int k = 0; k < N; k++) X[k] = 0;
                mask = 0;
            } else {
                uint32_t seed = f->seed;
                if (!src) {
                    for (int k = 0; k < N; k++) {
                        seed = celt_lcg(seed);
                        X[k] = (int32_t)seed >> 20;
                    }
                    mask = (1u << B) - 1u;
                } else {
                    for (int k = 0; k < N; k++) {
                        seed = celt_lcg(seed);
                        X[k] = src[k] + ((seed & 0x8000u) ? (1 << 18) : -(1 << 18));   /* +- 1/256 */
                    }
                    mask = F;
                }
                f->seed = seed;
                celt_renorm(X, N, g);
            }
        }
    }

    if (stereo) {
        if (N0 != 2) mid_side_to_lr(X, Y, N0, mg);
        if (phase && f->phase_inv)
            for (int k = 0; k < N0; k++) Y[k] = -Y[k];
    }
    if (depth == 0 && !stereo) {                 /* undo the TF steps */
        int Bc = Bstar, Jc = J;
        if (Bstar > 1) scatter(X, Jc >> rho, Bstar << rho, Bin == 1);
        for (int k = 0; k < nd; k++) {
            Bc >>= 1;
            Jc <<= 1;
            mask |= mask >> Bc;
            haar(X, Jc, Bc);
        }
        for (int k = 0; k < rho; k++) {
            mask = double_bits(mask);
            haar(X, N0 >> k, 1 << k);
        }
        Bc <<= rho;
        if (O) {
            int32_t sq = celt_sqrt_n[f->lm][bc->band];
            /* X sqrt(N0): Q26 x Q24 as the high word of (8 X) (8 sqrt(N0)) (|X| <= 2^26, sqrt(N0) < 2^27.8), times 4 */
            const int32_t sq8 = sq << 3;
            for (int k = 0; k < N0; k++)
                O[k] = (int32_t)((uint32_t)(int32_t)(((int64_t)(int32_t)((uint32_t)X[k] << 3) * sq8) >> 32) << 2);
        }
        mask &= (1u << Bc) - 1u;
    }
    return mask;
}

/* ---- B1: the band loop ------------------------------------------------------------------------------------- */

void celt_decode_bands(struct celt_frame *f, int32_t (*norm)[CELT_MAX_BINS], int32_t (*fold)[CELT_MAX_BINS])
{
    struct band_ctx bc = {f, f->ec, 0, 0, 0};
    const int M = f->M, C = f->C, st = f->start, en = f->end, LM = f->lm;
    const int32_t Ts = f->T * 8 - f->ac_rsv, t_start = celt_tell8(f);
    const unsigned all = (1u << f->B) - 1u;
    int32_t given = 0, prev_b = 0;
    int phi = 0, dual = f->dual;
    for (int c = 0; c < 2; c++) __builtin_memset(fold[c], 0, (uint32_t)(M * celt_edge[en]) * sizeof fold[c][0]);

    for (int i = st; i < en; i++) {
        const int n = celt_width[i] << LM, e_lo = M * celt_edge[i];
        const int32_t ti = celt_tell8(f);
        bc.R = Ts - ti - 1;
        int32_t b = 0;
        if (i < f->nc) {
            int32_t gi = f->balance + given - (ti - t_start);
            b = f->alloc[i] + gi / celt_imin(3, f->nc - i);
            int32_t lim = bc.R + 1 < 16383 ? bc.R + 1 : 16383;
            if (b > lim) b = lim;
            if (b < 0) b = 0;
        }
        given += f->alloc[i];
        /* step 4: the fold memory (RFC 8251 § 9's copy, then the fold band) */
        if (i == st + 1) {
            int na = celt_width[st] << LM, base = M * celt_edge[st];
            for (int c = 0; c < 2; c++)
                for (int t = 0; t < n - na; t++) fold[c][base + na + t] = fold[c][base + 2 * na - n + t];
        }
        if ((M * celt_edge[i] - n >= M * celt_edge[st] || i == st + 1) &&
            (prev_b > 8 * (celt_width[i - 1] << LM) || phi == 0))
            phi = i;
        /* step 5: the fold source */
        bc.band = i;
        bc.tf = f->tf[i];
        const int32_t *L[2] = {0, 0};
        unsigned est[2] = {all, all};
        if (phi && (f->spread != 3 || f->B > 1 || f->tf[i] < 0)) {
            int e0 = celt_imax(M * celt_edge[st], M * celt_edge[phi] - n);
            int lo = phi - 1, hi = phi;
            while (lo > st && M * celt_edge[lo] > e0) lo--;
            while (hi < i && M * celt_edge[hi] < e0 + n) hi++;
            for (int c = 0; c < C; c++) {
                est[c] = 0;
                for (int j = lo; j < hi; j++) est[c] |= f->mask[c][j];
                L[c] = fold[c] + e0;
            }
        }
        /* step 6 */
        if (dual && i == f->intensity) {
            dual = 0;
            for (int k = M * celt_edge[st]; k < e_lo; k++)
                fold[0][k] = (int32_t)(((int64_t)fold[0][k] + fold[1][k]) >> 1);
        }
        /* step 7; the last band's fold memory is never read (no band after it folds), so it is not written */
        int32_t *X = norm[0] + e_lo, *Y = norm[1] + e_lo;
        int32_t *O0 = i + 1 < en ? fold[0] + e_lo : 0, *O1 = i + 1 < en ? fold[1] + e_lo : 0;
        if (C == 2 && dual) {
            f->mask[0][i] = (uint8_t)band_call(&bc, X, 0, n, b >> 1, f->B, L[0], O0, 0, CELT_Q30_ONE, est[0], LM);
            f->mask[1][i] = (uint8_t)band_call(&bc, Y, 0, n, b >> 1, f->B, L[1], O1, 0, CELT_Q30_ONE, est[1], LM);
        } else {
            unsigned e = est[0] | (C == 2 ? est[1] : 0u);
            unsigned m = band_call(&bc, X, C == 2 ? Y : 0, n, b, f->B, L[0], O0, 0, CELT_Q30_ONE, e, LM);
            f->mask[0][i] = f->mask[1][i] = (uint8_t)m;
        }
        prev_b = b;
    }
}

/* ---- D2: anti-collapse ------------------------------------------------------------------------------------- */

void celt_anti_collapse(struct celt_frame *f, int32_t (*norm)[CELT_MAX_BINS], const int32_t (*h1)[CELT_NBANDS],
                        const int32_t (*h2)[CELT_NBANDS])
{
    const int M = f->M, LM = f->lm;
    uint32_t seed = f->seed;
    for (int i = f->start; i < f->end; i++) {
        const int w = celt_width[i], n = w << LM;
        int depth = (1 + f->alloc[i]) / n, e;
        /* r_max = 2^(-1 - depth/8), Q26 */
        int32_t m = celt_exp2(-(1 << 24) - (depth << 21), &e);
        int32_t rmax = e + 26 - 30 >= 0 ? m << (e - 4) : (e - 4 > -31 ? m >> (4 - e) : 0);
        int sh;
        uint32_t isq = celt_rsqrt((uint64_t)n, &sh);                         /* 1/sqrt(n) = isq 2^-sh */
        for (int c = 0; c < f->C; c++) {
            int32_t p1 = h1[c][i], p2 = h2[c][i];
            if (f->C == 1) {
                if (h1[1][i] > p1) p1 = h1[1][i];
                if (h2[1][i] > p2) p2 = h2[1][i];
            }
            int32_t lo = p1 < p2 ? p1 : p2;
            int64_t dlt = (int64_t)f->E[c][i] - lo;
            if (dlt < 0) dlt = 0;
            if (dlt > (40 << 24)) dlt = 40 << 24;
            /* r = 2^(1 - delta) (x sqrt 2 at LM 3), Q26 */
            int32_t x = (1 << 24) - (int32_t)dlt + (LM == 3 ? 1 << 23 : 0);
            m = celt_exp2(x, &e);
            int32_t r = e - 4 >= 0 ? m << (e - 4) : (e - 4 > -31 ? m >> (4 - e) : 0);
            if (r > rmax) r = rmax;
            r = (int32_t)(((int64_t)r * isq) >> sh);
            int32_t *X = norm[c] + M * celt_edge[i];
            int filled = 0;
            for (int k = 0; k < M; k++) {
                if (f->mask[c][i] & (1u << k)) continue;
                for (int j = 0; j < w; j++) {
                    seed = celt_lcg(seed);
                    X[j * M + k] = (seed & 0x8000u) ? r : -r;
                }
                filled = 1;
            }
            if (filled) celt_renorm(X, n, CELT_Q30_ONE);
        }
    }
    f->seed = seed;
}
