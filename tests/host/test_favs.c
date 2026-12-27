/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/library/favs.c on the host (tools/tests/test_favs_host.py): what is the same song; adding, removing, the
 * list; a power cut at every sector written, the sector left old, new, mixed or unreadable; a half lost after a move,
 * then more changes (its old log must not come back); a full list; a failing or newer area; random runs of all of it.
 * After every restart the list must be one that existed: no older than the last one kept.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/favs.h"
#include "munix/libid.h"

static int fails;
static long checks;
#define CHECK(c) do { checks++; if (!(c)) { if (fails++ < 20) printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* ---- the flash --------------------------------------------------------------------------------------------------- */
enum { CUT_OLD, CUT_NEW, CUT_MIXED, CUT_LOST, CUTS };
#define N AREA_FAV_COUNT
static struct { uint8_t d[N][512]; uint8_t lost[N]; } fl, saved;
static long wr_count, cut_at = -1;
static int liar;                                 /* a header is written, but the flash says it was not */
static int cut_how, dead, werr_pct, flip_pct, calls_w, calls_r;

static int a_read(void *c, uint32_t s, uint32_t n, void *b)
{
    (void)c;
    if (!n || n > AREA_MAX || s + n > N || ((uintptr_t)b & 7)) { CHECK(!"read range"); return AREA_ERANGE; }
    calls_r++;
    for (uint32_t i = 0; i < n; i++) {
        if (dead || fl.lost[s + i]) return AREA_EIO;
        memcpy((uint8_t *)b + 512 * i, fl.d[s + i], 512);
    }
    return AREA_OK;
}
static int a_write(void *c, uint32_t s, uint32_t n, const void *b)
{
    (void)c;
    if (n != 1 || s >= N || ((uintptr_t)b & 3)) { CHECK(!"write range"); return AREA_ERANGE; }
    if (dead) return AREA_EIO;
    calls_w++;
    if (cut_at >= 0 && wr_count++ == cut_at) {
        dead = 1;
        if (cut_how == CUT_NEW) { memcpy(fl.d[s], b, 512); fl.lost[s] = 0; }
        if (cut_how == CUT_MIXED) { unsigned k = 1u + (unsigned)rand() % 511u; memcpy(fl.d[s], b, k); fl.lost[s] = 0; }
        if (cut_how == CUT_LOST) fl.lost[s] = 1;
        return AREA_EIO;
    }
    if (rand() % 100 < werr_pct) {               /* refused; what it left is open */
        int k = rand() % 3;
        if (k == 1) { memcpy(fl.d[s], b, 512); fl.lost[s] = 0; }
        if (k == 2) { memcpy(fl.d[s], b, 200); fl.lost[s] = 0; }
        return AREA_EIO;
    }
    memcpy(fl.d[s], b, 512);
    fl.lost[s] = 0;
    if (liar && s % FAV_HALF == 0 && ((const uint32_t *)b)[0]) return AREA_EIO;
    if (rand() % 100 < flip_pct) fl.d[s][rand() % 512] ^= 4;
    return AREA_OK;
}
static struct area ar = { N, a_read, a_write, 0 };

/* ---- the model: every list there was ------------------------------------------------------------------------------ */
#define SONGS 40
#define STATES 4096
static uint64_t hist[STATES];                    /* bit i: song i */
static int nhist, kept_at;
static struct fav_store f;
static _Alignas(8) uint32_t buf[128];

