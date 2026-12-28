/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Playlists in the library's index (services/library/playlists): what their entries find, their order, too many of them, too
   little room, each access failing, and the lists read back as an app gets them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/libid.h"
#include "munix/pager.h"
#include "munix/playlists.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
enum { MAXF = 1200, MAXD = 260, COPY = 1024, SCR = 1024 };

/* ---- the volume: folder 0 is the top; a file with `text` is a playlist */
static struct { int dir; char name[100]; const char *text; uint32_t size; } f[MAXF];
static struct { int up; char name[40]; } d[MAXD];
static int nf, nd, in, at_f, at_d, reading;
static uint32_t calls, stop_at, bad_read;
static int w_open(void *c, const struct li_folder *o)
{
    (void)c;
    if (++calls == stop_at) return LB_WALK_STOP;
    in = (int)o->cluster;
    at_f = 0;
    at_d = 1;
    return 0;
}
static int w_next(void *c, struct lb_ent *e)
{
    (void)c;
    if (++calls == stop_at) return LB_WALK_STOP;
    for (; at_f < nf; at_f++) if (f[at_f].dir == in) {
        *e = (struct lb_ent){ .name = f[at_f].name, .size = f[at_f].size, .time = 64, .cluster = (uint32_t)at_f + 5u, .format = 3, .list = f[at_f].text != 0 };
        at_f++;
        return 1;
    }
    for (; at_d < nd; at_d++) if (d[at_d].up == in) {
        *e = (struct lb_ent){ .name = d[at_d].name, .cluster = (uint32_t)at_d, .dir = 1 };
        at_d++;
        return 1;
    }
    return 0;
}
static int w_tags(void *c, const struct lb_ent *e, struct lb_tags *t) { (void)c; (void)t; CHECK(!e->list); return 0; }
static const struct lb_walk walk = { w_open, w_next, w_tags, (void *)&walk };
static int l_file(void *c, const struct lb_ent *e)
{
    CHECK(c == (void *)&walk && e->list);
    reading = (int)e->cluster - 5;
    CHECK(e->name == f[reading].name);
    return !strcmp(e->name, "broken.m3u") ? -1 : 0;
}
static int l_read(void *c, uint32_t off, void *to, uint32_t n)
{
    CHECK(c == (void *)&walk && n && off + n <= f[reading].size);
    if (bad_read && off >= bad_read) return -1;
    memcpy(to, f[reading].text + off, n);
    return 0;
}
static int lists(struct lb *b) { return playlists_build(b, l_file, l_read); }

static int dir(int up, const char *name) { d[nd].up = up; strcpy(d[nd].name, name); return nd++; }
static int file(int in_, const char *name, const char *text)
{
    CHECK(nf < MAXF);
    f[nf].dir = in_;
    strcpy(f[nf].name, name);
    f[nf].text = text;
    f[nf].size = text ? (uint32_t)strlen(text) : 1000u + (uint32_t)nf;
    return nf++;
}

