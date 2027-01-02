/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/library/libfile.c on a volume image, driven by tools/tests/test_libfile_host.py: test_libfile IMAGE KIND [OUT]
 *   new     no file yet: made; cut at every write (of many: some) in four ways and made again; found after a restart, by a card that can't be
 *           written to as well; an old index in the free space is not taken for this one; the result to OUT
 *   again   the image has the file in a state a computer may leave (pieces, another size): made anew
 *   costs   what a cut after each write leaves unused, for a new file and a larger one, and many cuts in a row
 *   refused prints what lf_make says */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/libfile.h"
#include "munix/libbuild.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s (cut %ld, mode %d)\n", __LINE__, #c, cut_at, mode); exit(1); } } while (0)
static uint8_t *img;
static uint32_t total;
static long writes, cut_at = -1, bad_lba = -1, reads, rfail = -1;
static int mode, no_writes;
static jmp_buf cut;
static struct { uint32_t lba; uint8_t was[512]; } undo[1600000];
static unsigned nundo;
static int d_read(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    CHECK(n && lba < total && n <= total - lba);
    if (reads++ == rfail || (bad_lba >= (long)lba && bad_lba < (long)(lba + n))) return -1;
    memcpy(b, img + (size_t)lba * 512u, n * 512u);
    return 0;
}
static int d_write(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    CHECK(!no_writes && lba && lba < total && n <= total - lba);
    int plain = (cut_at < writes || cut_at >= writes + (long)n) && (bad_lba < (long)lba || bad_lba >= (long)(lba + n));
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *at = img + (size_t)(lba + i) * 512u;
        const uint8_t *from = (const uint8_t *)b + i * 512u;
        CHECK(nundo < sizeof undo / sizeof *undo);
        undo[nundo].lba = lba + i;
        memcpy(undo[nundo++].was, at, 512);
        if (plain) { writes++; memcpy(at, from, 512); continue; }
        if (writes++ == cut_at) {
            if (mode) memcpy(at, from, mode == 1 ? 512 : 200);
            if (mode == 3) bad_lba = lba + i;
            longjmp(cut, 1);
        }
        if (bad_lba == (long)(lba + i)) bad_lba = -1;
        memcpy(at, from, 512);
    }
    return 0;
}
static void back(void) { while (nundo) { nundo--; memcpy(img + (size_t)undo[nundo].lba * 512u, undo[nundo].was, 512); } bad_lba = -1; }

static struct fs_vol v;
static struct fsw w;
static struct lf l;
static struct fs_dir dir;
static struct fs_entry ent;
static uint32_t win[8 * 128 + 2], sec[128];
static int start(void)                           /* switched on */
{
    memset(&l, 0, sizeof l);
    memset(&w, 0, sizeof w);
    CHECK(fs_mount(&v, d_read, 0, 0, total) == FS_OK);
    l.v = &v;
    l.serial = 0x1234ABCDu;
    l.vsectors = 1000000000u;
    l.w = &w;
    l.write = d_write;
    return lf_open(&l, &dir, &ent);
}
static uint32_t want;
static int cut_no;
/* the write to cut at after cut c: of `made` writes that make the file (many: some, and the last 90), and of those that clear
   it, up to `all`, a dozen and the last few */
