/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/names.c, driven by tools/tests/test_names_host.py: collections in tidy and in random
 * order against a plain sort in memory, names that begin alike, the same name in other letters' case, albums of one name
 * by two artists, more alike than the buffer takes, and each read and write failing once. Prints the sectors moved for
 * 20,000 songs in random order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/collate.h"
#include "munix/names.h"

enum { MAXN = 20000, AREA = (MAXN + XS_PER - 1) / XS_PER };
#define CHECK(c) do { if (!(c)) { printf("line %d: %s (case %s)\n", __LINE__, #c, what); exit(1); } } while (0)
static const char *what = "";
static uint8_t disk[2 * AREA * 512];
static uint32_t nrd, nwr, ops, fail_at, cmps, mores, B;
static char text[MAXN][64];                      /* the entries' texts */
static uint64_t hash[MAXN];
static uint32_t nent;
static uint32_t outs[MAXN];
static uint16_t map[MAXN + 1];
static uint32_t nout;

static int rd(void *c, uint32_t s, uint32_t n, void *d)
{
    (void)c;
    CHECK(n && s + n <= 2 * AREA);
    if (++ops == fail_at) return -5;
    nrd += n;
    memcpy(d, disk + s * 512u, n * 512u);
    return 0;
}
static int wr(void *c, uint32_t s, uint32_t n, const void *d)
{
    (void)c;
    CHECK(n && s + n <= 2 * AREA);
    if (++ops == fail_at) return -5;
    nwr += n;
    memcpy(disk + s * 512u, d, n * 512u);
    return 0;
}
static int cmp(void *c, uint32_t a, uint32_t b, int *err)
{
    (void)c;
    CHECK(a < nent && b < nent);
    if (++ops == fail_at) { *err = 1; return 0; }
    cmps++;
    return col_cmp(text[a], text[b]);
}
static int more(void *c, uint32_t ent, uint32_t from, uint8_t *key)
{
    (void)c;
    CHECK(ent < nent);
    if (++ops == fail_at) return -5;
    mores++;
    col_key_from(text[ent], from, key, NM_MORE);
    return 0;
}
static int out(void *c, uint32_t n, uint32_t ent, const uint8_t *key)
{
    (void)c;
    CHECK(col_key_letter(key) == col_letter(text[ent]));
    CHECK(n == nout && ent < nent);
    outs[nout++] = ent;
    return 0;
}

static uint32_t songs, real_names;
static char song[MAXN][64];
static uint64_t seed[MAXN];
static uint32_t of[MAXN];                        /* a song's entry */

static int run(unsigned kind)
{
    static uint32_t buf[17 * 128 + 1];
    static const struct xs_io io = { rd, wr, 0, 0 };
    static const struct nm_io no = { more, cmp, out, 0 };
    static struct nm_table t;
    struct xs x;
    memset(disk, 0xA5, sizeof disk);
    buf[B * 128u] = 0xC0FFEE00u;
    nent = nout = 0;
    nm_begin(&t);
    xs_begin(&x, &io, 0, AREA, AREA, buf, B);
    for (uint32_t i = 0; i < songs; i++) {
        uint8_t k[XS_KEY];
        uint64_t h = nm_hash(seed[i], song[i]);
        unsigned e = kind == NM_NAMES ? nm_find(&t, h) : NM_NONE;
        if (e == NM_NONE) {
            e = nent++;
            strcpy(text[e], song[i]);
            hash[e] = h;
            if (kind == NM_NAMES) { nm_add(&t, h, e); nm_key(song[i], h, k); }
            else col_key(song[i], k);
            int r = xs_add(&x, k, e);
            if (r) return r;
        }
        of[i] = e;
    }
    int r = xs_end(&x);
    if (!r) r = nm_order(&x, &no, kind, &real_names);
    CHECK(buf[B * 128u] == 0xC0FFEE00u);
    if (r || kind == NM_TITLES) return r;
    memset(map, 0xFF, sizeof map);
    for (uint32_t f = 0; f < nent; f += 2048u) {
        uint32_t n = nent - f < 2048u ? nent - f : 2048u;
        map[f + n] = 0xBEEF;                     /* (no name has that number) */
        r = nm_map(&x, f, n, map + f);
        if (r) return r;
        CHECK(map[f + n] == 0xBEEF);
    }
    return 0;
}