/* ---- the index */
static uint8_t disk[(2 * COPY + SCR) * 512];
static uint32_t copy = COPY, ops, fail_at, buf[10 * 128 + 1], rbuf[LQ_BUFS * 128];
static struct ix x;
static struct lb b;
static int rd(void *c, uint32_t s, uint32_t n, void *to)
{
    (void)c;
    CHECK(n && n <= 8u && s + n <= 2u * COPY + SCR);
    if (++ops == fail_at) return -1;
    memcpy(to, disk + s * 512u, n * 512u);
    return 0;
}
static int wr(void *c, uint32_t s, uint32_t n, const void *p)
{
    (void)c;
    CHECK(n && n <= 8u && s + n <= 2u * COPY + SCR);
    CHECK(s >= 2u * COPY || x.cur < 0 || s / copy != (uint32_t)x.cur);
    if (++ops == fail_at) return -1;
    memcpy(disk + s * 512u, p, n * 512u);
    return 0;
}
static const struct ix_io io = { rd, wr, 0 };
static void fresh(void) { memset(disk, 0xA5, sizeof disk); CHECK(ix_open(&x, &io, copy, buf) == IX_OK && x.cur < 0); }
static int build(int with)
{
    memset(&b, 0, sizeof b);
    b.x = &x; b.walk = &walk; b.scratch = 2u * COPY; b.scratch_n = SCR; b.buf = buf; b.nbuf = 9; b.serial = 7; b.sectors = 9;
    b.lists = with ? lists : 0;
    buf[9 * 128] = 0xC0FFEE00u;
    ops = calls = 0;
    int e = lb_build(&b, 0);
    CHECK(buf[9 * 128] == 0xC0FFEE00u);
    return e;
}
static struct lib_reader q;
static struct lib_row r[12];
static uint32_t len;
static void reader(int with) { q = (struct lib_reader){ .x = &x, .buf = rbuf, .lists = with ? &playlists : 0 }; }
static int rows(unsigned list, uint32_t a, uint32_t first)
{
    struct lib_list l = { .list = (uint8_t)list, .a = a };
    uint32_t n = 12;
    int e = lq_rows(&q, &l, first, &n, r, &len);
    return e ? e : (int)n;
}
/* playlist `name` holds just these files (numbers of f[], ended by -1), and so many entries are missing */
static void holds(const char *name, uint32_t missing, const int *want)
{
    CHECK(rows(LIB_L_PLAYLISTS, 0, 0) > 0);
    uint32_t i = 0, k = 0;
    while (i < len && strcmp(r[i % 12u].text, name)) if (++i % 12u == 0) CHECK(rows(LIB_L_PLAYLISTS, 0, i) >= 0);
    if (i == len) printf("%s\n", name);
    CHECK(i < len && r[i % 12u].num == i && r[i % 12u].kind == LIB_R_PLAYLIST);
    uint32_t n = r[i % 12u].songs;
    struct li_list l;
    CHECK(!lq_get(&q, LI_LISTS, i, &l, sizeof l));
    if (l.missing != missing) printf("%s: %u missing\n", name, l.missing);
    CHECK(l.missing == missing);
    for (; want[k] >= 0; k++) {
        CHECK(rows(LIB_L_PLAYLIST_SONGS, i, k) > 0 && len == n && r[0].kind == LIB_R_SONG);
        struct lib_rec c;
        CHECK(!lq_rec(&q, r[0].num, &c));
        if (c.size != f[want[k]].size) printf("%s: entry %u is not %s\n", name, k, f[want[k]].name);
        CHECK(c.size == f[want[k]].size);
    }
    CHECK(k == n && !rows(LIB_L_PLAYLIST_SONGS, i, k));
}
#define HOLDS(name, missing, ...) holds(name, missing, (const int[]){ __VA_ARGS__, -1 })