static long next_cut(long c, long made, long all)
{
    if (c < made) return c + (made > 500 && c < made - 90 ? 1 + (made - 90) / 60 : 1);
    return c + (c < all - 4 ? (all - 4 - c < 1 + (all - made) / 12 ? all - 4 - c : 1 + (all - made) / 12) : 1);
}
#define WIN ((uint32_t *)(((uintptr_t)win + 7u) & ~(uintptr_t)7u))
static int bare(int *fresh) { return lf_make(&l, &dir, &ent, WIN, 8, want, fresh); }
static int quick;                               /* the clearing's last sectors only: for the hundreds of times when it isn't what is tested */
static long made_at;                             /* writes, when the file was made and nothing cleared */
static int make(int *fresh)
{
    int e = bare(fresh);
    made_at = writes;
    if (!e && l.bare) {
        CHECK(*fresh);
        static uint32_t big[128 * 128];          /* (the player takes 8 sectors: quicker here, cut at every sector all the same) */
        if (quick && l.clean < l.sectors - 17u) l.clean = l.sectors - 17u;
        while ((e = lf_clear(&l, &l.io, big, 128)) > 0) { }
        if (e) l.f.sectors = l.lba = 0;          /* (given up, in these tests) */
    }
    return e;
}
#define STALE 0xA5C3A5C3u                        /* what was in the free space */
static int stale(uint32_t lba, uint32_t n)       /* sectors with a word of it */
{
    int k = 0;
    for (uint32_t s = 0; s < n; s++) {
        /* (put there by whole sectors, or at word 5; a write cut off leaves the end of one) */
        const uint32_t *p = (const uint32_t *)(const void *)(img + (size_t)(lba + s) * 512u);
        k += p[0] == STALE || p[5] == STALE || p[127] == STALE;
    }
    return k;
}
static int index_in_it(void)
{
    struct ix x;
    CHECK(ix_open(&x, &l.io, l.copy, sec) == IX_OK);
    return x.cur;
}
static void put_index(void)                      /* a small valid index */
{
    static uint32_t b1[128], b2[8 * 128], meta[IX_META / 4u];
    struct ix x;
    struct ix_w iw;
    struct ix_s s;
    CHECK(ix_open(&x, &l.io, l.copy, sec) == IX_OK && ix_begin(&iw, &x, b2) == IX_OK);
    CHECK(ix_part_open(&s, &iw, 0, 4, b1) == IX_OK && ix_put(&s, "hello", 5) == IX_OK && ix_part_close(&s) == IX_OK);
    CHECK(ix_finish(&iw, meta, b2) == IX_OK);
}

/* a card that outgrew its file: the small one goes, the large one comes; cut anywhere, what is there afterwards is the old
   file as it was, or none. Then other cards' files beside it, and too little room in one piece */
static void grow(void)
{
    int fresh, e;
    CHECK(start() == LF_NONE && make(&fresh) == LF_OK && l.sectors == LF_MIN && l.asked == LF_MIN);
    put_index();
    nundo = 0;                                   /* (from here on) */
    want = 3u * LF_MIN;
    writes = 0;
    CHECK(make(&fresh) == LF_OK && fresh && l.sectors == want && l.asked == want && index_in_it() < 0);
    long all = writes, made = made_at;
    CHECK(start() == LF_OK && l.sectors == want && make(&fresh) == LF_OK && !fresh);
    back();
    unsigned old = 0, none = 0;
    for (cut_at = 0; cut_at < all; cut_at = next_cut(cut_at, made, all))
        for (mode = 0; mode < 3; mode++) {
            long keep = cut_at;
            CHECK(start() == LF_OK && index_in_it() >= 0);
            writes = 0;
            if (!setjmp(cut)) { make(&fresh); CHECK(!"cut"); }
            cut_at = -1;
            e = start();
            CHECK(e == LF_NONE || e == LF_OK);
            if (e == LF_OK) {
                CHECK((l.sectors == LF_MIN && index_in_it() >= 0) || (l.sectors == want && index_in_it() < 0));
                old++;
            } else none++;
            quick = mode != cut_no++ / 3 % 3;
            CHECK(make(&fresh) == LF_OK && l.sectors == want && (quick || index_in_it() < 0) && start() == LF_OK && l.sectors == want);
            quick = 0;
            back();
            cut_at = keep;
        }
    cut_at = -1;
    CHECK(old && none);
    printf("grown with %ld writes; after a cut the old file %u times, none %u times\n", all, old, none);

    CHECK(start() == LF_OK && make(&fresh) == LF_OK);
    uint32_t mine = l.lba;
    want = 0;
    l.vsectors--;                                /* another card, as good as the same */
    CHECK(lf_open(&l, &dir, &ent) == LF_NONE && make(&fresh) == LF_OK && fresh && l.lba != mine && l.sectors == LF_MIN);
    CHECK(lf_open(&l, &dir, &ent) == LF_OK && l.lba != mine);
    want = LF_MAX;                               /* more than there is: half, and half again; remembered */
    CHECK(make(&fresh) == LF_OK && l.sectors < LF_MAX && l.sectors >= LF_MIN && l.asked == LF_MAX);
    CHECK(lf_open(&l, &dir, &ent) == LF_OK && l.asked == LF_MAX);
    CHECK(start() == LF_OK && l.lba == mine);
}