static int by_hash(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
/* what must hold: a number for each different name, all of its entries have it, and the names rise; in blocks (more
   alike than fit): only the first letters do */
static void verify(unsigned kind, int blocks)
{
    CHECK(run(kind) == 0 && nout == real_names);
    if (kind == NM_NAMES) {
        static uint64_t h[MAXN];
        uint32_t n = 0;
        memcpy(h, hash, nent * sizeof *h);
        qsort(h, nent, sizeof *h, by_hash);
        for (uint32_t i = 0; i < nent; i++) n += !i || h[i] != h[i - 1u];
        CHECK(n == real_names);
        for (uint32_t i = 0; i < nent; i++) CHECK(map[i] < n && hash[outs[map[i]]] == hash[i]);
    } else {
        static uint8_t seen[MAXN];
        memset(seen, 0, sizeof seen);
        CHECK(real_names == nent);
        for (uint32_t i = 0; i < nout; i++) CHECK(!seen[outs[i]]++);
    }
    for (uint32_t i = 1; i < nout; i++) {
        const char *a = text[outs[i - 1u]], *b = text[outs[i]];
        uint8_t ka[COL_KEY], kb[COL_KEY];
        col_key(a, ka);
        col_key(b, kb);
        CHECK(memcmp(ka, kb, NM_LETTERS) <= 0);
        int c = col_cmp(a, b);
        if (!blocks) CHECK(c <= 0 && (kind == NM_NAMES || c || outs[i - 1u] < outs[i]));
    }
}

static uint32_t rnd_s = 1;
static uint32_t rnd(uint32_t n) { rnd_s = rnd_s * 1103515245u + 12345u; return (rnd_s >> 8) % n; }
static void one(uint32_t i, uint64_t s, const char *name) { strcpy(song[i], name); seed[i] = s; }

int main(void)
{
    char b[64];
    strcpy(b, "  a b  "); nm_trim(b); what = "trim"; CHECK(!strcmp(b, "a b"));
    strcpy(b, "   "); nm_trim(b); CHECK(!*b);
    strcpy(b, ""); nm_trim(b); CHECK(!*b);
    CHECK(nm_hash(NM_SEED, "ABCA z\xC3\x89") == nm_hash(NM_SEED, "abca Z\xC3\x89") && nm_hash(NM_SEED, "a") != nm_hash(NM_SEED, "b"));
    what = "the table";                          /* a name used again stays, the one not used the longest goes */
    static struct nm_table t;
    nm_begin(&t);
    CHECK(nm_find(&t, 0) == NM_NONE);
    for (uint16_t i = 0; i < NM_TABLE; i++) nm_add(&t, 1000u + i, i);
    CHECK(nm_find(&t, 1000u) == 0 && nm_find(&t, 1005u) == 5);
    nm_add(&t, 5000u, 99);
    CHECK(nm_find(&t, 1001u) == NM_NONE && nm_find(&t, 1000u) == 0 && nm_find(&t, 5000u) == 99);
    for (uint16_t i = 2; i < NM_TABLE; i++) CHECK(nm_find(&t, 1000u + i) == i);
    static const uint32_t bufs[] = { 4, 8, 17 };
    for (unsigned q = 0; q < 3; q++) {
        B = bufs[q];
        what = "sizes at the edges";
        static const uint32_t sizes[] = { 0, 1, 2, 24, 25, 26, 63, 64, 65, 128, 1000 };
        for (unsigned s = 0; s < 10; s++) {
            songs = sizes[s];
            for (uint32_t i = 0; i < songs; i++) { snprintf(b, sizeof b, "Name %u", rnd(songs)); one(i, NM_SEED, b); }
            verify(NM_NAMES, 0);
            verify(NM_TITLES, 0);
        }
        what = "alike";                          /* 150 names with 20 first letters the same, in two cases, 3,000 songs */
        songs = 3000;
        for (uint32_t i = 0; i < songs; i++) {
            snprintf(b, sizeof b, rnd(2) ? "Greatest Hits Volume %u" : "GREATEST hits volume %u", rnd(150));
            one(i, NM_SEED, b);
        }
        verify(NM_NAMES, 0);
        CHECK(real_names == 150);
        what = "alike to the 27th letter and beyond";
        for (uint32_t i = 0; i < songs; i++) {
            snprintf(b, sizeof b, "The complete recordings of the band %u", rnd(60));
            one(i, NM_SEED, b);
        }
        verify(NM_NAMES, 0);
        CHECK(real_names == 60);
        what = "albums of one name";             /* by 50 artists */
        for (uint32_t i = 0; i < songs; i++) one(i, nm_hash(NM_SEED, "x") + rnd(50), "Live");
        verify(NM_NAMES, 0);
        CHECK(real_names == 50);
        what = "more alike than fit";
        for (uint32_t i = 0; i < songs; i++) { snprintf(b, sizeof b, "Symphony No. 1, movement %u", i); one(i, NM_SEED, b); }
        verify(NM_NAMES, (B - 2u) * 84u < songs);
        verify(NM_TITLES, (B - 2u) * 84u < songs);
        what = "errors";
        songs = 700;
        for (uint32_t i = 0; i < songs; i++) { snprintf(b, sizeof b, "Some artist %u", rnd(90)); one(i, NM_SEED, b); }
        ops = 0;
        verify(NM_NAMES, 0);
        for (uint32_t f = 1, all = ops; f <= all; f++) { ops = 0; fail_at = f; CHECK(run(NM_NAMES) == XS_EIO); }
        fail_at = 0;
    }
    what = "20,000 in random order";
    B = 8;
    songs = MAXN;
    for (uint32_t i = 0; i < songs; i++) {
        uint32_t a = rnd(1700);
        snprintf(b, sizeof b, "%c%c album %u", 'A' + a % 26, 'a' + a / 26 % 26, a);
        one(i, NM_SEED + a % 534, b);
    }
    nrd = nwr = cmps = mores = 0;
    verify(NM_NAMES, 0);
    CHECK(real_names == 1700);
    printf("random order: %u entries, %u names, %u sectors read, %u written, %u names read, %u comparisons\n", nent, real_names, nrd, nwr, mores, cmps);
    puts("ok");
    return 0;
}