static void entries_and_order(void)
{
    nf = nd = 0;
    dir(0, "");
    int music = dir(0, "Music"), pl = dir(0, "Playlists"), one = dir(music, "One"), two = dir(music, "Two"), one2 = dir(pl, "One"), deep = dir(one, "Deep");
    int a = file(one, "a.mp3", 0), a2 = file(two, "a.mp3", 0), c = file(one, "c d.mp3", 0), p = file(one, "100%25.mp3", 0), p2 = file(one, "100%.mp3", 0);
    int e = file(two, "\xC3\xA9.mp3", 0), top = file(0, "top.mp3", 0), z = file(one2, "z.mp3", 0), z2 = file(one, "z.mp3", 0), g = file(deep, "g.mp3", 0);
    file(pl, "ways.m3u8", "\xEF\xBB\xBF#EXTM3U\r\n../Music/One/a.mp3\r\n..\\Music\\Two\\a.mp3\r\n/Music/One/A.MP3\r\nE:\\Music\\One\\a.mp3\r\n/top.mp3\r\nOne/z.mp3\r\n");
    file(pl, "else.m3u", "C:\\Users\\Me\\Songs\\Two\\a.mp3\n/home/me/One/c d.mp3\nC:\\Songs\\One\\z.mp3\nC:\\Songs\\Three\\a.mp3\na.mp3\nhttp://example.org/a.mp3\nways.m3u8\n\n");
    file(pl, "per.cent.m3u", "../Music/One/c%20d.mp3\n../Music/One/100%25.mp3\nfile:///Music/One/100%25.mp3\n");
    file(two, "Win.m3u", "\xE9.mp3\n../One/Deep/g.mp3\na.mp3\na.mp3\n");
    file(deep, "way down.m3u", "../../../top.mp3\n../a.mp3\ng.mp3");
    file(pl, "back.m3u", "../Music/One/Deep/../a.mp3\nNone/None/../g.mp3\n../Music/Two/../One/a.mp3\n");
    file(0, "empty.m3u", "#EXTM3U\n");
    file(0, "broken.m3u", "top.mp3\n");
    file(0, "Same name, same letters 2.m3u", "top.mp3\n");
    file(0, "Same name, same letters 1.m3u", "top.mp3\n");
    file(0, "\xC3\x89" "cole.m3u", "top.mp3\n");
    file(0, "0123456789012345678901234567890123456789012345678901234567890123.x.m3u", "top.mp3\n");
    static char lng[1300];
    memset(lng, 'x', 1200);
    strcpy(lng + 1200, ".mp3\ntop.mp3\n");
    file(0, "long.m3u", lng);
    fresh();
    CHECK(build(1) == LB_OK);
    reader(1);
    HOLDS("ways", 0, a, a2, a, a, top, z);
    HOLDS("else", 5, a2, c);                     /* z.mp3 lies in two folders of that name: not guessed */
    HOLDS("back", 1, a, a);
    HOLDS("per.cent", 0, c, p, p2);
    HOLDS("Win", 0, e, g, a2, a2);
    HOLDS("way down", 0, top, a, g);
    HOLDS("long", 1, top);
    holds("empty", 0, (const int[]){ -1 });
    (void)z2;
    const struct li_meta *m = lq_meta(&q);
    CHECK(m->lists == 12 && m->left_lists == 1 && m->songs == 10);
    /* by name */
    static const char *const names[] = { "012345678901234567890123456789012345678901234567890123456789\xE2\x80\xA6", "back", "\xC3\x89" "cole", "else", "empty", "long",
                                         "per.cent", "Same name, same letters 1", "Same name, same letters 2", "way down", "ways", "Win" };
    CHECK(rows(LIB_L_PLAYLISTS, 0, 0) == 12 && len == 12);
    for (int i = 0; i < 12; i++) { if (strcmp(r[i].text, names[i])) printf("%d: %s\n", i, r[i].text); CHECK(!strcmp(r[i].text, names[i])); }
    /* found again */
    struct lib_row all[12];
    memcpy(all, r, sizeof all);
    struct lib_list l = { .list = LIB_L_PLAYLISTS }, s = { .list = LIB_L_PLAYLIST_SONGS, .a = 10 };
    uint32_t row, id[2], none[2] = { 1, 2 }, let[LIB_LETTERS_N];
    for (uint32_t i = 0; i < 12; i++) {
        CHECK(!lq_find(&q, &l, all[i].id, LIB_NOROW, &row) && row == i && !lq_find(&q, &l, all[i].id, i, &row) && row == i);
        CHECK(!lq_id(&q, LIB_L_PLAYLISTS, i, id) && id[0] == all[i].id[0] && id[1] == all[i].id[1]);
    }
    uint64_t want = lib_song_id(lib_folder_id(LIB_ROOT_ID, pg_name_hash("Playlists")), pg_name_hash("ways.m3u8"));
    CHECK(all[10].id[0] == (uint32_t)want && all[10].id[1] == (uint32_t)(want >> 32));
    CHECK(!lq_find(&q, &l, none, 3, &row) && row == LIB_NOROW && lq_id(&q, LIB_L_PLAYLISTS, 12, id) == LQ_EINVAL && lq_letters(&q, &l, let) == 0);
    CHECK(rows(LIB_L_PLAYLIST_SONGS, 10, 1) == 5);
    memcpy(id, r[0].id, 8);                      /* a2: row 1 */
    CHECK(!lq_find(&q, &s, id, LIB_NOROW, &row) && row == 1u && !lq_find(&q, &s, id, 1, &row) && row == 1u);
    struct lib_rec c2;
    CHECK(!lq_song(&q, &s, 4, &row, &c2) && c2.size == f[top].size && lq_song(&q, &s, 6, &row, &c2) == LQ_EINVAL && lq_song(&q, &l, 0, &row, &c2) == LQ_EINVAL);
    CHECK(rows(LIB_L_PLAYLIST_SONGS, 12, 0) == LQ_EINVAL);
    /* without the part: no such lists, and all else as before */
    reader(0);
    CHECK(rows(LIB_L_PLAYLISTS, 0, 0) == LQ_EINVAL && rows(LIB_L_PLAYLIST_SONGS, 0, 0) == LQ_EINVAL && lq_id(&q, LIB_L_PLAYLISTS, 0, id) == LQ_EINVAL);
    CHECK(rows(LIB_L_SONGS, 0, 0) == 10);
    /* nothing changed; then a playlist did */
    setvbuf(stdout, 0, _IONBF, 0);
    CHECK(lb_same(&b) == LB_SAME);
    f[nf - 1].size -= 4u;
    CHECK(lb_same(&b) == LB_OK && build(1) == LB_OK);
    reader(1);
    f[nf - 1].size += 4u;
    HOLDS("ways", 0, a, a2, a, a, top, z);
    /* read to a part only: what came before */
    bad_read = 64;
    CHECK(build(1) == LB_OK);
    bad_read = 0;
    reader(1);
    HOLDS("ways", 0, a, a2);
    /* a builder without playlists */
    CHECK(build(0) == LB_OK);
    reader(1);
    CHECK(rows(LIB_L_PLAYLISTS, 0, 0) == 0 && lq_meta(&q)->lists == 0);

    /* every access fails once, every step of the walk says stop: the copy before stays, and the next build is right */
    CHECK(build(1) == LB_OK);
    uint32_t steps = ops, walks = calls;
    for (uint32_t i = 1; i <= steps; i += i + 400u < steps ? 7u : 1u) {
        uint32_t seq = x.seq;
        fail_at = i;
        int e1 = build(1);
        fail_at = 0;
        if (e1 == LB_OK) continue;               /* (what was saved couldn't be read, or so) */
        CHECK(e1 == LB_EIO && x.seq == seq && x.cur >= 0);
    }
    for (uint32_t i = 1; i <= walks; i++) {
        stop_at = i;
        int e1 = build(1);
        stop_at = 0;
        CHECK(e1 == (calls >= i ? LB_ESTOP : LB_OK));       /* (what was saved is not walked again) */
    }
    CHECK(build(1) == LB_OK);
    reader(1);
    HOLDS("Win", 0, e, g, a2, a2);
    HOLDS("way down", 0, top, a, g);
}