/* ---- what a cut costs ---- */
static uint8_t *owned;
static uint32_t song_sum;
static const uint32_t *at_lba(uint32_t lba) { CHECK(lba < total); return (const uint32_t *)(const void *)(img + (size_t)lba * 512u); }
static int in_use(uint32_t c)
{
    int u = 0;
    if (v.type == FS_EXFAT) {
        uint32_t i = c - 2u, s = i / 4096u, k = 0;
        for (; k < w.nmap && s >= w.map[k].sectors; k++) s -= w.map[k].sectors;
        CHECK(k < w.nmap);
        return (int)(at_lba(w.map[k].lba + s)[i / 32u % 128u] >> (i & 31u) & 1u);
    }
    for (uint32_t k = 0; k < w.nfats; k++)       /* either copy tells */
        u |= (at_lba(v.fat_lba + k * v.fat_sectors + c / 128u)[c % 128u] & 0x0FFFFFFFu) != 0;
    return u;
}
static void own(uint32_t c) { CHECK(c >= 2u && c < v.clusters + 2u && !owned[c] && in_use(c)); owned[c] = 1; }
static void own_dir(const struct fs_entry *e)
{
    uint32_t c = e ? e->cluster : v.root;
    if (e && e->contiguous) { for (uint32_t k = 0; k < (e->size + v.spc * 512u - 1u) / (v.spc * 512u); k++) own(c + k); return; }
    while (c != 0xFFFFFFFFu) { own(c); CHECK(!fs_next_cluster(&v, c, &c)); }
}
/* every file's clusters are used, by it alone; the user's file is as it was; the library's files are as promised. How many
   used clusters nobody names */
