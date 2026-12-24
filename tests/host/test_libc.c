/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host harness for the freestanding memset / memcpy / memmove / memcmp (soc/rknanod/src/libc.c, sdk/src/libc.c),
 * compiled in with their names prefixed (-Dmemcpy=t_memcpy ...), against the host's C library: every length up to
 * 300, every alignment of source and destination, overlaps both ways. Prints "ok N" or the first failure.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void *t_memset(void *d, int c, size_t n);
void *t_memcpy(void *d, const void *s, size_t n);
void *t_memmove(void *d, const void *s, size_t n);
int t_memcmp(const void *a, const void *b, size_t n);

static uint8_t a[1024] __attribute__((aligned(8))), b[1024] __attribute__((aligned(8))), r[1024], src[1024];

int main(void)
{
    unsigned long checks = 0;
    for (unsigned i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i * 37u + 11u);
    for (unsigned n = 0; n <= 300; n++)
        for (unsigned da = 0; da < 8; da++)
            for (unsigned sa = 0; sa < 8; sa++) {
                memset(a, 0xEE, sizeof a); memset(r, 0xEE, sizeof r);
                if (t_memcpy(a + 16 + da, src + sa, n) != a + 16 + da) { printf("memcpy return\n"); return 1; }
                memcpy(r + 16 + da, src + sa, n);
                if (memcmp(a, r, sizeof a)) { printf("memcpy n %u da %u sa %u\n", n, da, sa); return 1; }
                /* memmove inside one buffer: destination above and below the source, overlapping */
                for (int shift = -9; shift <= 9; shift += 3) {
                    memcpy(a, src, sizeof a); memcpy(r, src, sizeof r);
                    unsigned s0 = 64 + sa, d0 = (unsigned)((int)s0 + shift) + da;
                    t_memmove(a + d0, a + s0, n);
                    memmove(r + d0, r + s0, n);
                    if (memcmp(a, r, sizeof a)) { printf("memmove n %u d %u s %u\n", n, d0, s0); return 1; }
                    checks++;
                }
                memset(a, 0x11, sizeof a); memset(r, 0x11, sizeof r);
                t_memset(a + 8 + da, (int)(n & 0xFF) | 0x100, n);   /* only the low byte counts */
                memset(r + 8 + da, (int)(n & 0xFF), n);
                if (memcmp(a, r, sizeof a)) { printf("memset n %u da %u\n", n, da); return 1; }
                memcpy(b, src + sa, n);
                int want = n ? 0 : 0;
                if (t_memcmp(b, src + sa, n) != want) { printf("memcmp equal n %u\n", n); return 1; }
                if (n) {
                    b[n - 1] ^= 0x80;
                    int x = t_memcmp(b, src + sa, n), y = memcmp(b, src + sa, n);
                    if ((x < 0) != (y < 0) || (x > 0) != (y > 0) || !x) { printf("memcmp n %u\n", n); return 1; }
                }
                checks += 4;
            }
    printf("ok %lu\n", checks);
    return 0;
}
