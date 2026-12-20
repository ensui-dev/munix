/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* SHA-256 (FIPS 180-4), for the app container's body hash (munix/mapp.h). */
#ifndef MUNIX_SHA256_H
#define MUNIX_SHA256_H

#include <stdint.h>

struct sha256 {
    uint32_t h[8];
    uint64_t len;                       /* bytes so far */
    uint8_t buf[64];
    uint32_t n;                         /* bytes in buf */
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *p, uint32_t n);
void sha256_final(struct sha256 *s, uint8_t out[32]);

#endif