static uint32_t lost(void)
{
    static struct fs_dir d;
    static struct fs_entry e, sub;
    static struct fs_extent x[200];
    int have_sub = 0, real = 0, songs = 0;
    CHECK(fs_mount(&v, d_read, 0, 0, total) == FS_OK && fsw_open(&w, &v, d_write, 0, 0) == 0);
    memset(owned, 0, v.clusters + 2u);
    own_dir(0);
    for (int in = 0; in < 1 + have_sub; in++) {
        CHECK(!fs_opendir(&v, &d, in ? &sub : 0));
        int r;
        while ((r = fs_readdir(&d, &e)) > 0) {
            if (e.attr & FS_ATTR_DIR) {
                if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue;
                CHECK(!in && !have_sub);
                sub = e; have_sub = 1; own_dir(&e);
                continue;
            }
            uint32_t n, all, h = 2166136261u, b[128];
            CHECK(!fs_extents(&v, &e, x, 200, &n, &all) && n);
            for (uint32_t k = 0, left = (uint32_t)((e.size + 511u) / 512u); k < n; k++)
                for (uint32_t s = 0; s < x[k].sectors; s++) {
                    if (s % v.spc == 0) own((x[k].lba + s - v.data_lba) / v.spc + 2u);
                    if (in || !left) continue;
                    left--;
                    CHECK(!d_read(0, x[k].lba + s, 1, b));
                    for (int i = 0; i < 128; i++) h = (h ^ b[i]) * 16777619u;
                }
            if (v.type == FS_FAT32) {            /* nor does a chain lead to a free cluster behind the size: it could be anybody's soon */
                uint32_t c = (x[n - 1u].lba - v.data_lba + x[n - 1u].sectors - 1u) / v.spc + 2u;
                for (uint32_t k = 0; k < w.nfats; k++) {
                    uint32_t to = at_lba(v.fat_lba + k * v.fat_sectors + c / 128u)[c % 128u] & 0x0FFFFFFFu;
                    CHECK(to >= 0x0FFFFFF8u || (k && !to) || in_use(to));
                }
            }
            if (!in) { songs++; if (!song_sum) song_sum = h; CHECK(h == song_sum); continue; }
            if (!strcmp(e.name, "NEW.TMP")) continue;
            real++;                              /* complete, whenever it has this name */
            CHECK(n == 1 && (e.size == LF_MIN * 512u || e.size == 3u * LF_MIN * 512u || e.size == 3u * LF_MIN / 2u * 512u));
        }
        CHECK(!r);
    }
    CHECK(real <= 1 && songs == 1);
    uint32_t loose = 0;
    for (uint32_t c = 2; c < v.clusters + 2u; c++) loose += !owned[c] && in_use(c);
    return loose;
}
static uint32_t rnd(void) { static uint32_t s = 7; s = s * 1664525u + 1013904223u; return s >> 8; }
static void costs(void)
{
    int fresh;
    CHECK(fs_mount(&v, d_read, 0, 0, total) == FS_OK);
    owned = malloc(v.clusters + 2u);
    CHECK(owned);
    const uint32_t base = lost(), most = v.type == FS_FAT32 ? 128u : v.spc < 2048u ? 2048u / v.spc : 1u;    /* (the bitmap and the like) */
    uint32_t worst = 0;
    long all[2];
    for (int grown = 0; grown < 2; grown++) {
        want = 0;
        start();
        if (grown) { CHECK(bare(&fresh) == LF_OK); want = 3u * LF_MIN; }
        nundo = 0;
        writes = 0;
        CHECK(bare(&fresh) == LF_OK && fresh && lost() == base);
        all[grown] = writes;
        back();
        for (cut_at = 0; cut_at < all[grown]; cut_at++)       /* after every single write, and before it */
            for (mode = 0; mode < 2; mode++) {
                long keep = cut_at;
                start();
                writes = 0;
                if (!setjmp(cut)) { bare(&fresh); CHECK(!"cut"); }
                cut_at = -1;
                uint32_t n = lost() - base;
                if (n > worst) worst = n;
                CHECK(n <= most);
                start();
                CHECK(bare(&fresh) == LF_OK && l.sectors == (want ? want : LF_MIN));
                uint32_t then = lost() - base;   /* no more; fewer, where only one FAT still had them */
                CHECK(then <= n);
                back();
                cut_at = keep;
            }
        cut_at = -1;
    }
    /* cuts in a row, on what the ones before left. (Those pieces lie about: the larger file may find room for half its
       size only, and in the end there is none in one piece) */
    uint32_t n = 0, cuts = 0;
    mode = 1;
    for (int i = 0; i < 300; i++) {
        want = i % 3 ? 3u * LF_MIN : 0;
        if (i % 7 == 0) {                        /* its file is gone: made from the start */
            start();
            CHECK(fsw_open(&w, &v, d_write, 0, 0) == 0);
            static struct fs_entry sub;
            CHECK(!fs_opendir(&v, &dir, 0));
            while (fs_readdir(&dir, &sub) > 0 && strcmp(sub.name, FS_HOME)) { }
            char name[13];
            snprintf(name, sizeof name, "%08X.IDX", (unsigned)(l.serial ^ l.vsectors * 0x9E3779B1u));
            if (!strcmp(sub.name, FS_HOME)) (void)fsw_delete_steps(&w, &sub, name);
        }
        start();
        writes = 0;
        cut_at = rnd() % all[want != 0];
        volatile int full = 0;
        if (!setjmp(cut)) { int q = bare(&fresh); CHECK(q == LF_OK || q == FSW_EPIECES); full = q != LF_OK; }
        else cuts++;
        cut_at = -1;
        uint32_t now = lost() - base;
        CHECK(now <= n + most);
        n = now;
        nundo = 0;
        if (full) break;
    }
    CHECK(cuts >= 40);
    printf("clusters of %u B: made with %ld writes, grown with %ld; a cut costs %u clusters at most (allowed %u); %u cuts in a row: %u\n",
           v.spc * 512u, all[0], all[1], worst, most, cuts, n);
}