static struct fav_rec song(int i)
{
    struct fav_rec r = { 0 };
    r.id = lib_song_id(lib_folder_id(LIB_ROOT_ID, 7u * (unsigned)i), 1000u + (unsigned)i);
    r.name = 1000u + (unsigned)i; r.size = 5000u + (unsigned)i; r.vol = 7;
    return r;
}
static uint64_t state(void)
{
    uint64_t m = 0;
    struct fav_rec all[SONGS];
    for (int i = 0; i < SONGS; i++) all[i] = song(i);
    for (int i = 0; i < SONGS; i += 20) {
        uint32_t is;
        if (fav_find(&f, all + i, 20, &is, buf)) return ~0ull;
        m |= (uint64_t)is << i;
    }
    /* the list says the same, each once, in the order added */
    uint64_t l = 0;
    uint32_t pos = 0, n = 0, last = 0;
    struct fav_rec r;
    int e;
    while ((e = fav_next(&f, &pos, &r, buf)) > 0) {
        int i = (int)r.name - 1000;
        CHECK(i >= 0 && i < SONGS && !(l >> i & 1) && (n == 0 || r.order > last) && r.flags == 0);
        l |= 1ull << i; last = r.order; n++;
    }
    CHECK(e == 0 && l == m && n == f.total);
    return m;
}
static void start_model(void) { hist[0] = state(); nhist = 1; kept_at = 0; }
static void mark(void) { kept_at = nhist - 1 - (f.nchg - f.kept); }
static int toggle(int i)
{
    uint64_t m = hist[nhist - 1];
    int on = !(m >> i & 1);
    struct fav_rec r = song(i);
    int e = fav_set(&f, &r, on, buf);
    if (e == FAV_OK) { hist[nhist++] = m ^ 1ull << i; if (nhist == STATES) abort(); }
    return e;
}
static int step(void)
{
    int w = calls_w, r = calls_r, e = fav_work(&f);
    CHECK(calls_w - w <= 1 && calls_r - r <= 4);  /* one sector written, read back, and one source sector */
    if (!dead) mark();
    return e;
}
static void settle(void) { for (int i = 0; i < 2000; i++) { int e = step(); if (e == FAV_IDLE || e == FAV_NEVER) return; } CHECK(!"settles"); }
/* restart: the list is one of those between the last one kept and the last one asked for */
static void restart(int oldest)
{
    dead = 0; cut_at = -1;
    fav_open(&f, &ar);
    uint64_t m = state();
    int ok = 0;
    for (int k = oldest; k < nhist; k++) ok |= hist[k] == m;
    CHECK(ok);
    CHECK(!f.rdonly);
    hist[0] = m; nhist = 1; kept_at = 0;
}
static void fresh(int junk)
{
    for (unsigned i = 0; i < N; i++) for (int j = 0; j < 512; j++) fl.d[i][j] = junk ? (uint8_t)rand() : 0xFF;
    memset(fl.lost, 0, sizeof fl.lost);
    dead = 0; cut_at = -1; werr_pct = flip_pct = 0;
    fav_open(&f, &ar);
    CHECK(!f.rdonly && f.total == 0 && state() == 0);
    start_model();
}

/* ---- tests ------------------------------------------------------------------------------------------------------- */
static void same_song(void)
{
    fresh(1);
    struct fav_rec a = song(1), b;
    uint32_t is;
    CHECK(fav_set(&f, &a, 1, buf) == FAV_OK && f.total == 1);
    CHECK(fav_set(&f, &a, 1, buf) == FAV_OK && f.total == 1 && f.nchg == 1);
#define IS(want) do { CHECK(fav_find(&f, &b, 1, &is, buf) == FAV_OK && is == (want)); } while (0)
    for (int stored = 0; stored < 2; stored++) {
        b = a; b.vol = 9; IS(1);                 /* another card, the same path and size */
        b = a; b.size++; IS(1);                  /* tags edited */
        b = a; b.id++; IS(1);                    /* moved */
        b = a; b.vol = 9; b.size++; IS(0);       /* another card's song at the same path */
        b = a; b.id++; b.size++; IS(0);
        b = a; b.id++; b.vol = 9; IS(0);
        b = a; b.id++; b.name++; IS(0);
        while (fav_work(&f) != FAV_IDLE) { }
        CHECK(f.nchg == 0 && f.count == 1);
    }
    b = a; b.id++;                               /* taking away the copy takes the song */
    CHECK(fav_set(&f, &b, 0, buf) == FAV_OK && f.total == 0);
    IS(0);
    CHECK(fav_set(&f, &b, 0, buf) == FAV_OK && f.nchg == 1);
    /* the ids: a level's order counts, a folder is no song; stored on flash, so the values stay as they are */
    CHECK(lib_folder_id(lib_folder_id(LIB_ROOT_ID, 1), 2) != lib_folder_id(lib_folder_id(LIB_ROOT_ID, 2), 1));
    CHECK(lib_folder_id(LIB_ROOT_ID, 1) != lib_song_id(LIB_ROOT_ID, 1));
    CHECK(lib_song_id(lib_folder_id(LIB_ROOT_ID, 0x11223344u), 0x55667788u) == 0x5e016484a6acad8ull);
    /* FNV-1a: the published hash of "a" */
    CHECK(lib_id_byte(LIB_ROOT_ID, 'a') == 0xaf63dc4c8601ec8cull);
}

