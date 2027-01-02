/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/appdata on a volume image (test_appdata IMAGE START RESULT SEED): apps save and load by a seeded plan, next to a file that
 * isn't theirs. Each save is also cut at each of its writes (the sector old, new, mixed, or unreadable): the app then has its record from before
 * or the new one, whole, all others have theirs, and the next save works. The image at the end goes to RESULT for fsck.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/appdata.h"
#include "munix/crc32.h"

static int checks, bad, step, mode;
static long writes, cut_at = -1, bad_lba = -1;
#define CHECK(c) do { checks++; if (!(c) && bad++ < 20) printf("FAIL line %d: %s (step %d cut %ld mode %d)\n", __LINE__, #c, step, cut_at, mode); } while (0)
static uint8_t *img, *was;
static uint32_t total, start;
static int gone;
static jmp_buf cut;

static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    if (gone || lba >= total || n > total - lba || (bad_lba >= (long)lba && bad_lba < (long)(lba + n))) return -1;
    memcpy(b, img + (size_t)lba * 512u, n * 512u);
    return 0;
}
static uint32_t lo, hi;                          /* where the writes went */
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    if (gone) return -1;
    if (lba <= start || lba >= total || n > total - lba) { bad++; printf("FAIL write outside\n"); return -1; }
    if (lba < lo) lo = lba;
    if (lba + n > hi) hi = lba + n;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *at = img + (size_t)(lba + i) * 512u;
        const uint8_t *from = (const uint8_t *)b + i * 512u;
        if (writes++ == cut_at) {
            if (mode == 1) memcpy(at, from, 512);
            if (mode == 2) memcpy(at, from, 200);
            if (mode == 3) { memcpy(at, from, 300); bad_lba = lba + i; }
            longjmp(cut, 1);
        }
        if (bad_lba == (long)(lba + i)) bad_lba = -1;
        memcpy(at, from, 512);
    }
    return 0;
}

static struct fs_vol v;
static struct appdata_work work;
static const struct appdata_calls calls = APPDATA_CALLS;
static struct appdata a = { &calls, &v, d_write, &work, 0 };
#define APPS ((int)AD_SLOTS + 3)
static struct rec { int have; uint8_t sha; uint32_t n; uint8_t b[APPDATA_MAX]; } r[APPS];

static struct appdata_who who(int i, uint8_t sha)
{
    struct appdata_who w;
    memset(&w, 0, sizeof w);
    snprintf(w.id, sizeof w.id, "org.example.app%d", i);
    memset(w.sha, sha, sizeof w.sha);
    return w;
}
static int is(int i, const struct rec *x)        /* app i's record is x */
{
    static uint8_t b[APPDATA_MAX + 8];
    struct appdata_who w = who(i, x->sha);
    uint32_t n;
    memset(b, 0xA5, sizeof b);
    memset(&work, 0x5A, sizeof work);            /* (nothing of the memory counts for a load) */
    int e = appdata_load(&a, &w, b, APPDATA_MAX, &n);
    if (!x->have) return e == AD_NONE && !n;
    for (unsigned k = 0; k < 8; k++) if (b[APPDATA_MAX + k] != 0xA5) return 0;
    return e == AD_OK && n == x->n && !memcmp(b, x->b, n);
}
static int save(int i, const struct rec *x)
{
    struct appdata_who w = who(i, x->sha);
    memset(&work, 0, sizeof work);
    return appdata_save(&a, &w, x->b, x->n);
}
static void mount(void) { CHECK(fs_mount(&v, d_read, 0, start, total - start) == 0); }

