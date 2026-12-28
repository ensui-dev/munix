/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/idxfile.c, driven by tools/tests/test_idxfile_host.py: copies written over each other
 * from dirty sectors, a power cut before, in and after every write, each read and write failing, writes that go wrong
 * without a word, and every byte of a copy damaged in turn. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/idxfile.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s (at %u)\n", __LINE__, #c, at_op); exit(1); } } while (0)
enum { COPY = 1100, SMALL = 40 };
static uint8_t disk[2 * COPY * 512], keep[sizeof disk], bad[2 * COPY];
static uint32_t copy = SMALL, ops, writes, cut_at, fail_at, wrong_at, at_op;
static int mode, dead;                           /* mode of the cut sector: 0 old, 1 new, 2 mixed, 3 unreadable */

static int rd(void *c, uint32_t s, uint32_t n, void *d)
{
    (void)c;
    CHECK(n && n <= 8u);
    CHECK(n && s + n <= 2 * copy && ((uintptr_t)d & 3u) == 0);
    if (dead || ++ops == fail_at) return -1;
    for (uint32_t i = 0; i < n; i++) if (bad[s + i]) return -1;
    memcpy(d, disk + s * 512, n * 512);
    return 0;
}
static int wr(void *c, uint32_t s, uint32_t n, const void *d)
{
    (void)c;
    CHECK(n && n <= 8u);
    CHECK(n == 1 && s < 2 * copy);
    if (dead || ++ops == fail_at) return -1;
    if (++writes == cut_at) {
        dead = 1;
        if (mode == 1) memcpy(disk + s * 512, d, 512);
        if (mode == 2) memcpy(disk + s * 512, d, 200);
        bad[s] = mode == 3;
        return -1;
    }
    memcpy(disk + s * 512, d, 512);
    bad[s] = 0;
    if (writes == wrong_at) disk[s * 512 + (s * 37) % 512] ^= 4;
    return 0;
}
static const struct ix_io io = { rd, wr, 0 };
static uint32_t b1[129], b2[129], b8[8 * 128 + 1];

static uint8_t byte(unsigned ver, unsigned part, uint32_t i) { return (uint8_t)(i * 7u + (i >> 8) + ver * 31u + part * 101u); }
static uint32_t len(unsigned ver, unsigned part) { return part == 0 ? 2000 + ver % 3 * 548 : part == 1 ? 3000 : part == 2 ? 512 : 100 + ver % 50; }
/* parts 0 and 1 written side by side, 1 taking the rest; then 2 and 5 */
static int build(struct ix *x, unsigned ver)
{
    struct ix_w w;
    struct ix_s s0, s1;
    uint32_t meta[IX_META / 4] = { ver };
    uint8_t t[97];
    int e;
    if ((e = ix_begin(&w, x, b1)) || (e = ix_part_open(&s0, &w, 0, 9, b1)) || (e = ix_part_open(&s1, &w, 1, 0, b2))) return e;
    CHECK(ix_part_open(&(struct ix_s){ 0 }, &w, 3, 1, b8) == IX_EFULL && ix_part_open(&(struct ix_s){ 0 }, &w, 0, 1, b8) == IX_ERANGE);
    uint32_t i0 = 0, i1 = 0;
    while (i0 < len(ver, 0) || i1 < len(ver, 1)) {
        uint32_t k = len(ver, 0) - i0 < 61 ? len(ver, 0) - i0 : 61;
        for (uint32_t i = 0; i < k; i++) t[i] = byte(ver, 0, i0 + i);
        if ((e = ix_put(&s0, t, k))) return e;
        i0 += k;
        k = len(ver, 1) - i1 < 97 ? len(ver, 1) - i1 : 97;
        for (uint32_t i = 0; i < k; i++) t[i] = byte(ver, 1, i1 + i);
        if ((e = ix_put(&s1, t, k))) return e;
        i1 += k;
    }
    if ((e = ix_part_close(&s0)) || (e = ix_part_close(&s1))) return e;
    for (unsigned p = 2; p <= 5; p += 3) {
        if ((e = ix_part_open(&s0, &w, p, p == 2 ? 1 : 0, b1))) return e;
        for (uint32_t i = 0; i < len(ver, p); i++) { t[0] = byte(ver, p, i); if ((e = ix_put(&s0, t, 1))) return e; }
        if ((e = ix_part_close(&s0))) return e;
    }
    return ix_finish(&w, meta, b8);
}
static int check_all(struct ix *x)
{
    uint32_t pos = 0;
    int e;
    while ((e = ix_check(x, &pos, b8)) == 1) { }
    return e;
}
static void is(const struct ix *x, unsigned ver)
{
    uint32_t have = 0;
    uint8_t t[700];
    CHECK(x->cur >= 0 && x->meta[0] == ver);
    for (unsigned p = 0; p <= 5; p++) {
        uint32_t n = p == 3 || p == 4 ? 0 : len(ver, p);
        CHECK(x->part[p].bytes == n);
        for (uint32_t o = 0; o < n; o += 333) {
            uint32_t k = n - o < 700 ? n - o : 700;
            CHECK(ix_read(x, p, o, t, k, b1, &have) == 0);
            for (uint32_t i = 0; i < k; i++) CHECK(t[i] == byte(ver, p, o + i));
        }
        CHECK(ix_read(x, p, n, t, 1, b1, &have) == IX_ERANGE && ix_read(x, p, 0xFFFFFFF0u, t, 32, b1, &have) == IX_ERANGE);
    }
}