/* a fixed run of changes with a cut at every write, all four outcomes; then more changes and another restart */
static void cuts(void)
{
    for (int from = 0; from < 2; from++) {
        fresh(1);
        srand(5);
        for (int i = 0; i < from * 27; i++) { CHECK(toggle(i % SONGS) == FAV_OK); settle(); }
        saved = fl;
        for (long at = 0;; at++) {
            int ended = 0;
            for (int how = 0; how < CUTS; how++) {
                fl = saved;
                dead = 0; cut_at = -1;
                fav_open(&f, &ar);
                start_model();
                wr_count = 0; cut_at = at; cut_how = how;
                for (int c = 0; c < 34 && !dead; c++) {
                    CHECK(toggle((c * 7 + how) % SONGS) == FAV_OK);
                    if (c % 5 == 4) CHECK(toggle((c * 3) % SONGS) == FAV_OK);
                    for (int s = 0; s < 400 && !dead; s++) if (step() == FAV_IDLE) break;
                }
                ended |= !dead;
                restart(kept_at);
                for (int c = 0; c < 18; c++) { CHECK(toggle((c * 11) % SONGS) == FAV_OK); settle(); }
                restart(kept_at);
            }
            if (ended) break;
        }
    }
}

/* a half that was the later one becomes unreadable or wrong: back to the older list; its log must not return, nor may
   the half itself when it can be read again */
static void lost_half(void)
{
    for (int how = 0; how < 4; how++)
        for (int more = 1; more < 40; more++) {
            fresh(0);
            for (int i = 0; f.moves < 3; i++) { CHECK(toggle(i % SONGS) == FAV_OK); settle(); }
            for (int i = 0; i < 6; i++) { CHECK(toggle((i * 5) % SONGS) == FAV_OK); settle(); }
            uint32_t h = f.cur ? FAV_HALF : 0, s = how & 2 ? h + 1 : h;
            if (how & 1) fl.lost[s] = 1; else { fl.d[s][0] ^= 1; fl.d[s][8] ^= 1; }   /* a record's id and name; the header */
            restart(0);
            for (int i = 0; i < more; i++) {
                CHECK(toggle((i * 3) % SONGS) == FAV_OK);
                settle();
                if (how & 1 && i == 0) fl.lost[s] = 0;   /* readable again */
            }
            restart(kept_at);
        }
}

/* the later half can't be read at the start and can again right after it: while it is being replaced, with a cut at
   every write, it must not win over a change kept since. Until one is kept, its own list is right too */
static void comes_back(void)
{
    for (int what = 0; what < 2; what++)
        for (int logged = 0; logged < 8; logged += 7) {
            fresh(0);
            for (int i = 0; f.moves < 4; i++) { CHECK(toggle((i * 3) % SONGS) == FAV_OK); settle(); }
            for (int i = 0; i < logged; i++) { CHECK(toggle((i * 5) % SONGS) == FAV_OK); settle(); }
            uint64_t later = hist[nhist - 1];
            uint32_t s = (f.cur ? FAV_HALF : 0) + (uint32_t)what;
            saved = fl;
            for (long at = 0;; at++) {
                int ended = 0;
                for (int how = 0; how < CUTS; how++) {
                    fl = saved;
                    dead = 0; cut_at = -1;
                    fl.lost[s] = 1;
                    fav_open(&f, &ar);
                    start_model();
                    CHECK(!f.rdonly && (hist[0] == later) == !logged);   /* (nothing logged: the older half has it all) */
                    fl.lost[s] = 0;
                    wr_count = 0; cut_at = at; cut_how = how;
                    for (int c = 0; c < 3 && !dead; c++) {
                        CHECK(toggle((c * 7 + 1) % SONGS) == FAV_OK);
                        for (int n = 0; n < 400 && !dead; n++) if (step() == FAV_IDLE) break;
                    }
                    ended |= !dead;
                    if (!kept_at) hist[nhist++] = later;
                    restart(kept_at);
                }
                if (ended) break;
            }
        }
}

