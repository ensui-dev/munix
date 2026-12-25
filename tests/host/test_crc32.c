/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host test of munix_crc32() (soc/rknanod/src/crc32.c) against a bit-by-bit CRC-32: the standard check value, every
 * length up to 300 at every start alignment, and a CRC continued across a split at every point. Prints "ok N" or the
 * first failure. Driven by tools/tests/test_libc_host.py.
 */
#include <stdint.h>
#include <stdio.h>
#include "munix/crc32.h"

static uint32_t ref(uint32_t crc, const uint8_t *p, uint32_t n)
{
    uint32_t c = ~crc;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (c & 1u ? 0xEDB88320u : 0u);
    }
    return ~c;
}

static uint8_t buf[320] __attribute__((aligned(8)));

int main(void)
{
    unsigned long checks = 0;
    if (munix_crc32(0, "123456789", 9) != 0xCBF43926u) { printf("check value\n"); return 1; }
    if (munix_crc32(0, buf, 0) != 0 || munix_crc32(0x12345678u, buf, 0) != 0x12345678u) { printf("empty\n"); return 1; }
    for (unsigned i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 151u + 7u);
    for (unsigned n = 0; n <= 300; n++)
        for (unsigned al = 0; al < 8; al++, checks++)
            if (munix_crc32(0, buf + al, n) != ref(0, buf + al, n)) { printf("n %u align %u\n", n, al); return 1; }
    for (unsigned n = 0; n <= 64; n++)
        for (unsigned cut = 0; cut <= n; cut++, checks++)
            if (munix_crc32(munix_crc32(0, buf + 1, cut), buf + 1 + cut, n - cut) != ref(0, buf + 1, n)) {
                printf("split n %u at %u\n", n, cut);
                return 1;
            }
    printf("ok %lu\n", checks);
    return 0;
}
