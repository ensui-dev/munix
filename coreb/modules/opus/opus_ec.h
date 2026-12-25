/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The Opus range decoder (IETF RFC 6716 § 4.1), written from the RFC's prose only (MUNIX decision D-036, amended
 * 2026-12-24: the reference code is not read). Bit-exact integer arithmetic; one division per general symbol, none
 * for the binary and table (icdf) symbols, which are derived here from the general method and proven equal to it by
 * the host test (tools/tests/test_opus_ec_host.py: a range encoder written from § 5.1's prose encodes random symbols
 * of every kind; this decoder must give back each symbol, the encoder's final range and the same bit counts).
 * Portable C: the core-B module and the host test build the same file.
 */
#ifndef MUNIX_OPUS_EC_H
#define MUNIX_OPUS_EC_H

#include <stdint.h>

struct ec_dec {
    const uint8_t *buf;
    uint32_t len;                                /* the frame's bytes */
    uint32_t pos;                                /* the next byte the range coder reads (from the start) */
    uint32_t end_used;                           /* bytes the raw bits took (from the end) */
    uint32_t end_win;                            /* raw bits read from the end, not yet used */
    int end_n;                                   /* bits in end_win */
    uint32_t rng, val;                           /* the state (§ 4.1): the range's size, and its top minus the value */
    uint32_t ext;                                /* rng / ft from the last ec_decode(), for ec_dec_update() */
    int rem;                                     /* the bit left over from the last byte read */
    int nbits_total;                             /* bits counted for ec_tell (§ 4.1.6) */
    int err;                                     /* a uniform integer decoded out of range (§ 4.1.5) */
};

/* § 4.1.1: a frame of len bytes at buf (len 0: all zero input) */
void ec_dec_init(struct ec_dec *d, const uint8_t *buf, uint32_t len);
/* § 4.1.2: fs for a context of total ft (1 .. 65535); then ec_dec_update with the symbol's (fl, fh, ft) */
unsigned ec_decode(struct ec_dec *d, unsigned ft);
unsigned ec_decode_bin(struct ec_dec *d, unsigned ftb);
void ec_dec_update(struct ec_dec *d, unsigned fl, unsigned fh, unsigned ft);
/* § 4.1.3.2: a binary symbol, P("1") = 2^-logp */
int ec_dec_bit_logp(struct ec_dec *d, unsigned logp);
/* § 4.1.3.3: a symbol from an icdf table of ft = 2^ftb (terminated by 0) */
int ec_dec_icdf(struct ec_dec *d, const uint8_t *icdf, unsigned ftb);
/* § 4.1.4: n raw bits (0 .. 25) from the end of the frame */
uint32_t ec_dec_bits(struct ec_dec *d, unsigned n);
/* § 4.1.5: a uniform integer 0 .. ft - 1 (ft 2 .. 2^32 - 1); out of range: d->err set, ft - 1 returned */
uint32_t ec_dec_uint(struct ec_dec *d, uint32_t ft);
/* § 4.1.6: bits used so far, whole and in 1/8 bits */
int ec_tell(const struct ec_dec *d);
uint32_t ec_tell_frac(const struct ec_dec *d);
/* the number of bits needed to store x (ilog(0) = 0): § 1.1.10 */
static inline int ec_ilog(uint32_t x) { return x ? 32 - __builtin_clz(x) : 0; }

#endif