static void many(void)
{
    static char names[300][20], *big;
    nf = nd = 0;
    dir(0, "");
    int s = file(0, "s.mp3", 0);
    for (int i = 0; i < 300; i++) { snprintf(names[i], sizeof names[i], "%03d.m3u", (i * 7) % 300); file(0, names[i], "s.mp3\ns.mp3\n"); }
    fresh();
    CHECK(build(1) == LB_OK);
    reader(1);
    CHECK(lq_meta(&q)->lists == LI_LISTS_MAX && lq_meta(&q)->left_lists == 300u - LI_LISTS_MAX);
    char last[8] = "";
    for (uint32_t i = 0; i < LI_LISTS_MAX; i++) {
        CHECK(rows(LIB_L_PLAYLISTS, 0, i) > 0 && strcmp(r[0].text, last) > 0 && r[0].songs == 2);
        strcpy(last, r[0].text);
    }
    /* more entries than there is room for: the first ones, the rest counted; the index is whole all the same */
    nf = 1;
    big = malloc(200000u * 6u + 1u);
    for (int i = 0; i < 200000; i++) memcpy(big + i * 6, "s.mp3\n", 7);
    file(0, "big.m3u", big);
    file(0, "next.m3u", "s.mp3\n");
    copy = 256;
    fresh();
    CHECK(build(1) == LB_OK);
    reader(1);
    CHECK(rows(LIB_L_PLAYLISTS, 0, 0) == 2 && r[0].songs > 10000u && r[0].songs < 256u * 128u && r[1].songs == 0);
    struct li_list l;
    CHECK(!lq_get(&q, LI_LISTS, 0, &l, sizeof l) && l.n + l.missing == 200000u);
    CHECK(rows(LIB_L_SONGS, 0, 0) == 1);
    for (copy = 40; copy < 140; copy++) {        /* hardly any room, or none, for playlists */
        fresh();
        int e = build(1);
        CHECK(e == LB_OK || e == LB_EROOM);
        if (e == LB_OK) { reader(1); CHECK(rows(LIB_L_SONGS, 0, 0) == 1 && rows(LIB_L_PLAYLISTS, 0, 0) >= 0); }
        if (e == LB_EROOM) CHECK(build(0) == LB_EROOM);       /* never the playlists' fault */
    }
    copy = COPY;
    free(big);
    (void)s;
}

