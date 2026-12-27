/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/player/ringcopy.h on the host: every source and destination alignment, every length up to 200, and ring
 * copies at every start position across the wrap, against a byte-by-byte copy; the bytes around the destination
 * stay untouched. Under AddressSanitizer the source is an exact-size allocation, so reading past its last word fails.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ringcopy.h"

int main(void)
{
    int fails = 0;
    long checks = 0;
    uint8_t pattern[300];
    for (int i = 0; i < 300; i++) pattern[i] = (uint8_t)(i * 37 + 11);
    for (unsigned sa = 0; sa < 4; sa++)
        for (unsigned da = 0; da < 4; da++)
            for (uint32_t n = 0; n <= 200; n++) {
                /* the source: n bytes at alignment sa inside an allocation that ends at its last word */
                uint32_t words = (sa + n + 3u) / 4u;
                uint32_t *sbuf = malloc(words ? words * 4u : 4u);
                uint8_t *s = (uint8_t *)sbuf + sa;
                memcpy(s, pattern, n);
                uint32_t dbuf[64 + 4];
                memset(dbuf, 0xEE, sizeof dbuf);
                uint8_t *d = (uint8_t *)dbuf + 4 + da;
                ringcopy_bytes(d, s, n);
                checks++;
                if (memcmp(d, pattern, n)) fails++;
                for (uint8_t *p = (uint8_t *)dbuf; p < (uint8_t *)dbuf + sizeof dbuf; p++)
                    if ((p < d || p >= d + n) && *p != 0xEE) { fails++; break; }
                free(sbuf);
            }
    /* the ring: 64 bytes, every start position, lengths across the wrap */
    for (uint32_t pos = 0; pos < 200; pos++)
        for (uint32_t n = 0; n <= 64; n++) {
            uint32_t ring[16 + 2];
            memset(ring, 0xEE, sizeof ring);
            uint8_t *r = (uint8_t *)ring + 4;
            ringcopy_in(r, 64, pos, pattern + (pos & 7u), n);
            checks++;
            for (uint32_t i = 0; i < n; i++)
                if (r[(pos + i) & 63u] != pattern[(pos & 7u) + i]) { fails++; break; }
            if (((uint32_t *)ring)[0] != 0xEEEEEEEEu || ((uint32_t *)ring)[17] != 0xEEEEEEEEu) fails++;
        }
    /* zeros into the ring: only the bytes asked for, wherever they start and wrap */
    for (uint32_t pos = 0; pos < 200; pos++)
        for (uint32_t n = 0; n <= 64; n++) {
            uint32_t ring[16 + 2];
            memset(ring, 0xEE, sizeof ring);
            uint8_t *r = (uint8_t *)ring + 4;
            ringcopy_zero(r, 64, pos, n);
            checks++;
            for (uint32_t i = 0; i < 64; i++)
                if (r[(pos + i) & 63u] != (i < n ? 0u : 0xEEu)) { fails++; break; }
            if (((uint32_t *)ring)[0] != 0xEEEEEEEEu || ((uint32_t *)ring)[17] != 0xEEEEEEEEu) fails++;
        }
    printf("%ld checks, %d failures\n", checks, fails);
    return fails != 0;
}