/* fills what no file uses; how many sectors that were */
static uint32_t free_space(uint8_t with)
{
    uint32_t n = 0;
    for (uint32_t s = v.data_lba + v.spc * (v.spc > 64u ? 8u : 64u); s < total; s++) {
        uint8_t *p = img + (size_t)s * 512u;
        for (int i = 0; i < 512; i++) if (p[i]) goto used;
        memset(p, with, 512);
        n++;
used:   ;
    }
    return n;
}
static void with_cuts(int i, const struct rec *x)
{
    size_t size = (size_t)total * 512u;
    memcpy(was, img, size);
    writes = 0;
    cut_at = -1;
    CHECK(save(i, x) == AD_OK);
    long all = writes;
    memcpy(img, was, size);
    for (long c = 0; c < all; c++) {
        for (mode = 0; mode < 4; mode++) {
            if (all > 200 && c % 37 && c < all - 12) continue;    /* (the first save makes the file) */
            writes = 0;
            cut_at = c;
            mount();
            if (!setjmp(cut)) { (void)save(i, x); CHECK(0); }
            cut_at = -1;
            if (mode == 3 && !step) {            /* a sector of the FAT or of a folder can't be read: an error, never a record that isn't there */
                static uint8_t b[APPDATA_MAX];
                struct appdata_who w = who(i, x->sha);
                uint32_t n;
                int e = fs_mount(&v, d_read, 0, start, total - start);
                if (!e) e = appdata_load(&a, &w, b, sizeof b, &n);
                CHECK(e < 0 || e == AD_NONE || (e == AD_OK && n == x->n && !memcmp(b, x->b, n)));
                memcpy(img, was, size);
                bad_lba = -1;
                continue;
            }
            mount();
            CHECK(is(i, &r[i]) || is(i, x));
            for (int k = 0; k < APPS; k += 1 + k / 3) if (k != i) CHECK(is(k, &r[k]));
            struct rec y = { 1, x->sha, 7, { 1, 2, 3, 4, 5, 6, 7 } };
            int e = save(i, &y);
            CHECK(e == AD_OK && is(i, &y));
            memcpy(img, was, size);
            bad_lba = -1;
        }
    }
    mount();
}