/* the same names in every folder: the reads for an entry stay few */
static void alike(void)
{
    enum { ALBUMS = 200, EACH = 5 };
    static char album[ALBUMS][16], text[1500 * 40], pc[200 * 20];
    static int want[1501];
    char *p = text, *o = pc;
    nf = nd = 0;
    dir(0, "");
    CHECK(MAXD >= ALBUMS + 45);
    for (int i = 0; i < ALBUMS; i++) {
        snprintf(album[i], sizeof album[i], "A%03d", i);
        int in_ = dir(0, album[i]);
        for (int k = 0; k < EACH; k++) { char n[20]; snprintf(n, sizeof n, "%02d.mp3", k); file(in_, n, 0); }
    }
    for (int i = 0; i < 40; i++) { int up = dir(1 + i, "CD1"); file(up, "00.mp3", 0); }
    int first_cd = ALBUMS * EACH;
    file(nd - 1, "only.mp3", 0);
    for (int i = 0; i < 1000; i++) {             /* every song, in a mixed order */
        int n = i * 377 % 1000;
        p += sprintf(p, "%s/%02d.mp3\n", album[n / EACH], n % EACH);
        want[i] = n;
    }
    want[1000] = first_cd + 7;
    want[1001] = -1;
    sprintf(p, "A007/CD1/00.mp3\n/else/CD1/00.mp3\n/else/CD1/only.mp3\n");
    file(0, "all.m3u", text);
    fresh();
    CHECK(build(0) == LB_OK);
    uint32_t without = ops;
    CHECK(build(1) == LB_OK);
    uint32_t each = (ops - without) / 1002u;
    if (each > 16u) printf("%u accesses for an entry\n", each);
    CHECK(each <= 16u);
    reader(1);
    holds("all", 2, want);                       /* the last two: in 40 folders of that name, too many to look */
    for (int i = 0; i < 100; i++) o += sprintf(o, "Q:\\M\\%s\\03.mp3\n", album[i * 7 % ALBUMS]), want[i] = i * 7 % ALBUMS * EACH + 3;
    want[100] = -1;
    file(0, "pc.m3u", pc);
    CHECK(build(1) == LB_OK);
    reader(1);
    holds("pc", 0, want);
}

/* files that are in some folders and not in others: only what is there, whatever lies next to it in the index */
static void absent(void)
{
    enum { DIRS = 40, NAMES = 24 };
    static char text[DIRS * NAMES * 20 + 1];
    static int want[DIRS * NAMES + 1];
    char *p = text, n[70];
    int k = 0;
    nf = nd = 0;
    dir(0, "");
    for (int i = 0; i < DIRS; i++) {
        snprintf(n, sizeof n, "D%02d", i);
        int in_ = dir(0, n);
        for (int o = 0; o < NAMES; o++) {
            p += sprintf(p, "D%02d/n%02d.mp3\n", i, o);
            if ((i * 31 + o * 17) % 5 < 2) continue;
            snprintf(n, sizeof n, "n%02d.mp3", o);
            want[k++] = file(in_, n, 0);
        }
    }
    want[k] = -1;
    file(0, "some.m3u", text);
    int big = file(0, "too big.m3u", "D00/n00.mp3\n");
    f[big].size = (4u << 20) + 1u;
    char full[64];                               /* the longest name that is kept whole */
    memset(full, 'k', 63);
    full[63] = 0;
    snprintf(n, sizeof n, "%s.m3u", full);
    file(0, n, "nothing.mp3\n");
    fresh();
    CHECK(build(1) == LB_OK);
    reader(1);
    CHECK(lq_meta(&q)->lists == 2 && lq_meta(&q)->left_lists == 1);
    holds("some", (uint32_t)(DIRS * NAMES - k), want);
    holds(full, 1, (const int[]){ -1 });
}

/* many folders without a song, and one with: only that one is put in order */
static void hollow(void)
{
    static char n[MAXD][16];
    nf = nd = 0;
    dir(0, "");
    for (int i = 0; i < MAXD - 2; i++) { snprintf(n[i], sizeof n[i], "e%03d", i); dir(0, n[i]); }
    int last = dir(0, "zz"), a = file(last, "a.mp3", 0);
    file(0, "one.m3u", "C:\\zz\\a.mp3\ne007/a.mp3\n");
    fresh();
    CHECK(build(1) == LB_OK && b.s.n == 1u);
    reader(1);
    HOLDS("one", 1, a);
}

int main(void)
{
    entries_and_order();
    many();
    alike();
    absent();
    hollow();
    puts("ok");
    return 0;
}
