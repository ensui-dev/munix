/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/library/libwalk.c on the host, driven by tools/tests/test_libwalk_host.py: test_libwalk IMAGE
 * builds the index of a volume and prints its songs, one a line; then again with the walk stopped at every turn, with
 * each read of the volume failing, and with the volume gone from each read on. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/libread.h"
#include "munix/libwalk.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static uint8_t *img;
static long img_n;
static uint32_t reads, sectors, fail_at, gone_at, swap_at;
static struct fs_vol vol;
static int rd_img(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    CHECK(n && ((long)lba + n) * 512 <= img_n);
    reads++;
    sectors += n;
    if (reads == swap_at) vol.gen += 2;
    if (reads == fail_at || (gone_at && reads >= gone_at)) { memset(b, 0xEE, 512); return -1; }
    memcpy(b, img + lba * 512L, n * 512u);
    return 0;
}
static uint32_t turns, stop_at;
static int turn(void) { return ++turns >= stop_at && stop_at; }

/* the index, in RAM */
enum { COPY = 1200, SCR = 1200 };
static uint8_t disk[(2 * COPY + SCR + 8) * 512];
static int rd(void *c, uint32_t s, uint32_t n, void *d) { (void)c; CHECK((s + n) * 512u <= sizeof disk); memcpy(d, disk + s * 512u, n * 512u); return 0; }
static int wr(void *c, uint32_t s, uint32_t n, const void *d) { (void)c; CHECK((s + n) * 512u <= sizeof disk); memcpy(disk + s * 512u, d, n * 512u); return 0; }
static const struct ix_io io = { rd, wr, 0 };
static struct ix x;
static struct lb b;
static struct lw w;
static int cant(unsigned format, uint32_t rate, unsigned ch) { return format > 6u ? LIB_N_FORMAT : (rate && rate != 44100u) || ch > 2u ? LIB_N_SOUND : 0; }
static uint32_t buf[11 * 128], tbuf[16 * 128 + 1], qbuf[LQ_BUFS * 128], sb[128];

static uint32_t nbuf = 16;
static struct lb_walk walk;
static void begin(void)
{
    memset(disk, 0xFF, sizeof disk);
    ix_open(&x, &io, COPY, sb);
    fail_at = gone_at = swap_at = stop_at = 0;
    CHECK(fs_mount(&vol, rd_img, 0, 0, (uint32_t)(img_n / 512)) == FS_OK);
}
static int run(int (*f)(struct lb *))
{
    memset(&b, 0, sizeof b);
    memset(&w, 0xA5, sizeof w);
    w.v = &vol;
    w.buf = tbuf;
    w.nbuf = nbuf;
    w.turn = turn;
    tbuf[nbuf * 128] = 0xC0FFEE22u;
    lw_init(&w, &walk);
    b.x = &x; b.walk = &walk; b.scratch = 2 * COPY; b.scratch_n = SCR; b.buf = buf; b.nbuf = 11;
    reads = sectors = turns = 0;
    int r = f(&b);
    CHECK(tbuf[nbuf * 128] == 0xC0FFEE22u);
    return r;
}
static int all(struct lb *p) { return lb_build(p, 0); }

static struct lib_reader q;
static const char *name(unsigned kind, uint32_t num)
{
    static struct lib_row two[2];                /* (one printf shows an album and a genre) */
    struct lib_row *r = &two[kind == LIB_L_GENRES];
    struct lib_list l = { (uint8_t)kind, 0, 0, 0, 0 };
    uint32_t n = 1, len;
    CHECK(lq_rows(&q, &l, num, &n, r, &len) == LQ_OK);
    return n && num < len && *r->text ? r->text : "-";
}
static uint32_t show(int print)
{
    memset(&q, 0, sizeof q);
    q.x = &x;
    q.buf = qbuf;
    q.cant = cant;
    uint32_t n = lq_meta(&q)->songs, seen = 0;
    struct lib_list l = { LIB_L_SONGS, 0, 0, 0, 0 };
    for (uint32_t i = 0; i < n; i++, seen++) {
        struct lib_rec c;
        struct lib_song s;
        struct lib_row r;
        uint32_t num, one = 1, len;
        CHECK(lq_song(&q, &l, i, &num, &c) == LQ_OK && lq_rows(&q, &l, i, &one, &r, &len) == LQ_OK);
        lr_unpack(&c, &s);
        uint32_t rate;
        unsigned ch;
        lr_sound_of(c.time & LR_SOUND, &rate, &ch);
        CHECK(!(r.flags & LIB_F_CANT) == !r.why && r.why == cant(s.format, rate, ch));
        q.cant = 0;                              /* a firmware that plays it all, over the same index */
        CHECK(lq_rows(&q, &l, i, &one, &r, &len) == LQ_OK && !(r.flags & LIB_F_CANT) && !r.why);
        q.cant = cant;
        if (print) printf("S %08x%08x|%s|%s|%s|%s|%u|%u|%u|%u|%u|%u|%u|%u|%u\n", r.id[1], r.id[0], r.text, r.text2, name(LIB_L_ALBUMS, c.album),
                          name(LIB_L_GENRES, c.genre), r.track, r.disc, r.year, r.len_s, s.format, c.size, c.time & ~LR_SOUND, (unsigned)rate, ch);
    }
    return seen;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    img_n = ftell(f);
    rewind(f);
    img = malloc((size_t)img_n);
    CHECK(img && fread(img, 1, (size_t)img_n, f) == (size_t)img_n);
    fclose(f);

    begin();
    CHECK(run(all) == LB_OK);
    uint32_t r0 = reads, t0 = turns, n = show(1), bad = lq_meta(&q)->bad_folders;
    printf("R %u %u %u %u\n", r0, sectors, bad, lq_meta(&q)->folders);
    CHECK(run(lb_same) == LB_SAME);
    printf("A %u\n", reads);
    for (nbuf = 1; nbuf < 16; nbuf += 6) {       /* the buffer's size changes nothing */
        static uint8_t want[sizeof disk];
        memcpy(want, disk, COPY * 2 * 512);
        begin();
        CHECK(run(all) == LB_OK && !memcmp(want, disk, COPY * 2 * 512));
    }
    nbuf = 16;
    for (uint32_t k = 1; k <= t0; k++) {         /* stopped: no index, and it says so */
        begin();
        stop_at = k;
        CHECK(run(all) == LB_ESTOP && x.cur < 0 && turns <= k + 3u);
    }
    begin();
    stop_at = t0 + 1;
    CHECK(run(all) == LB_OK);
    uint32_t less = 0, ends = 0, tagless = 0;
    for (uint32_t k = 1; k <= r0; k++) {         /* one read fails: that folder or that song's tags, or not at all */
        begin();
        fail_at = k;
        int e = run(all);
        CHECK(e == LB_OK || e == LB_ESTOP || e == LB_EMOVED);
        if (e != LB_OK) { ends++; continue; }
        uint32_t m = show(0);
        CHECK(m <= n && (m == n || lq_meta(&q)->bad_folders > bad));
        if (m < n) less++; else tagless++;
    }
    printf("F %u %u %u\n", ends, less, tagless);
    for (uint32_t k = 1; k <= r0; k++) {         /* the card pulled out: never an index of what was read before */
        begin();
        gone_at = k;
        CHECK(run(all) == LB_ESTOP && x.cur < 0);
        begin();                                 /* another one in its place */
        swap_at = k;
        CHECK(run(all) == LB_ESTOP && x.cur < 0);
    }
    puts("ok");
    return 0;
}
