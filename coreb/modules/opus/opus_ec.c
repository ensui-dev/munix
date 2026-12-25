/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Opus range decoder: munix/opus_ec.h (RFC 6716 § 4.1, from the prose). */
#include "opus_ec.h"

static unsigned next_byte(struct ec_dec *d) { return d->pos < d->len ? d->buf[d->pos++] : 0u; }

/* § 4.1.2.1: until rng > 2^23, a byte in: its top 7 bits below the bit kept from the byte before */
static void normalize(struct ec_dec *d)
{
    while (d->rng <= (1u << 23)) {
        d->nbits_total += 8;
        d->rng <<= 8;
        unsigned b = next_byte(d);
        unsigned sym = ((unsigned)d->rem << 7 | b >> 1) & 0xFFu;
        d->rem = (int)(b & 1u);
        d->val = ((d->val << 8) + (255u - sym)) & 0x7FFFFFFFu;
    }
}

void ec_dec_init(struct ec_dec *d, const uint8_t *buf, uint32_t len)
{
    d->buf = buf;
    d->len = len;
    d->pos = 0;
    d->end_used = 0;
    d->end_win = 0;
    d->end_n = 0;
    d->err = 0;
    d->ext = 0;
    unsigned b0 = next_byte(d);                 /* § 4.1.1 */
    d->rng = 128;
    d->val = 127u - (b0 >> 1);
    d->rem = (int)(b0 & 1u);
    d->nbits_total = 9;                          /* § 4.1.6: 9 before the first renormalization completes */
    normalize(d);
}

unsigned ec_decode(struct ec_dec *d, unsigned ft)
{
    d->ext = d->rng / ft;
    unsigned s = d->val / d->ext + 1u;
    return ft - (s < ft ? s : ft);
}

unsigned ec_decode_bin(struct ec_dec *d, unsigned ftb)
{
    d->ext = d->rng >> ftb;                      /* rng / 2^ftb */
    unsigned ft = 1u << ftb, s = d->val / d->ext + 1u;
    return ft - (s < ft ? s : ft);
}

void ec_dec_update(struct ec_dec *d, unsigned fl, unsigned fh, unsigned ft)
{
    uint32_t s = d->ext * (ft - fh);
    d->val -= s;
    d->rng = fl ? d->ext * (fh - fl) : d->rng - s;
    normalize(d);
}

/* the general method with ft = 2^logp and the tuples of § 4.1.3.2, simplified: with s = rng / ft, fs >= ft - 1 (a
   "1") exactly when val < s; a "1" leaves val and sets rng = s, a "0" takes s from both */
int ec_dec_bit_logp(struct ec_dec *d, unsigned logp)
{
    uint32_t s = d->rng >> logp;
    int bit = d->val < s;
    if (bit) d->rng = s;
    else { d->val -= s; d->rng -= s; }
    normalize(d);
    return bit;
}

/* the general method with ft = 2^ftb and the table's tuples (§ 4.1.3.3), simplified: with s = rng / ft, the symbol
   is the first k with fs < ft - icdf[k], which is val >= s * icdf[k] (q = floor(val / s) >= icdf[k]); then
   val -= s * icdf[k], and rng = s * (icdf[k - 1] - icdf[k]) (k > 0) or rng - s * icdf[0] (k = 0): no division */
int ec_dec_icdf(struct ec_dec *d, const uint8_t *icdf, unsigned ftb)
{
    uint32_t s = d->rng >> ftb, prev = d->rng, cur;
    int k = -1;
    do {
        k++;
        cur = s * icdf[k];
        if (d->val >= cur) break;
        prev = cur;
    } while (1);
    d->val -= cur;
    d->rng = prev - cur;                         /* (k = 0: prev = rng) */
    normalize(d);
    return k;
}

uint32_t ec_dec_bits(struct ec_dec *d, unsigned n)
{
    while (d->end_n < (int)n) {                  /* § 4.1.4: from the last byte backwards, LSB first */
        unsigned b = d->end_used < d->len ? d->buf[d->len - 1u - d->end_used] : 0u;
        d->end_used++;
        d->end_win |= (uint32_t)b << d->end_n;
        d->end_n += 8;
    }
    uint32_t v = n ? d->end_win & ((n < 32 ? (1u << n) : 0u) - 1u) : 0u;
    d->end_win = n < 32 ? d->end_win >> n : 0u;
    d->end_n -= (int)n;
    d->nbits_total += (int)n;
    return v;
}

uint32_t ec_dec_uint(struct ec_dec *d, uint32_t ft)
{
    int ftb = ec_ilog(ft - 1u);
    if (ftb <= 8) {
        unsigned t = ec_decode(d, (unsigned)ft);
        ec_dec_update(d, t, t + 1u, (unsigned)ft);
        return t;
    }
    unsigned ft1 = (unsigned)((ft - 1u) >> (ftb - 8)) + 1u;
    unsigned t = ec_decode(d, ft1);
    ec_dec_update(d, t, t + 1u, ft1);
    uint32_t v = (uint32_t)t << (ftb - 8) | ec_dec_bits(d, (unsigned)(ftb - 8));
    if (v >= ft) { d->err = 1; v = ft - 1u; }   /* corrupt: saturate (§ 4.1.5) */
    return v;
}

int ec_tell(const struct ec_dec *d) { return d->nbits_total - ec_ilog(d->rng); }

uint32_t ec_tell_frac(const struct ec_dec *d)
{
    int lg = ec_ilog(d->rng);                    /* § 4.1.6.2 */
    uint32_t r = d->rng >> (lg - 16);
    for (int i = 0; i < 3; i++) {
        r = (r * r) >> 15;
        int b = (int)(r >> 16);
        lg = 2 * lg + b;
        if (b) r >>= 1;
    }
    return (uint32_t)d->nbits_total * 8u - (uint32_t)lg;
}
