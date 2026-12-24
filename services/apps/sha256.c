/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SHA-256 as FIPS 180-4 § 4.1.2, § 4.2.2, § 5.1.1, § 5.3.3 and § 6.2 define it: the constants are the first 32 bits
 * of the fractional parts of the cube roots (K) and square roots (H0) of the first primes. Checked on the host
 * against Python's hashlib (tools/tests/test_apps_host.py).
 */
#include "munix/sha256.h"

static const uint32_t K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static inline uint32_t ror(uint32_t x, unsigned n) { return x >> n | x << (32u - n); }
static inline uint32_t be32(const uint8_t *p)
{
    uint32_t v;
    __builtin_memcpy(&v, p, 4);                 /* one load (the Cortex-M3 takes unaligned words) */
    return __builtin_bswap32(v);                /* one REV */
}

/* The compression function (§ 6.2.2), laid out for a register machine (design review K5): the message schedule
 * kept as 16 words, each replaced as it is expanded (§ 6.2.2 step 1 needs only W[t-16 .. t-1]); eight rounds per
 * pass with the working variables renamed instead of shuffled; Ch and Maj in their three-operation forms, which are
 * the same functions (g ^ (e & (f ^ g)), (a & b) | (c & (a | b))). Compiled for speed, the rest of the file for size. */
#define S0(x) (ror(x, 2) ^ ror(x, 13) ^ ror(x, 22))
#define S1(x) (ror(x, 6) ^ ror(x, 11) ^ ror(x, 25))
#define s0(x) (ror(x, 7) ^ ror(x, 18) ^ ((x) >> 3))
#define s1(x) (ror(x, 17) ^ ror(x, 19) ^ ((x) >> 10))
#define CH(e, f, g) ((g) ^ ((e) & ((f) ^ (g))))
#define MAJ(a, b, c) (((a) & (b)) | ((c) & ((a) | (b))))
#define ROUND(a, b, c, d, e, f, g, h, k, wv)                                       \
    do {                                                                            \
        uint32_t t1_ = (h) + S1(e) + CH(e, f, g) + (k) + (wv);                      \
        (d) += t1_;                                                                 \
        (h) = t1_ + S0(a) + MAJ(a, b, c);                                           \
    } while (0)

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O2")))
#endif
static void block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[16];
    for (unsigned t = 0; t < 16; t++)
        w[t] = be32(p + 4 * t);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (unsigned t = 0; t < 64; t += 8) {
        if (t >= 16) {                          /* W[t .. t+7] from the 16 before them, in place */
            for (unsigned i = t; i < t + 8; i++)
                w[i & 15] += s1(w[(i - 2) & 15]) + w[(i - 7) & 15] + s0(w[(i - 15) & 15]);
        }
        const uint32_t *k = K + t, *x = w + (t & 15);
        ROUND(a, b, c, d, e, f, g, hh, k[0], x[0]);
        ROUND(hh, a, b, c, d, e, f, g, k[1], x[1]);
        ROUND(g, hh, a, b, c, d, e, f, k[2], x[2]);
        ROUND(f, g, hh, a, b, c, d, e, k[3], x[3]);
        ROUND(e, f, g, hh, a, b, c, d, k[4], x[4]);
        ROUND(d, e, f, g, hh, a, b, c, k[5], x[5]);
        ROUND(c, d, e, f, g, hh, a, b, k[6], x[6]);
        ROUND(b, c, d, e, f, g, hh, a, k[7], x[7]);
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha256_init(struct sha256 *s)
{
    static const uint32_t h0[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    for (unsigned i = 0; i < 8; i++)
        s->h[i] = h0[i];
    s->len = 0;
    s->n = 0;
}

void sha256_update(struct sha256 *s, const void *data, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    s->len += n;
    while (n) {
        if (s->n == 0 && n >= 64u) {
            block(s->h, p);
            p += 64;
            n -= 64u;
            continue;
        }
        uint32_t k = 64u - s->n < n ? 64u - s->n : n;
        for (uint32_t i = 0; i < k; i++)
            s->buf[s->n + i] = p[i];
        s->n += k;
        p += k;
        n -= k;
        if (s->n == 64u) {
            block(s->h, s->buf);
            s->n = 0;
        }
    }
}

void sha256_final(struct sha256 *s, uint8_t out[32])
{
    uint64_t bits = s->len * 8u;
    s->buf[s->n++] = 0x80u;
    if (s->n > 56u) {
        while (s->n < 64u)
            s->buf[s->n++] = 0;
        block(s->h, s->buf);
        s->n = 0;
    }
    while (s->n < 56u)
        s->buf[s->n++] = 0;
    for (unsigned i = 0; i < 8; i++)
        s->buf[56 + i] = (uint8_t)(bits >> (56u - 8u * i));
    block(s->h, s->buf);
    for (unsigned i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
}