/* a move's header that seems refused and is there after all: no later change may go where it does not count */
static void header_landed(void)
{
    for (int how = 0; how < 3; how++) {
        fresh(0);
        for (int i = 0; f.moves < 2; i++) { CHECK(toggle((i * 3) % SONGS) == FAV_OK); settle(); }
        uint32_t moves = f.moves, errors = f.errors;
        int left = -1;
        liar = 1;
        for (int i = 0; left != 0; i++) {
            if (left < 0) CHECK(toggle((i * 3 + 1) % SONGS) == FAV_OK);
            for (int n = 0; n < 400 && left != 0; n++) {
                int e = step();
                if (f.errors > errors && left < 0) left = how == 0 ? 3 : 1;   /* all tries fail, or only the first */
                if (left > 0) left = how == 0 ? e != FAV_RETRY : 0;
                if (e == FAV_IDLE) break;
            }
        }
        CHECK(f.moves == moves);
        if (how == 1) { CHECK(fav_flush(&f)); mark(); }
        liar = 0;
        CHECK(toggle(5) == FAV_OK);
        for (int n = 0; n < 400 && fav_unkept(&f); n++) step();
        CHECK(!fav_unkept(&f));
        restart(kept_at);
    }
}

static void full(void)
{
    fresh(0);
    struct fav_rec r;
    for (uint32_t i = 0; i < FAV_MAX; i++) {
        r = song((int)i);
        CHECK(fav_set(&f, &r, 1, buf) == FAV_OK);
        while (fav_work(&f) != FAV_IDLE) { }
    }
    r = song(FAV_MAX);
    CHECK(f.total == FAV_MAX && fav_set(&f, &r, 1, buf) == FAV_EFULL);
    r = song(77);
    CHECK(fav_set(&f, &r, 0, buf) == FAV_OK && f.total == FAV_MAX - 1);
    r = song(FAV_MAX);
    CHECK(fav_set(&f, &r, 1, buf) == FAV_OK && fav_flush(&f));
    fav_open(&f, &ar);
    uint32_t is, pos = 0, n = 0;
    CHECK(f.total == FAV_MAX && fav_find(&f, &r, 1, &is, buf) == 0 && is == 1);
    r = song(77);
    CHECK(fav_find(&f, &r, 1, &is, buf) == 0 && is == 0);
    while (fav_next(&f, &pos, &r, buf) > 0) n++;
    CHECK(n == FAV_MAX);
    /* the longest move, in writes */
    calls_w = 0;
    for (int i = 0; i < 12; i++) { r = song(i); CHECK(fav_set(&f, &r, 0, buf) == FAV_OK); while (fav_work(&f) != FAV_IDLE) { } }
    CHECK(f.total == FAV_MAX - 12);
    printf("full list: %d writes for 12 changes and a move\n", calls_w);
}

/* an empty half is made ahead: the first favourite then takes one sector, as any other */
static void ahead(void)
{
    fresh(1);
    int w0 = calls_w;
    settle();
    int all = calls_w - w0;
    CHECK(f.cur >= 0 && f.total == 0 && all > 2 && all < 25);
    CHECK(fav_work(&f) == FAV_IDLE && calls_w == w0 + all);      /* once */
    fav_open(&f, &ar);
    settle();
    CHECK(calls_w == w0 + all);                  /* nor after a restart */
    w0 = calls_w;
    CHECK(toggle(1) == FAV_OK && step() == FAV_IDLE && calls_w == w0 + 1 && !fav_unkept(&f));
    restart(kept_at);
    CHECK(f.total == 1);
    for (int at = 0; at < all; at++) {           /* a favourite set meanwhile, and power cuts */
        fresh(1);
        for (int i = 0; i < at; i++) step();
        CHECK(toggle(2) == FAV_OK);
        w0 = calls_w;
        while (fav_unkept(&f)) step();
        CHECK(calls_w - w0 <= all + 1);          /* the rest of it, and the change */
        restart(kept_at);
        CHECK(f.total == 1);
        for (cut_how = 0; cut_how < CUTS; cut_how++) {
            fresh(1);
            wr_count = 0; cut_at = at;
            for (int i = 0; i < 60 && !dead; i++) step();
            restart(0);
            CHECK(f.total == 0);
            CHECK(toggle(3) == FAV_OK);
            settle();
            restart(kept_at);
            CHECK(f.total == 1);
        }
    }
    fresh(1);                                    /* a flash that takes nothing: tried a few times, then left alone */
    werr_pct = 100;
    int n = 0;
    while (fav_work(&f) != FAV_IDLE) CHECK(++n < 200);
    w0 = calls_w;
    CHECK(fav_work(&f) == FAV_IDLE && calls_w == w0);
    CHECK(toggle(1) == FAV_OK && fav_work(&f) != FAV_IDLE && calls_w > w0);        /* a favourite is worth another try */
    werr_pct = 0;
    settle();
    restart(kept_at);
    CHECK(f.total == 1);
}