int main(void)
{
    struct ix x;
    for (size_t i = 0; i < sizeof disk; i++) disk[i] = (uint8_t)(rand() >> 7);
    b1[128] = b2[128] = b8[1024] = 0xFEEDu;
    CHECK(ix_open(&x, &io, copy, b1) == 0 && x.cur == -1);
    for (unsigned v = 1; v < 9; v++) {
        CHECK(build(&x, v) == 0);
        is(&x, v);
        CHECK(ix_open(&x, &io, copy, b1) == 0 && x.seq == v && check_all(&x) == 0);
        is(&x, v);
    }
    memcpy(keep, disk, sizeof disk);
    writes = ops = 0;
    CHECK(build(&x, 9) == 0);
    uint32_t nw = writes, no = ops;

    unsigned got_new = 0;
    for (at_op = 1; at_op <= nw; at_op++)        /* cuts */
        for (mode = 0; mode < 4; mode++) {
            memcpy(disk, keep, sizeof disk);
            CHECK(ix_open(&x, &io, copy, b1) == 0);
            writes = 0; cut_at = at_op;
            CHECK(build(&x, 9) != 0);
            cut_at = 0; dead = 0;
            CHECK(ix_open(&x, &io, copy, b1) == 0);
            unsigned v = x.meta[0];
            CHECK(v == 8 || (v == 9 && at_op == nw && mode == 1));
            got_new += v == 9;
            is(&x, v);
            CHECK(check_all(&x) == 0);
            CHECK(build(&x, 10) == 0);           /* and the next update works, over what the cut left */
            CHECK(ix_open(&x, &io, copy, b1) == 0 && check_all(&x) == 0);
            is(&x, 10);
            memset(bad, 0, sizeof bad);
        }
    CHECK(got_new == 1);
    for (at_op = 1; at_op <= no; at_op++) {      /* a read or write that fails once: the old copy goes on */
        memcpy(disk, keep, sizeof disk);
        CHECK(ix_open(&x, &io, copy, b1) == 0);
        ops = 0; fail_at = at_op;
        CHECK(build(&x, 9) == IX_EIO);
        fail_at = 0;
        is(&x, 8);
    }
    for (at_op = 1; at_op <= nw; at_op++) {      /* a write that goes wrong: seen when it is read back */
        memcpy(disk, keep, sizeof disk);
        CHECK(ix_open(&x, &io, copy, b1) == 0);
        writes = 0; wrong_at = at_op;
        int e = build(&x, 9);
        wrong_at = 0;
        if (e) { is(&x, 8); continue; }
        CHECK(at_op == 1 || check_all(&x) == 0);             /* (the cleared header may keep a stray bit) */
        is(&x, 9);
    }
    /* damage later: found by the check, or (header, table) the copy is not taken */
    memcpy(disk, keep, sizeof disk);
    CHECK(ix_open(&x, &io, copy, b1) == 0);
    uint32_t from = (uint32_t)x.cur * copy, used = x.used;
    for (at_op = 0; at_op < used * 512; at_op += 41) {
        disk[from * 512 + at_op] ^= 0x10;
        CHECK(ix_open(&x, &io, copy, b1) == 0);
        if (x.meta[0] == 8) {
            int e = check_all(&x);
            CHECK(e == IX_EBAD ? x.cur == -1 : e == 0 && at_op >= 512 && at_op < 1024);   /* (the table's unused end) */
        } else CHECK(at_op < 512 && x.meta[0] == 7);
        disk[from * 512 + at_op] ^= 0x10;
    }
    /* more than one table sector; a copy that is too small */
    copy = COPY;
    memset(disk, 0x5A, sizeof disk);
    CHECK(ix_open(&x, &io, copy, b1) == 0 && x.cur == -1 && check_all(&x) == IX_EBAD);
    struct ix_w w;
    struct ix_s s;
    uint32_t meta[IX_META / 4] = { 0 }, n = 0;
    CHECK(ix_begin(&w, &x, b1) == 0 && ix_part_open(&s, &w, 3, 0, b2) == 0);
    while (ix_put(&s, &n, 4) == 0) n++;
    CHECK(n == (COPY - 3) * 128 && ix_part_close(&s) == 0 && ix_finish(&w, meta, b8) == 0);
    CHECK(ix_open(&x, &io, copy, b1) == 0 && x.cur == 0 && check_all(&x) == 0);
    disk[(COPY - 1) * 512 + 511] ^= 1;
    CHECK(check_all(&x) == IX_EBAD);
    copy = 2;
    CHECK(ix_open(&x, &io, copy, b1) == 0 && ix_begin(&w, &x, b1) == IX_EFULL);
    CHECK(b1[128] == 0xFEEDu && b2[128] == 0xFEEDu && b8[1024] == 0xFEEDu);
    printf("ok\n");
    return 0;
}