int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    total = (uint32_t)(ftell(f) / 512);
    rewind(f);
    start = (uint32_t)atoi(argv[2]);
    srand((unsigned)atoi(argv[4]));
    img = malloc((size_t)total * 512u);
    was = malloc((size_t)total * 512u);
    if (!img || !was || fread(img, 512, total, f) != total) return 2;
    fclose(f);
    lo = total;
    mount();
    uint32_t n;
    static struct rec x;
    struct appdata_who w0 = who(0, 1);
    CHECK(is(0, &r[0]));                         /* no folder, no file: nothing is written for a load */
    CHECK(writes == 0);

    /* a file of somebody else's under that name: of another size, it is replaced */
    memset(&work, 0, sizeof work);
    struct fs_entry home;
    struct fsw_file o;
    static uint32_t ones[128];
    memset(ones, 0xFF, sizeof ones);
    CHECK(free_space(0xEE) > 2u * AD_SECTORS);   /* what the user has deleted */
    CHECK(!fsw_open(&work.w, &v, d_write, work.buf, AD_HALF) && !fsw_mkdir(&work.w, 0, FS_HOME, &home) &&
          !fsw_create(&work.w, &home, APPDATA_NAME, 3, &o) && !fsw_over(&work.w, &o, 0, 1, ones) &&
          !fsw_create(&work.w, 0, "OTHER.BIN", 9, &o) && !fsw_over(&work.w, &o, 8, 1, ones));
    uint32_t other = o.lba + 8;
    CHECK(is(0, &r[0]));

    for (step = 0; step < 90; step++) {
        int i = step < (int)AD_SLOTS ? step : rand() % APPS;
        x.have = 1;
        x.sha = r[i].have ? r[i].sha : (uint8_t)(i + 1);
        x.n = step % 7 == 3 ? 0 : step % 7 == 5 ? APPDATA_MAX : step % 7 == 6 ? 512u * (unsigned)(1 + rand() % 7) : (unsigned)rand() % APPDATA_MAX;
        for (uint32_t k = 0; k < x.n; k++) x.b[k] = (uint8_t)rand();
        if (i >= (int)AD_SLOTS) {
            CHECK(save(i, &x) == AD_FULL && is(i, &r[i]));
            continue;
        }
        if (step == 0 || step == 5 || step > 84) with_cuts(i, &x);
        uint32_t ch = v.changes;
        lo = total;
        hi = 0;
        writes = 0;
        CHECK(save(i, &x) == AD_OK);
        if (!step) {                             /* nothing of that is in the new file */
            uint32_t old = 0;
            memset(&work, 0, sizeof work);
            CHECK(!fsw_open(&work.w, &v, d_write, work.buf, AD_HALF) && !fsw_find(&work.w, &home, APPDATA_NAME, &o) && o.sectors == AD_SECTORS);
            for (uint32_t k = 0; k < AD_SECTORS * 512u; k++) old += img[(size_t)o.lba * 512u + k] == 0xEE && img[(size_t)o.lba * 512u + (k ^ 1u)] == 0xEE;
            CHECK(!old);
        }
        if (step) CHECK(writes == (long)((x.n + 511) / 512 + 1) && hi - lo <= AD_SECTORS && v.changes == ch);
        r[i] = x;
        for (int k = 0; k < APPS; k++) CHECK(is(k, &r[k]));
        CHECK(!memcmp(img + (size_t)other * 512u, ones, 512));
    }
    step = 1000;
    /* another app file with the same id: nothing of it, until the user agreed */
    struct rec y = r[2];
    y.sha = 200;
    struct appdata_who w = who(2, 200);
    static uint8_t b[APPDATA_MAX];
    CHECK(appdata_load(&a, &w, b, sizeof b, &n) == AD_OTHER && n == 0);
    writes = 0;
    CHECK(save(2, &y) == AD_OTHER && !writes && is(2, &r[2]));
    a.yes = 1;
    CHECK(appdata_load(&a, &w, b, sizeof b, &n) == AD_OK && n == r[2].n && !memcmp(b, r[2].b, n));
    y.n = 100;
    CHECK(save(2, &y) == AD_OK);
    a.yes = 0;
    r[2] = y;
    CHECK(is(2, &y));
    w = who(2, 3);
    CHECK(appdata_load(&a, &w, b, sizeof b, &n) == AD_OTHER);
    /* too long, no room, no write function, no card */
    static uint8_t big[APPDATA_MAX + 1];
    memset(&work, 0, sizeof work);
    CHECK(appdata_save(&a, &w0, big, APPDATA_MAX + 1u) == FSW_EPARAM);
    memset(b, 9, sizeof b);
    CHECK(appdata_load(&a, &w0, b, r[0].n - 1u, &n) == FSW_EPARAM && n == r[0].n && b[0] == 9);
    a.write = 0;
    CHECK(save(0, &r[0]) == FSW_EROFS);
    a.write = d_write;
    gone = 1;
    CHECK(appdata_load(&a, &w0, b, sizeof b, &n) < 0 && save(0, &r[0]) < 0);
    gone = 0;
    CHECK(is(0, &r[0]));
    /* anything at all in the file: no crash, and nothing longer than it may be. Then it works again */
    uint32_t at = 0;                             /* the file: where the first head with its mark lies */
    for (uint32_t s = start; s < total && !at; s++) if (!memcmp(img + (size_t)s * 512u, "MAD1", 4)) at = s;
    CHECK(at != 0);
    for (step = 2000; step < 2400; step++) {
        memcpy(was, img, (size_t)total * 512u);
        for (int k = 0; k < 1 + step % 9; k++) img[((size_t)at + (unsigned)rand() % AD_DATA) * 512u + (unsigned)rand() % 120u] = (uint8_t)rand();
        if (step % 5 == 0) for (uint32_t k = 0; k < AD_DATA * 512u; k++) img[(size_t)at * 512u + k] = (uint8_t)rand();
        int i = rand() % (int)AD_SLOTS;
        w = who(i, r[i].sha);
        int e = appdata_load(&a, &w, b, sizeof b, &n);
        CHECK(n <= APPDATA_MAX && (e == AD_OK || !n));
        e = save(i, &r[i]);
        CHECK(e == AD_OK || e == AD_FULL);
        if (e == AD_OK) CHECK(is(i, &r[i]));
        if (step != 2399) memcpy(img, was, (size_t)total * 512u);
    }
    f = fopen(argv[3], "r+b");
    if (!f || fwrite(img + (size_t)start * 512u, 512, total - start, f) != total - start) return 2;
    fclose(f);
    printf("%s %d checks\n", bad ? "FAILED" : "PASS", checks);
    return bad != 0;
}
