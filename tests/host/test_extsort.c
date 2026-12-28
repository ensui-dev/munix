/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/extsort.c with collate.c's keys, driven by tools/tests/test_extsort_host.py: sizes around
 * every edge, names that share their keys, sectors that hold rubbish first, reads and writes outside the areas, and each
 * read and write failing once. Prints the sectors moved for 20,000 names. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/collate.h"
#include "munix/extsort.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s (n %u, buf %u)\n", __LINE__, #c, N, B); exit(1); } } while (0)
enum { MAXN = 20000 };
static char *name[MAXN];
static unsigned N, B;
static uint8_t disk[2 * 1024 * 1024];
static uint32_t a0, a1, size, nrd, nwr, crd, cwr, ties, ops, fail_at;

static int in(uint32_t s, uint32_t n) { return (s >= a0 && s + n <= a0 + size) || (s >= a1 && s + n <= a1 + size); }
static int rd(void *c, uint32_t s, uint32_t n, void *d)
{
    (void)c;
    CHECK(n && n <= 8u);
    CHECK(in(s, n) && n);
    if (++ops == fail_at) return -5;
    nrd += n; crd++;
    memcpy(d, disk + s * 512u, n * 512u);
    return 0;
}
static int wr(void *c, uint32_t s, uint32_t n, const void *d)
{
    (void)c;
    CHECK(n && n <= 8u);
    CHECK(in(s, n) && n);
    if (++ops == fail_at) return -5;
    nwr += n; cwr++;
    memcpy(disk + s * 512u, d, n * 512u);
    return 0;
}
static int tie(void *c, uint32_t a, uint32_t b, int *err)
{
    (void)c;
    ties++;
    if (++ops == fail_at) { *err = 1; return 0; }
    return col_cmp(name[a], name[b]);
}

static int sorted(const struct xs_io *io)        /* 0, or the error met */
{
    static uint32_t buf[17 * 128 + 1];
    static uint8_t seen[MAXN];
    struct xs x;
    buf[B * 128u] = 0xC0FFEE00u;
    for (size_t i = 0; i < sizeof disk; i++) disk[i] = (uint8_t)(i * 7u);
    xs_begin(&x, io, a0, a1, size, buf, B);
    for (unsigned i = 0; i < N; i++) {
        uint8_t k[XS_KEY];
        col_key(name[i], k);
        int e = xs_add(&x, k, i);
        if (e) return e;
    }
    int e = xs_end(&x);
    if (e) return e;
    CHECK(x.n == N && buf[B * 128u] == 0xC0FFEE00u);
    memset(seen, 0, sizeof seen);
    uint32_t last = 0, m;
    for (unsigned i = 0; i < N; i++) {
        if ((e = xs_get(&x, i, &m)) != 0) return e;
        CHECK(m < N && !seen[m]);
        seen[m] = 1;
        if (i) {
            int c = col_cmp(name[last], name[m]);
            CHECK(c < 0 || (c == 0 && last < m));
        }
        last = m;
    }
    CHECK(xs_get(&x, N, &m) == XS_EFULL);
    return 0;
}

int main(void)
{
    const struct xs_io io = { rd, wr, tie, 0 };
    srand(11);
    for (int i = 0; i < MAXN; i++) {
        char b[80];
        static const char *const w[] = { "The ", "Love", "夜", "Song ", "Symphony No. ", "é", "in ", "ラ", "x" };
        int k = 0;
        for (int j = 1 + rand() % 5; j--;) k += sprintf(b + k, "%s", w[rand() % 9]);
        if (rand() % 3) sprintf(b + k, "%d", rand() % 3000);
        name[i] = malloc((size_t)k + 8u);
        strcpy(name[i], b);
    }
    static const unsigned bufs[] = { 4, 5, 8, 17 };
    for (unsigned bi = 0; bi < 4; bi++) {
        B = bufs[bi];
        unsigned run = B * XS_PER, w = B - 1 < 16 ? B - 1 : 16;
        const unsigned ns[] = { 0, 1, 2, 24, 25, 26, run - 1, run, run + 1, 2 * run, w * run - 1, w * run, w * run + 1,
                                w * run + run + 1, 5000 };
        for (unsigned i = 0; i < sizeof ns / sizeof ns[0]; i++) {
            N = ns[i];
            size = xs_sectors(N) ? xs_sectors(N) : 1;    /* not one sector more than promised */
            a0 = 3;
            a1 = a0 + size + 2;
            CHECK(sorted(&io) == 0);
        }
    }
    B = 4; N = 700; size = xs_sectors(N); a0 = 0; a1 = size;
    ops = 0;
    CHECK(sorted(&io) == 0);
    for (uint32_t k = 1, all = ops; k <= all; k++) { ops = 0; fail_at = k; CHECK(sorted(&io) == XS_EIO); }
    fail_at = 0;
    N = size * XS_PER + 1;
    CHECK(sorted(&io) == XS_EFULL);
    for (B = 8; B; B = B == 8 ? 4 : 0) {
        N = MAXN; size = xs_sectors(N); a0 = 0; a1 = size;
        nrd = nwr = crd = cwr = ties = 0;
        CHECK(sorted(&io) == 0);
        printf("%u names, %u-sector buffer: %u reads (%u sectors), %u writes (%u sectors), %u full comparisons\n", N, B,
               crd, nrd, cwr, nwr, ties);
    }
    puts("ok");
    return 0;
}