int main(int argc, char **argv)
{
    CHECK(argc >= 3);
    FILE *f = fopen(argv[1], "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    total = (uint32_t)(ftell(f) / 512);
    rewind(f);
    img = malloc((size_t)total * 512u);
    CHECK(img && fread(img, 512, total, f) == total);
    fclose(f);
    int fresh, e;
    CHECK(lf_size(0) == LF_MIN && lf_size(11000) == LF_MIN + 2048u && lf_size(4000000000u) == LF_MAX && LF_COPY(LF_MIN) == 6448u);
    for (uint32_t n = 1; n < 480000u; n += 1 + n / 50u)
        CHECK(lf_size(n) % 2048u == 0 && LF_SONGS(lf_size(n)) >= n && 2u * LF_COPY(lf_size(n)) + 3072u < lf_size(n));
    if (!strcmp(argv[2], "grow")) { grow(); puts("ok"); return 0; }
    if (!strcmp(argv[2], "costs")) { costs(); puts("ok"); return 0; }
    e = start();
    if (!strcmp(argv[2], "refused")) {
        printf("open %d", e);
        printf(" make %d writes %ld\n", make(&fresh), writes);
        CHECK(!l.f.sectors && l.io.wr(l.io.ctx, 0, 1, sec));
        return 0;
    }
    if (!strcmp(argv[2], "check")) {             /* marked as not cleanly removed */
        static struct fsw_check k;
        uint32_t *b = (uint32_t *)(((uintptr_t)win + 7u) & ~(uintptr_t)7u);
        e = lf_check(&l, &(const struct fsw_checker)FSW_CHECKER, &k, &dir, &ent, b, 8, 0);
        printf("check %d writes %ld", e, writes);
        printf(" make %d\n", make(&fresh));
        return 0;
    }
    CHECK(e == LF_NONE && l.io.rd(l.io.ctx, 0, 1, sec) && l.io.wr(l.io.ctx, 0, 1, sec));
    writes = 0;
    CHECK(make(&fresh) == LF_OK && fresh && index_in_it() < 0);
    long all = writes, made = made_at, refused = 0;
    uint32_t where = l.lba;
    put_index();
    CHECK(index_in_it() >= 0 && make(&fresh) == LF_OK && !fresh && index_in_it() >= 0);
    CHECK(start() == LF_OK && l.lba == where && index_in_it() >= 0 && l.io.wr(l.io.ctx, 0, 1, sec));    /* reading only */
    CHECK(l.io.rd(l.io.ctx, l.sectors, 1, sec) && l.io.rd(l.io.ctx, l.sectors - 1u, 2, sec));
    no_writes = 1;
    CHECK(start() == LF_OK && make(&fresh) == LF_OK && !fresh);     /* making it ready again writes nothing */
    no_writes = 0;
    v.gen += 2;                                  /* another card */
    CHECK(l.io.rd(l.io.ctx, 0, 1, sec) && l.io.wr(l.io.ctx, 0, 1, sec));
    /* what is in the file now stays in the free space when the folders are put back: an old index, and the mark */
    static uint8_t old[LF_MIN * 512u];
    memcpy(old, img + (size_t)where * 512u, sizeof old);
    back();
    for (uint32_t i = 0; i < sizeof old / 4u; i += 128u) {       /* and between them, pieces of deleted files */
        uint32_t *p = (uint32_t *)(void *)(old + i * 4u);
        int nought = 1;
        for (int k = 0; k < 128; k++) nought &= !p[k];
        if (nought) for (int k = 0; k < 128; k++) p[k] = STALE;
    }
    memcpy(img + (size_t)where * 512u, old, sizeof old);
    CHECK(start() == LF_NONE && stale(where, LF_MIN) > 16000);
    CHECK(make(&fresh) == LF_OK && fresh && l.lba == where && index_in_it() < 0 && !stale(where, LF_MIN));
    back();
    for (cut_at = 0; cut_at < all; cut_at = next_cut(cut_at, made, all))
        for (mode = 0; mode < 4; mode++) {
            CHECK(start() == LF_NONE);
            writes = 0;
            if (!setjmp(cut)) { make(&fresh); CHECK(!"cut"); }
            long keep = cut_at;
            cut_at = -1;
            e = start();
            CHECK(e == LF_NONE || e == LF_OK || (mode == 3 && e == FS_EIO));
            int had = e == LF_OK;
            quick = mode != cut_no++ / 4 % 4;     /* (each kind of cut has its turn) */
            CHECK(!had || !stale(l.lba, l.sectors));     /* a file that counts has nothing of it */
            e = make(&fresh);
            if (mode == 3 && e == FS_EIO && bad_lba >= 0 && (bad_lba < (long)where || bad_lba >= (long)(where + LF_MIN))) {
                CHECK(!l.f.sectors);             /* the card's folders or free space can't be read: nothing to be done */
                refused++;
                quick = 0;
                cut_at = keep;
                back();
                continue;
            }
            CHECK(e == LF_OK && fresh == !had && (quick || (index_in_it() < 0 && !stale(l.lba, l.sectors))));
            quick = 0;
            e = start();
            CHECK(e == LF_OK);
            cut_at = keep;
            back();
        }
    cut_at = -1;
    /* stopped in between (music, the RAM wanted back): it goes on where it was, not over a new mount, nor in another file */
    CHECK(start() == LF_NONE && bare(&fresh) == LF_OK && l.bare && fresh);
    for (int i = 0; i < 100; i++) CHECK(lf_clear(&l, &l.io, WIN, 8) == 1);
    CHECK(bare(&fresh) == LF_OK && l.bare && fresh && l.clean == 800u);
    writes = 0;
    while ((e = lf_clear(&l, &l.io, WIN, 8)) > 0) { }           /* (to the end by the player's steps) */
    CHECK(e == LF_OK && !l.bare && writes == (long)LF_MIN - 800 && !stale(l.lba, l.sectors));
    CHECK(make(&fresh) == LF_OK && !fresh);
    back();
    CHECK(start() == LF_NONE && bare(&fresh) == LF_OK && lf_clear(&l, &l.io, WIN, 8) == 1);
    CHECK(start() == LF_NONE && bare(&fresh) == LF_OK && l.bare && !l.clean);
    /* the same without a restart: mounted anew in between, a computer may have written there; another card's file */
    CHECK(make(&fresh) == LF_OK);
    uint32_t *mk = (uint32_t *)(void *)(img + (size_t)(l.lba + LF_MIN - 1u) * 512u), was = mk[6], home = l.lba;
    mk[6] ^= 1u;
    CHECK(lf_open(&l, &dir, &ent) == LF_NONE && bare(&fresh) == LF_OK && l.bare && !l.clean);
    CHECK(lf_clear(&l, &l.io, WIN, 8) == 1 && l.clean == 8u);
    v.gen += 2;                                  /* (as after a card swap) */
    CHECK(lf_open(&l, &dir, &ent) == LF_NONE && bare(&fresh) == LF_OK && l.lba == home && l.bare && !l.clean);
    CHECK(lf_clear(&l, &l.io, WIN, 8) == 1 && l.clean == 8u);
    l.vsectors--;
    CHECK(bare(&fresh) == LF_OK && l.lba != home && !l.clean && lf_clear(&l, &l.io, WIN, 8) == 1 && l.clean == 8u);
    l.vsectors++;
    CHECK(lf_open(&l, &dir, &ent) == LF_NONE && bare(&fresh) == LF_OK && l.lba == home && l.bare && !l.clean);
    mk[6] = was;
    CHECK(start() == LF_OK && l.lba == home);
    back();
    CHECK(start() == LF_NONE);
    /* a file of an earlier build, with its mark: it doesn't count, and is cleared */
    CHECK(make(&fresh) == LF_OK);
    uint32_t *m = (uint32_t *)(void *)(img + (size_t)(l.lba + LF_MIN - 1u) * 512u), *q = (uint32_t *)(void *)(img + (size_t)(l.lba + 9000u) * 512u);
    m[6] ^= m[0] ^ 0x494C584Du;
    m[0] = 0x494C584Du;
    q[5] = STALE;
    CHECK(start() == LF_NONE && make(&fresh) == LF_OK && fresh && l.lba == where && !stale(l.lba, l.sectors) && start() == LF_OK);
    back();
    CHECK(start() == LF_NONE);
    reads = 0;
    CHECK(make(&fresh) == LF_OK);
    long nr = reads;
    back();
    quick = 1;
    for (long k = 0; k < nr; k += nr > 1000 ? 1 + nr / 300 : 1) {              /* each read failing: said so, and right the next time */
        CHECK(start() == LF_NONE);
        reads = 0;
        rfail = k;
        e = make(&fresh);
        rfail = -1;
        CHECK(e == LF_OK || (e && !l.f.sectors && l.io.wr(l.io.ctx, 0, 1, sec)));
        start();
        CHECK(make(&fresh) == LF_OK && start() == LF_OK);
        back();
    }
    quick = 0;
    CHECK(start() == LF_NONE && make(&fresh) == LF_OK);
    printf("made with %ld writes, %ld reads; %ld cuts left the card's folders unreadable\n", all, nr, refused);
    if (argc > 3) {
        f = fopen(argv[3], "wb");
        CHECK(f && fwrite(img, 512, total, f) == total && !fclose(f));
    }
    puts("ok");
    return 0;
}