static void refusals(void)
{
    /* no area: changes stay in RAM, and it says so */
    struct area none = { 0, a_read, a_write, 0 };
    fav_open(&f, &none);
    struct fav_rec r = song(3);
    uint32_t is;
    int r0 = calls_r, w0 = calls_w;
    CHECK(f.rdonly && fav_work(&f) == FAV_IDLE && fav_set(&f, &r, 1, buf) == FAV_OK);
    CHECK(fav_find(&f, &r, 1, &is, buf) == FAV_OK && is == 1 && fav_work(&f) == FAV_NEVER && !fav_flush(&f));
    CHECK(calls_r == r0 && calls_w == w0);
    for (int i = 4; i < 7; i++) { r = song(i); CHECK(fav_set(&f, &r, 1, buf) == FAV_OK); }
    r = song(9);
    CHECK(fav_set(&f, &r, 1, buf) == FAV_EBUSY);
    /* a newer format, and an area that does not answer: nothing written */
    fresh(0);
    CHECK(toggle(1) == FAV_OK); settle();
    uint32_t *h = (uint32_t *)fl.d[f.cur ? FAV_HALF : 0];
    h[1] = 2; h[127] = 0;
    extern uint32_t munix_crc32(uint32_t, const void *, uint32_t);
    h[127] = munix_crc32(0, h, 508);
    for (int k = 0; k < 2; k++) {
        if (k) fl.lost[0] = fl.lost[FAV_HALF] = 1;
        w0 = calls_w;
        fav_open(&f, &ar);
        r = song(2);
        CHECK(f.rdonly && f.total == 0 && fav_set(&f, &r, 1, buf) == FAV_OK && fav_work(&f) == FAV_NEVER && calls_w == w0);
    }
    /* the only list's records can't be read: not written over */
    fresh(0);
    CHECK(toggle(1) == FAV_OK); settle();
    fl.lost[(f.cur ? FAV_HALF : 0) + 1] = 1;
    fav_open(&f, &ar);
    CHECK(f.rdonly);
}

/* anything in any order: refused and wrong writes, cuts, switching off, sectors that go bad for a while */
static void at_random(int rounds)
{
    for (int k = 0; k < rounds; k++) {
        srand((unsigned)k + 1000);
        fresh(k & 1);
        int harsh = k % 3;
        for (int run = 0; run < 12; run++) {
            werr_pct = harsh ? rand() % 25 : 0;
            flip_pct = harsh ? rand() % 10 : 0;
            if (rand() % 2) { cut_at = rand() % 120; wr_count = 0; cut_how = rand() % CUTS; }
            for (int c = rand() % 40; c && !dead; c--) {
                int e = toggle(rand() % SONGS);
                CHECK(e == FAV_OK || (e == FAV_EBUSY && f.nchg - f.kept == FAV_PEND));
                for (int s = rand() % 30; s && !dead; s--) step();
            }
            if (!dead && rand() % 2) { int all = fav_flush(&f); if (!dead) { mark(); CHECK(harsh || cut_at >= 0 || all); CHECK(all == !fav_unkept(&f)); } }
            werr_pct = flip_pct = 0;
            restart(kept_at);
        }
    }
}

int main(void)
{
    same_song();
    ahead();
    refusals();
    full();
    lost_half();
    comes_back();
    header_landed();
    cuts();
    at_random(1200);
    if (fails) { printf("%d of %ld checks failed\n", fails, checks); return 1; }
    printf("ok %ld checks, store %zu bytes\n", checks, sizeof f);
    return 0;
}
