/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/library/libbuild.c, driven by tools/tests/test_libbuild_host.py: invented volumes (deep folders,
 * missing tags, collections by several artists, albums of one name, everything in one folder), each index read back and
 * held against the lists' rules written out here; updates against a build from nothing; too little room; the walk
 * stopping and each sector access failing at every place. Prints the accesses for 5,000 and 20,000 songs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/crc32.h"
#include "munix/libbuild.h"
#include "munix/libfile.h"
#include "munix/libid.h"
#include "munix/pager.h"

#ifndef MAXN
#define MAXN 20500
#define DISK 32768
#endif
enum { MAXD = 12000 };
#define CHECK(c) do { if (!(c)) { printf("line %d: %s (case %s)\n", __LINE__, #c, what); exit(1); } } while (0)
static const char *what = "";
static uint32_t rnd_s = 3;
static uint32_t rnd(uint32_t n) { rnd_s = rnd_s * 1103515245u + 12345u; return (rnd_s >> 8) % n; }

/* ---- the volume */
struct file { int dir; char name[100]; struct lb_tags t; uint32_t size, time, cluster; int gone; };
static struct file files[MAXN];
static struct { int parent; char name[40]; int bad, again; } dirs[MAXD];   /* again: 1 + a folder above it (or itself) that it seems to hold */
static int nfiles, ndirs;
static int cur_dir, at_dir, at_file, dir_files[MAXD + 1], *list;  /* files by folder */
static uint32_t calls, stop_at, tag_reads, opens, appears_at;     /* the last file is there from that opening on */
static int byd(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return files[x].dir != files[y].dir ? files[x].dir - files[y].dir : x - y;
}
static void volume(void)                         /* after a change */
{
    static int l[MAXN];
    list = l;
    for (int i = 0; i < nfiles; i++) l[i] = i;
    qsort(l, (size_t)nfiles, sizeof *l, byd);
    int k = 0;
    for (int d = 0; d <= ndirs; d++) { while (k < nfiles && files[l[k]].dir < d) k++; dir_files[d] = k; }
}
static struct lb b;
static int building;                             /* (not lb_same) */
static int fresh;                                /* every tag was read for this index (an update keeps the readings it has) */
static uint32_t given;                           /* songs handed out while they are counted: to_read isn't known */
static int w_open(void *c, const struct li_folder *f)
{
    (void)c;
    if (!f->cluster) given = 0;
    if (building && !b.to_read) CHECK(b.read == given);
    if (++calls == stop_at) return LB_WALK_STOP;
    if (appears_at && ++opens == appears_at) files[nfiles - 1].gone ^= 1;
    CHECK(f->cluster < (uint32_t)ndirs);
    cur_dir = (int)f->cluster;                   /* (a folder's cluster is its number here) */
    CHECK(f->name == (cur_dir ? pg_name_hash(dirs[cur_dir].name) : 0u));
    CHECK(li_sectors(f) == (uint32_t)cur_dir % 5u);
    at_dir = cur_dir + 1;
    at_file = dir_files[cur_dir];
    return dirs[cur_dir].bad == 1 ? LB_WALK_BAD : 0;
}
static int w_next(void *c, struct lb_ent *e)
{
    (void)c;
    if (++calls == stop_at) return LB_WALK_STOP;
    while (at_file < dir_files[cur_dir + 1]) {
        const struct file *f = &files[list[at_file++]];
        if (f->gone) continue;
        if (building && !b.to_read) CHECK(b.read == given++);
        *e = (struct lb_ent){ .name = f->name, .size = f->size, .time = f->time, .cluster = f->cluster, .format = 3,
                              .contiguous = f->cluster & 1u };
        return 1;
    }
    if (dirs[cur_dir].bad) return LB_WALK_BAD;
    for (; at_dir < ndirs; at_dir++)
        if (dirs[at_dir].parent == cur_dir) {
            *e = (struct lb_ent){ .name = dirs[at_dir].name, .cluster = (uint32_t)at_dir, .run = (uint32_t)at_dir % 5u, .dir = 1 };
            at_dir++;
            return 1;
        }
    if (dirs[cur_dir].again && at_dir++ == ndirs) {
        *e = (struct lb_ent){ .name = "again", .cluster = (uint32_t)dirs[cur_dir].again - 1u, .run = (uint32_t)(dirs[cur_dir].again - 1) % 5u, .dir = 1 };
        return 1;
    }
    return LB_WALK_END;
}
static int w_tags(void *c, const struct lb_ent *e, struct lb_tags *t)
{
    (void)c;
    if (++calls == stop_at) return LB_WALK_STOP;
    const struct file *f = &files[list[at_file - 1]];
    CHECK(e->name == f->name && b.read < b.to_read);     /* (the same: they are being sorted) */
    *t = f->t;
    tag_reads++;
    return 0;
}
static const struct lb_walk walk = { w_open, w_next, w_tags, 0 };

static int add_dir(int parent, const char *name) { dirs[ndirs].parent = parent; dirs[ndirs].bad = dirs[ndirs].again = 0; strcpy(dirs[ndirs].name, name); return ndirs++; }
static struct file *add_file(int dir, const char *name)
{
    struct file *f = &files[nfiles++];
    memset(f, 0, sizeof *f);
    f->dir = dir;
    strcpy(f->name, name);
    f->size = 1000u + rnd(1000000);
    f->time = rnd(1u << 30);
    f->cluster = rnd(1u << 24);
    f->t.len_s = (uint16_t)rnd(600);
    f->t.sound = (uint8_t)rnd(32);
    f->t.ext = !rnd(4);
    return f;
}
static void clear(void) { nfiles = ndirs = 0; add_dir(0, ""); }

/* ---- the card */
static uint8_t disk[DISK * 512];
static uint32_t copy, scr, scr_n, ops, fail_at, halt_at, cut_at, off, nrd, nwr, srd, swr, writes_ok, keep;
static struct ix x;
static int odd;                                  /* saved states that don't fit: a sector outside is an error, as in libfile.c */
static int outside(uint32_t s, uint32_t n) { return odd && (s >= scr + scr_n || n > scr + scr_n - s); }
static int rd(void *c, uint32_t s, uint32_t n, void *d)
{
    (void)c;
    CHECK(n && n <= 8u);
    if (outside(s, n)) return -5;
    CHECK(n && s + n <= scr + scr_n && !((uintptr_t)d & 3u));
    CHECK(!b.stop);
    if (off || ++ops == fail_at) return -5;
    if (ops == halt_at) b.stop = 1;
    nrd++; srd += n;
    memcpy(d, disk + s * 512u, n * 512u);
    return 0;
}
static int wr(void *c, uint32_t s, uint32_t n, const void *d)
{
    (void)c;
    CHECK(n && n <= 8u);
    if (outside(s, n)) return -5;
    CHECK(writes_ok && n && s + n <= scr + scr_n && !((uintptr_t)d & 3u));
    CHECK(s >= scr || (s / copy == (s + n - 1u) / copy && s / copy != keep));   /* never the copy that counts */
    CHECK(!b.stop);
    if (off || ++ops == fail_at) return -5;
    if (ops == halt_at) b.stop = 1;
    if (ops == cut_at) {                         /* the power goes: this write is half done, nothing works after it */
        off = 1;
        for (uint32_t i = 0; i < n * 512u; i++) disk[s * 512u + i] = i % 512u < 200u ? ((const uint8_t *)d)[i] : (uint8_t)(i * 7u);
        return -5;
    }
    nwr++; swr += n;
    memcpy(disk + s * 512u, d, n * 512u);
    return 0;
}
static const struct ix_io io = { rd, wr, 0 };
static uint32_t nbuf = 10, late, buf[24 * 128 + 1];

static void card(uint32_t copy_sectors, uint32_t scratch)
{
    copy = copy_sectors; scr = 2u * copy; scr_n = scratch;
    CHECK(scr + scr_n <= DISK);
    memset(disk, 0xA5, sizeof disk);
    CHECK(ix_open(&x, &io, copy, buf) == IX_OK && x.cur == -1);
}
static void setup(void)
{
    memset(&b, 0x5A, sizeof b);
    b.x = &x; b.walk = &walk; b.lists = 0; b.scratch = scr; b.scratch_n = scr_n; b.buf = buf; b.nbuf = nbuf; b.nbuf_late = late; b.serial = 77; b.sectors = 999; b.stop = 0;
    buf[(late > nbuf ? late : nbuf) * 128u] = 0xC0FFEE00u;
    keep = x.cur < 0 ? 9u : (uint32_t)x.cur;
}
static int same(void) { setup(); writes_ok = building = 0; return lb_same(&b); }
static int build(int all) { setup(); fresh = all; writes_ok = building = 1; int r = lb_build(&b, all); CHECK(buf[(late > nbuf ? late : nbuf) * 128u] == 0xC0FFEE00u); return r; }

/* ---- the index read back, whole */
static uint8_t part[LI_PARTS][DISK * 256];
static struct li_meta m;
static void load(void)
{
    uint32_t have = 0, pos = 0;
    static uint32_t s[128], blk[IX_BLOCK * 128];
    CHECK(ix_open(&x, &io, copy, s) == IX_OK && x.cur >= 0);
    int r;
    while ((r = ix_check(&x, &pos, blk)) == 1) { }
    CHECK(r == 0);
    for (unsigned p = 0; p < LI_PARTS; p++) {
        uint32_t n = x.part[p].bytes;
        CHECK(ix_read(&x, p, 0, part[p], n, s, &have) == IX_OK);
        const uint8_t *at = disk + ((uint32_t)x.cur * copy + x.part[p].at) * 512u;
        for (; n % 512u; n++) CHECK(!at[n]);     /* a part's last sector: nothing of what was in the RAM */
    }
    memcpy(&m, x.meta, sizeof m);
}
static const struct lib_rec *rec(uint32_t i) { return (const struct lib_rec *)(const void *)part[LI_SONGS] + i; }
static const struct li_name *nam(unsigned p, uint32_t i) { return (const struct li_name *)(const void *)part[p] + i; }
static const uint16_t *u16s(unsigned p) { return (const uint16_t *)(const void *)part[p]; }
static const uint32_t *u32s(unsigned p) { return (const uint32_t *)(const void *)part[p]; }
static const struct li_run *run_of(unsigned p, uint32_t i) { return (const struct li_run *)(const void *)part[p] + i; }
static const char *txt(uint32_t place)
{
    uint32_t o = (place & LR_TITLE_MAX) * 4u;
    CHECK(o < x.part[LI_TEXTS].bytes);
    return (const char *)part[LI_TEXTS] + o;
}

static const char *reading(uint32_t place)       /* of the text at place, or NULL: lies behind it, after a byte of its own */
{
    uint32_t o = (place & LR_TITLE_MAX) * 4u + ((uint32_t)strlen(txt(place)) / 4u + 1u) * 4u;
    const char *s = (const char *)part[LI_TEXTS] + o;
    return o < x.part[LI_TEXTS].bytes && *s == LI_READING ? s + 1 : 0;
}
static const char *goes_by(uint32_t place) { const char *s = reading(place); return s ? s : txt(place); }
static int in_order(uint32_t a, uint32_t c)      /* as the names go by; read alike: as they are */
{
    int d = col_cmp(goes_by(a), goes_by(c));
    return d ? d : col_cmp(txt(a), txt(c));
}

static struct file *song_file[MAXN];             /* the walk's order, as the design says */
static int nsong;
static void number(void)
{
    static int q[MAXD];
    int n = 1;
    q[0] = 0;
    nsong = 0;
    for (int i = 0; i < n; i++) {
        int d = q[i], deep = 0;
        for (int k = d; k; k = dirs[k].parent) deep++;
        if (dirs[d].bad != 1) for (int k = dir_files[d]; k < dir_files[d + 1]; k++) if (!files[list[k]].gone) song_file[nsong++] = &files[list[k]];
        if (!dirs[d].bad) for (int k = d + 1; k < ndirs; k++) if (dirs[k].parent == d && deep + 1 < (int)LI_DEPTH) q[n++] = k;
    }
}
static uint64_t dir_id(int d) { return d ? lib_folder_id(dir_id(dirs[d].parent), pg_name_hash(dirs[d].name)) : LIB_ROOT_ID; }
static void trimmed(char *to, const char *s) { strcpy(to, s); nm_trim(to); }
static int same_name(const char *a, const char *c) { return nm_hash(NM_SEED, a) == nm_hash(NM_SEED, c); }
static int by(uint32_t a, uint32_t c) { return a < c ? -1 : a > c; }
static uint32_t year_of(uint32_t album) { uint32_t y = album == LR_NONE ? 0 : nam(LI_ALBUMS, album)->text >> LI_YEAR & 255u; return y ? y : 999u; }
static uint32_t whose(uint32_t i) { return rec(i)->album == LR_NONE ? rec(i)->artist : nam(LI_ALBUMS, rec(i)->album)->link; }
static int rule(uint32_t i, uint32_t k, unsigned order)
{
    const struct lib_rec *p = rec(i), *q = rec(k);
    struct lib_song s, t;
    int c = 0;
    lr_unpack(p, &s);
    lr_unpack(q, &t);
    if (order == LI_BY_TITLE) c = in_order(lr_title(p), lr_title(q));
    if (order == LI_BY_GENRE) c = by(p->genre, q->genre);
    if (!c && (order == LI_BY_GENRE || order == LI_BY_ARTIST)) {
        c = by(whose(i), whose(k));
        if (!c) c = by(year_of(p->album), year_of(q->album));
    }
    if (!c && order != LI_BY_TITLE) {
        c = by(p->album, q->album);
        if (!c) c = by(s.disc ? s.disc : 1u, t.disc ? t.disc : 1u);
        if (!c) c = by(s.track ? s.track : 5000u, t.track ? t.track : 5000u);
        if (!c) {
            uint8_t a[COL_KEY], e[COL_KEY];
            col_key(song_file[i]->name, a);
            col_key(song_file[k]->name, e);
            c = memcmp(a, e, 7);
        }
        if (!c) return 0;                        /* (the last letters of the key differ by the order) */
    }
    return c ? c : by(i, k);
}

static uint32_t readings_seen, names_read;
static void verify(void)
{
    static const uint8_t kinds[3] = { LI_ARTISTS, LI_ALBUMS, LI_GENRES };
    static uint8_t seen[MAXN];
    load();
    number();
    uint32_t n = m.songs;
    CHECK(m.serial == 77 && m.sectors == 999 && n + m.left_out == (uint32_t)nsong && x.part[LI_SONGS].bytes == n * 32u);
    CHECK(b.read == n && b.to_read == (uint32_t)nsong);
    /* folders */
    const struct li_folder *f = (const struct li_folder *)(const void *)part[LI_FOLDERS];
    CHECK(x.part[LI_FOLDERS].bytes == m.folders * 32u && f[0].cluster == 0 && li_first(&f[0]) == 0);
    for (uint32_t i = 0; i < m.folders; i++) {
        CHECK((f[i].id[0] | (uint64_t)f[i].id[1] << 32) == dir_id((int)f[i].cluster));
        CHECK(!i || (f[i].parent < i && f[f[i].parent].cluster == (uint32_t)dirs[f[i].cluster].parent && li_first(&f[i]) >= li_first(&f[i - 1])));
        uint32_t end = i + 1u < m.folders ? li_first(&f[i + 1u]) : (uint32_t)nsong;
        for (uint32_t s = li_first(&f[i]); s < end && s < n; s++) CHECK(rec(s)->folder == i && song_file[s]->dir == (int)f[i].cluster);
    }
    /* names */
    const uint32_t cnt[3] = { m.artists, m.albums, m.genres };
    for (unsigned k = 0; k < 3; k++) {
        CHECK(x.part[kinds[k]].bytes == (cnt[k] + 2u) * 32u);
        for (uint32_t i = 1; i < cnt[k]; i++) {
            CHECK(in_order(nam(kinds[k], i - 1u)->text, nam(kinds[k], i)->text) <= 0);
            if (k != 1u) CHECK(!same_name(txt(nam(kinds[k], i - 1u)->text), txt(nam(kinds[k], i)->text)));
        }
        for (uint32_t i = 0; i <= cnt[k]; i++) CHECK(nam(kinds[k], i)->first <= nam(kinds[k], i + 1u)->first);
        CHECK(nam(kinds[k], cnt[k] + 1u)->first == n);
        for (uint32_t i = 0; i < cnt[k] && k != 1u; i++)
            CHECK((nam(kinds[k], i)->id[0] | (uint64_t)nam(kinds[k], i)->id[1] << 32) == nm_hash(NM_SEED, txt(nam(kinds[k], i)->text)));
    }
    CHECK(m.various < m.artists && same_name(txt(nam(LI_ARTISTS, m.various)->text), "Various artists"));
    /* songs against their files */
    for (uint32_t i = 0; i < n; i++) {
        const struct lib_rec *r = rec(i);
        const struct file *q = song_file[i];
        struct lib_song s;
        char t[5][64];
        lr_unpack(r, &s);
        trimmed(t[0], q->t.text.title); trimmed(t[1], q->t.text.artist); trimmed(t[2], q->t.text.album);
        trimmed(t[3], q->t.text.album_artist); trimmed(t[4], q->t.text.genre);
        CHECK(r->name == pg_name_hash(q->name) && r->size == q->size && r->time == ((q->time & ~31u) | q->t.sound) && (r->cluster & 0x3FFFFFFFu) == q->cluster && r->len_s == q->t.len_s);
        CHECK(s.track == q->t.track && s.disc == q->t.text.disc && s.year == q->t.year && s.format == 3 && s.contiguous == (q->cluster & 1u));
        if (*t[0]) CHECK(!strcmp(txt(lr_title(r)), t[0]));
        else {
            const char *a = txt(lr_title(r)), *dot = strrchr(q->name, '.');
            size_t l = strlen(a), whole = dot && dot != q->name && !q->t.ext ? (size_t)(dot - q->name) : strlen(q->name);
            CHECK(l < 64 && (l == whole ? !memcmp(a, q->name, l) : whole > 63 && !strcmp(a + l - 3, "\xE2\x80\xA6") && !memcmp(a, q->name, l - 3)));
        }
        CHECK(*t[1] ? r->artist < m.artists && same_name(txt(nam(LI_ARTISTS, r->artist)->text), t[1]) : r->artist == LR_NONE);
        CHECK(*t[4] ? r->genre < m.genres && same_name(txt(nam(LI_GENRES, r->genre)->text), t[4]) : r->genre == LR_NONE);
        CHECK(*t[2] ? r->album < m.albums && same_name(txt(nam(LI_ALBUMS, r->album)->text), t[2]) : r->album == LR_NONE);
        if (*t[2]) {
            const struct li_name *a = nam(LI_ALBUMS, r->album);
            uint64_t seed = *t[3] ? nm_hash(NM_SEED, t[3]) : dir_id(q->dir);
            CHECK((a->id[0] | (uint64_t)a->id[1] << 32) == nm_hash(lib_id_byte(seed, 0), t[2]));
            CHECK(!(a->text & LI_TAGGED) == !*t[3]);
            if (*t[3]) CHECK(same_name(txt(nam(LI_ARTISTS, a->link)->text), t[3]));
        }
    }
    /* readings: a title's is its file's; a name's the first of those its songs' files give */
    static const char *first[3][MAXN];
    memset(first, 0, sizeof first);
    for (uint32_t i = 0; i < n; i++) {
        struct tags_lib t = song_file[i]->t.text;
        const struct lib_rec *r = rec(i);
        nm_trim(t.title); nm_trim(t.artist); nm_trim(t.album); nm_trim(t.album_artist);
        const char *is = reading(lr_title(r));
        int has = *t.title && col_reading(t.title, t.sort[0]);
        CHECK(has ? is && !strcmp(is, t.sort[0]) : !is);
        readings_seen += (uint32_t)has;
        const struct { const char *name, *sort; uint32_t num; int k; } w[3] = {
            { t.artist, song_file[i]->t.text.sort[1], r->artist, 0 }, { t.album, song_file[i]->t.text.sort[2], r->album, 1 },
            { t.album_artist, song_file[i]->t.text.sort[3], *t.album && *t.album_artist ? nam(LI_ALBUMS, r->album)->link : LR_NONE, 0 } };
        for (unsigned k = 0; k < 3; k++) {
            if (!*w[k].name || w[k].num == LR_NONE || !col_reading(w[k].name, w[k].sort)) continue;
            const char **f = &first[w[k].k][w[k].num];
            if (!*f || col_cmp(w[k].sort, *f) < 0) *f = w[k].sort;
        }
    }
    for (unsigned k = 0; k < 3 && fresh; k++)
        for (uint32_t i = 0; i < cnt[k]; i++) {
            const char *is = reading(nam(kinds[k], i)->text);
            CHECK(first[k][i] ? is && !strcmp(is, first[k][i]) : !is);
            names_read += is != 0;
        }
    /* an album: its songs, year, artist */
    for (uint32_t a = 0; a < m.albums; a++) {
        const struct li_name *p = nam(LI_ALBUMS, a);
        uint32_t y = 0, one = LR_NONE, many = 0;
        CHECK(p[1].first > p->first);
        for (uint32_t i = p->first; i < p[1].first; i++) {
            const struct lib_rec *r = rec(u32s(LI_BY_ALBUM)[i]);
            CHECK(r->album == a);
            if (r->where >> 24 > y) y = r->where >> 24;
            if (r->artist != LR_NONE) { many |= one != LR_NONE && one != r->artist; one = r->artist; }
        }
        CHECK((p->text >> LI_YEAR & 255u) == y && ((p->text & LI_TAGGED) || p->link == (many ? m.various : one)));
    }
    /* the orders */
    for (unsigned o = LI_BY_TITLE; o <= LI_BY_GENRE; o++) {
        CHECK(x.part[o].bytes == n * 4u);
        memset(seen, 0, sizeof seen);
        for (uint32_t i = 0; i < n; i++) {
            CHECK(u32s(o)[i] < n && !seen[u32s(o)[i]]++);
            if (i) CHECK(rule(u32s(o)[i - 1u], u32s(o)[i], o) <= 0);
        }
    }
    /* runs and first rows */
    for (int g = 0; g < 2; g++) {
        unsigned pr = g ? LI_GEN_ALBUMS : LI_ART_ALBUMS, pn = g ? LI_GENRES : LI_ARTISTS, po = g ? LI_BY_GENRE : LI_BY_ARTIST;
        uint32_t nr = g ? m.gen_albums : m.art_albums, all = g ? m.genres : m.artists, row = 0;
        CHECK(x.part[pr].bytes == nr * 8u);
        for (uint32_t a = 0; a <= all; a++) {
            const struct li_name *p = nam(pn, a);
            CHECK(p->first == row && p->link <= p[1].link && p[1].link <= nr);
            for (uint32_t k = p->link; k < p[1].link; k++) {
                const struct li_run *r = run_of(pr, k);
                uint32_t end = k + 1u < nr ? r[1].first : n;
                CHECK(r->first == row && end > row && (k == p->link || r[-1].album != r->album || r[-1].artist != r->artist));
                for (; row < end; row++) {
                    uint32_t s = u32s(po)[row], of = g ? rec(s)->genre : whose(s);
                    CHECK(rec(s)->album == r->album && whose(s) == r->artist && of == (a < all ? a : LR_NONE));
                }
            }
            CHECK(p[1].first == row);
        }
        CHECK(row == n);
    }
    uint32_t sh = 0;
    for (uint32_t a = 0; a <= m.artists; a++) if (nam(LI_ARTISTS, a + 1u)->first > nam(LI_ARTISTS, a)->first) CHECK(u16s(LI_SHOWN)[sh++] == a);
    CHECK(sh == m.shown && x.part[LI_SHOWN].bytes == sh * 2u);
    /* letters */
    const uint32_t rows[4] = { n, m.shown - (m.shown && u16s(LI_SHOWN)[m.shown - 1u] == m.artists), m.albums, m.genres };
    for (unsigned l = 0; l < 4; l++) {
        const uint32_t *t = u32s(LI_LETTERS) + l * COL_LETTERS;
        uint32_t row = 0;
        for (unsigned c = 0; c < COL_LETTERS; c++) {
            for (; row < rows[l]; row++) {
                const char *s = l == 0 ? goes_by(lr_title(rec(u32s(LI_BY_TITLE)[row]))) : l == 1 ? goes_by(nam(LI_ARTISTS, u16s(LI_SHOWN)[row])->text) :
                                goes_by(nam(l == 2 ? LI_ALBUMS : LI_GENRES, row)->text);
                if (col_letter(s) >= c) break;
            }
            CHECK(t[c] == row);
        }
    }
}

/* ---- volumes */
static const char *const words[] = { "love", "Night", "the", "Blue", "\xC3\x89toile", "\xE5\xA4\x9C", "\xE3\x81\x95\xE3\x81\x8F\xE3\x82\x89",
    "\xE3\x82\xB5\xE3\x83\xA8", "42", "(live)", "zero", "Quiet", "motion", "Ærø", "river", "one" };
static void phrase(char *to, unsigned n) { *to = 0; while (n--) { strcat(to, words[rnd(16)]); if (n) strcat(to, " "); } }
static int one_spelling;                         /* (an update keeps the spelling the index has) */
static int japanese;                             /* so many of mixed()'s files in 10 */
static void spelled(char *name, char *sort)      /* readings that fit, that differ, that don't count, none */
{
    static const char *const n[6] = { "夜空", "「恋」", "24時間", "あの夏", "Love 恋", "星々 live" };
    static const char *const r[6][3] = { { "よぞら", "ヤクウ", "Yozora" }, { "こい", "れん", "「こい" }, { "にじゅうよじかん", "ニジュウ", "" },
                                         { "あのなつ", "アノナツ", "ano" }, { "らぶこい", "ラブ", "L" }, { "ほしぼし", "ホシボシ", " ほし " } };
    unsigned i = rnd(6);
    strcpy(name, n[i]);
    *sort = 0;
    if (rnd(3)) strcpy(sort, r[i][rnd(3)]);
}
static void mixed(int nd, int nf)                /* anything goes */
{
    char s[100], a[8][40], al[8][40];
    clear();
    for (int i = 0; i < 8; i++) { phrase(a[i], 1 + rnd(2)); phrase(al[i], 1 + rnd(2)); }
    for (int i = 1; i < nd; i++) { snprintf(s, sizeof s, "d%d", i); add_dir((int)rnd((uint32_t)(i < 3 ? 1 : i)), s); }
    for (int i = 0; i < nf; i++) {
        char p[60];
        phrase(p, 1 + rnd(3));
        snprintf(s, sizeof s, rnd(20) ? "%s %d.mp3" : "%s with a name that is longer than sixty-three bytes %d.mp3", p, i);
        struct file *f = add_file((int)rnd((uint32_t)nd), s);
        struct tags_lib *t = &f->t.text;
        if (rnd(5)) phrase(t->title, 1 + rnd(4));
        if (rnd(6)) snprintf(t->artist, 64, rnd(9) ? "%s" : " %s ", a[rnd(8)]);
        if (rnd(6)) strcpy(t->album, al[rnd(8)]);
        if (!rnd(3)) strcpy(t->album_artist, rnd(8) ? a[rnd(8)] : one_spelling ? "Various artists" : "VARIOUS ARTISTS");
        if (rnd(4)) phrase(t->genre, 1);
        if (rnd(3)) f->t.track = (uint16_t)rnd(30);
        if (rnd(3)) f->t.year = (uint16_t)(1950 + rnd(80));
        if (!rnd(3)) t->disc = (uint8_t)rnd(4);
        if ((int)rnd(10) < japanese) {
            spelled(t->title, t->sort[0]);
            spelled(t->artist, t->sort[1]);
            if (rnd(2)) spelled(t->album, t->sort[2]);
            if (rnd(2)) spelled(t->album_artist, t->sort[3]);
            for (unsigned k = 0; k < 4; k++) nm_trim(t->sort[k]);
        }
    }
    volume();
}
static int alike = 1;
static void spoken(char *to, uint32_t seed, int words_n)  /* the same words for the same seed */
{
    static const char *const syl[] = { "ma", "ri", "lo", "ten", "sha", "vo", "ki", "del", "an", "or", "pe", "su", "gra", "mi", "nu", "wa" };
    uint32_t h = seed * 2654435761u ^ 0x5bd1e995u;
    *to = 0;
    for (int w = 0; w < words_n; w++) {
        for (int i = 0; i < 2 + (int)(h >> 7 & 1u); i++) { h = h * 1664525u + 1013904223u; strcat(to, syl[h >> 28]); }
        if (w + 1 < words_n) strcat(to, " ");
    }
}
static void tidy(int albums, int each, int one_folder)
{
    char s[100];
    clear();
    for (int i = 0; i < albums && !one_folder; i++) {
        if (i % 3 == 0) { snprintf(s, sizeof s, "Artist %c%d", 'A' + (i / 3 * 7) % 26, i / 3); add_dir(0, s); }
        int artist = ndirs - 1;
        while (dirs[artist].parent) artist--;
        snprintf(s, sizeof s, "Album %c%d", 'A' + (i * 11) % 26, i);
        add_dir(artist, s);
    }
    for (int i = 0; i < albums * each; i++) {
        int k = one_folder ? (int)rnd((uint32_t)albums) : i / each, d = 0;
        if (!one_folder) d = 2 + k / 3 + k;
        snprintf(s, sizeof s, "%02d - Some title %d.flac", i % each + 1, i);
        struct file *f = add_file(d, s);
        struct tags_lib *t = &f->t.text;
        if (alike) {                             /* long beginnings in common */
            snprintf(t->title, 64, "%c song number %d", 'A' + (i * 17) % 26, i);
            snprintf(t->artist, 64, "%c artist called %d", 'A' + (k / 3 * 7) % 26, k / 3);
            snprintf(t->album, 64, "%c album of some name %d", 'A' + (k * 11) % 26, k);
        } else {
            spoken(t->title, (uint32_t)i % 15000u, 4);
            spoken(t->artist, (uint32_t)k / 3u + 100000u, 3);
            spoken(t->album, (uint32_t)k + 200000u, 4);
        }
        snprintf(t->genre, 64, "Genre %d", k % 90);
        f->t.track = (uint16_t)(i % each + 1);
        f->t.year = (uint16_t)(1960 + k % 60);
    }
    volume();
}
static void change(void)                         /* some files edited, gone, new; a folder renamed */
{
    for (int i = 0; i < nfiles; i++) {
        struct file *f = &files[i];
        if (!rnd(12)) { f->time += 32; phrase(f->t.text.artist, 2); phrase(f->t.text.title, 3); }
        else if (!rnd(12)) f->gone = 1;
        else if (!rnd(20)) f->cluster ^= 5u;     /* moved, not changed: its tags aren't read again */
    }
    for (int i = 0; i < 5; i++) {
        char s[40];
        snprintf(s, sizeof s, "new %u.mp3", rnd(100000));
        phrase(add_file((int)rnd((uint32_t)ndirs), s)->t.text.album, 1);
    }
    if (ndirs > 2) strcat(dirs[1 + rnd((uint32_t)ndirs - 1u)].name, "x");
    volume();
}
static struct { uint64_t id; uint32_t size, time; } had[MAXN];
static int nhad;
static void remember(void)
{
    number();
    nhad = nsong;
    for (int i = 0; i < nsong; i++) {
        had[i].id = lib_song_id(dir_id(song_file[i]->dir), pg_name_hash(song_file[i]->name));
        had[i].size = song_file[i]->size;
        had[i].time = song_file[i]->time;
    }
}
static uint32_t to_read(void)                    /* the files that are new, have another path, size or time */
{
    uint32_t n = 0;
    number();
    for (int i = 0; i < nsong; i++) {
        uint64_t id = lib_song_id(dir_id(song_file[i]->dir), pg_name_hash(song_file[i]->name));
        int k = 0;
        while (k < nhad && (had[k].id != id || had[k].size != song_file[i]->size || had[k].time != song_file[i]->time)) k++;
        n += k == nhad;
    }
    return n;
}
static void costs(const char *name)
{
    printf("%s: %u songs, %u folders, %u artists, %u albums; %u reads of %u sectors, %u writes of %u; copy %u KB\n", name, m.songs,
           m.folders, m.artists, m.albums, nrd, srd, nwr, swr, x.used / 2u);
}

static uint32_t want[LI_PARTS], want_n[LI_PARTS];
static void remember_index(void) { load(); for (unsigned p = 0; p < LI_PARTS; p++) { want[p] = x.part[p].crc; want_n[p] = x.part[p].bytes; } }
static void same_index(void)
{
    verify();
    for (unsigned p = 0; p < LI_PARTS; p++) CHECK(x.part[p].crc == want[p] && x.part[p].bytes == want_n[p]);
}

/* builds that end early and go on. first: nothing on the card before; else an update */
static void going_on(int first)
{
    static uint8_t start[DISK * 512];
    static uint32_t s[128];
    card(1200, 1200);
    mixed(7, 150);
    if (!first) { CHECK(build(0) == LB_OK); for (int i = 0; i < nfiles; i++) if (rnd(3)) files[i].time += 32; }
    memcpy(start, disk, sizeof start);
    struct ix was = x;
    ops = tag_reads = 0;
    CHECK(build(0) == LB_OK);
    uint32_t all = ops, tags = tag_reads, saved = 0;
    verify();
    remember_index();
    for (uint32_t f = 1; f <= all; f++)
        for (int cut = 0; cut < 2; cut++) {
            memcpy(disk, start, sizeof start);
            x = was;
            ops = tag_reads = 0;
            if (cut) cut_at = f; else halt_at = f;
            int r = build(0);
            cut_at = halt_at = off = 0;
            if (r == LB_OK) continue;            /* (stopped behind the last access; a cut in a read did nothing) */
            CHECK(r == (cut ? LB_EIO : LB_ESTOP) && x.cur == was.cur);
            uint32_t before = tag_reads;
            b.stop = 0;
            CHECK(ix_open(&x, &io, copy, s) == IX_OK);           /* as after a start */
            if (x.cur != was.cur) { load(); continue; }          /* (the header was written: done after all) */
            if (f % 5u == 0) {                   /* once more, a little further */
                ops = 0;
                halt_at = 40u + rnd(200);
                CHECK(build(0) == LB_ESTOP || !b.stop || x.cur != was.cur);
                halt_at = b.stop = 0;
                CHECK(ix_open(&x, &io, copy, s) == IX_OK);
                if (x.cur != was.cur) continue;
            }
            CHECK(build(0) == LB_OK);
            same_index();
            saved += tag_reads < before + tags;
            if (!cut && f % 5u) CHECK(tag_reads <= before + tags && (before < 2u * LB_SAVE_EVERY || tag_reads <= tags + LB_SAVE_EVERY ||
                                      tag_reads == before + tags));       /* (all again: stopped in the finals) */
        }
    CHECK(saved > (japanese ? all / 3u : all));  /* most of the 2 * all went on; not once files that disagree about a reading
                                                    were put right */
    what = first ? "changed in between, first" : "changed in between, update";
    for (uint32_t f = 30; f < all; f += 7) {
        memcpy(disk, start, sizeof start);
        x = was;
        ops = 0;
        halt_at = f;
        int r = build(0);                        /* (close to its end: done) */
        CHECK(r == LB_ESTOP || r == LB_OK);
        halt_at = 0;
        struct file *q = &files[rnd((uint32_t)nfiles)];
        q->time += 32;
        phrase(q->t.text.title, 3);
        CHECK(build(0) == LB_OK);
        verify();
    }
}

/* what was saved is damaged; and many folders with few songs, whose list lies over what was saved */
static void bad_saves(void)
{
    static uint8_t start[DISK * 512], stopped[DISK * 512];
    static uint32_t s[128];
    for (int many = 0; many < 2; many++) {
        what = many ? "many folders, few songs" : "damaged state";
        card(1200, 1200);
        mixed(many ? 300 : 7, many ? 70 : 100);
        memcpy(start, disk, sizeof start);
        ops = 0;
        CHECK(build(0) == LB_OK);
        uint32_t all = ops, places = 0;
        verify();
        remember_index();
        for (uint32_t f = 1; f < all; f += many ? 3 : all / 9u) {
            memcpy(disk, start, sizeof start);
            CHECK(ix_open(&x, &io, copy, s) == IX_OK);
            ops = 0;
            halt_at = f;
            CHECK(build(0) == LB_ESTOP);
            halt_at = b.stop = 0;
            memcpy(stopped, disk, sizeof stopped);
            uint32_t at = b.save_at, end = scr + scr_n;
            for (uint32_t i = at * 512u; i < end * 512u; i += many ? end * 512u : 97u) {
                memcpy(disk, stopped, sizeof stopped);
                if (!many) disk[i] ^= 0x10;
                places++;
                CHECK(ix_open(&x, &io, copy, s) == IX_OK && build(0) == LB_OK);
                same_index();
            }
        }
        CHECK(places > 100);
    }
}

/* Saved states that don't fit (M-124): each word changed in turn. Whatever comes of it, the build stays inside its arrays and
   ends, and the one after it is as always. Then the unfinished copy's own words, from which the later steps go on */
static void odd_states(void)
{
    static uint8_t start[DISK * 512], stopped[DISK * 512];
    static uint32_t s[128];
    static const uint32_t to[] = { 0xFFFFFFFFu, 0, 0x80000000u, 0x75757575u, 1, 0x7FFFFFFFu, 0x00010000u, 0x20202020u, 65520u, 0xFFFF0000u };
    what = "saved states that don't fit";
    card(1200, 1200);
    mixed(7, 60);
    memcpy(start, disk, sizeof start);
    ops = 0;
    CHECK(build(0) == LB_OK);
    uint32_t all = ops, tried = 0, went_on = 0, phases = 0;
    verify();
    remember_index();
    for (uint32_t f = all / 7u; f < all; f += all / 7u) {
        memcpy(disk, start, sizeof start);
        CHECK(ix_open(&x, &io, copy, s) == IX_OK);
        ops = 0;
        halt_at = f;
        CHECK(build(0) == LB_ESTOP);
        halt_at = b.stop = 0;
        memcpy(stopped, disk, sizeof stopped);
        const uint32_t at = b.save_at, len = (scr + scr_n - at) / 2u, tag0 = tag_reads;
        uint32_t h[2][10], new = 2;
        for (uint32_t i = 0; i < 2; i++) {
            memcpy(h[i], stopped + (at + i * len) * 512u, sizeof h[i]);
            if (h[i][9] == munix_crc32(0, h[i], 36u) && h[i][0] && (new == 2 || h[i][3] > h[new][3])) new = i;
        }
        if (new == 2) continue;                  /* (nothing saved yet, or taken back) */
        phases |= 1u << h[new][4];
        odd = 1;
        uint8_t *body = disk + (at + new * len + 1u) * 512u;
        const uint32_t words = (len - 6u) * 128u;                   /* (the last five sectors are contents, not state) */
        for (uint32_t w = 0; w < words + 2u; w++)
            for (uint32_t k = 0; k < (w < words ? 2u : 4u); k++) {
                uint32_t n[10], v = to[(w * 3u + k * 7u + f / 7u) % (sizeof to / sizeof *to)];
                memcpy(disk, stopped, sizeof stopped);
                memcpy(n, h[new], sizeof n);
                if (w < words) memcpy(body + w * 4u, &v, 4);
                else n[w == words ? 4 : 3] = w == words ? k : 0;     /* the phase; the state's number */
                n[6] = munix_crc32(0, body, (len - 1u) * 512u);
                n[9] = munix_crc32(0, n, 36u);
                memcpy(disk + (at + new * len) * 512u, n, sizeof n);
                CHECK(ix_open(&x, &io, copy, s) == IX_OK);
                tag_reads = 0;
                int r = build(0);
                CHECK(r == LB_OK || r == LB_EIO || r == LB_EROOM || r == LB_EMOVED);
                went_on += r == LB_OK && tag_reads < (uint32_t)nsong;
                tried++;
                if (r == LB_OK) { load(); if (w % 8u) continue; }
                CHECK(ix_open(&x, &io, copy, s) == IX_OK && build(1) == LB_OK);
                same_index();
            }
        (void)tag0;
        for (uint32_t t = 0; t < 1000u; t++) {
            memcpy(disk, stopped, sizeof stopped);
            for (uint32_t k = 0; k < 6u; k++) {
                uint32_t v = to[rnd(10)] ^ (rnd(2) ? rnd(0xFFFFFFu) : 0u);
                memcpy(disk + rnd((at - 1u) * 128u) * 4u % (k & 1u ? 60u * 512u : at * 512u), &v, 4);
            }
            CHECK(ix_open(&x, &io, copy, s) == IX_OK);
            int r = build(0);
            CHECK(r == LB_OK || r == LB_EIO || r == LB_EROOM || r == LB_EMOVED);
            tried++;
        }
        odd = 0;
    }
    CHECK(tried > 8000 && went_on > 1000 && phases == 6u);
    printf("%u changed states, %u of them gone on from\n", tried, went_on);
}

#ifndef LIBBUILD_PARTS_ONLY                      /* (test_libread.c takes the volumes and the card from here) */
/* What a build leaves, whole or stopped, for a program with another version of the index (file: its cards, one behind the
   other): that one must begin from nothing, as on an empty card. The volume is the same in both */
static void versions(const char *file, int take)
{
    static uint8_t empty[DISK * 512];
    static uint32_t s[128];
    FILE *f = fopen(file, take ? "rb" : "wb");
    CHECK(f);
    what = take ? "another version" : "for another version";
    card(1200, 900);
    mixed(10, 200);
    memcpy(empty, disk, sizeof empty);
    ops = tag_reads = 0;
    CHECK(build(0) == LB_OK);
    uint32_t all = ops, tags = tag_reads;
    verify();
    remember_index();
    for (uint32_t i = 1; i <= 12; i++) {         /* (the last one isn't stopped) */
        if (take) {
            CHECK(fread(disk, (scr + scr_n) * 512u, 1, f) == 1 && ix_open(&x, &io, copy, s) == IX_OK && x.cur == -1);
            tag_reads = 0;
            CHECK(build(0) == LB_OK && tag_reads == tags);
            same_index();
            continue;
        }
        memcpy(disk, empty, sizeof disk);
        CHECK(ix_open(&x, &io, copy, s) == IX_OK);
        ops = 0;
        halt_at = i < 12 ? all * i / 12u : 0;
        CHECK(build(0) == (i < 12 ? LB_ESTOP : LB_OK));
        halt_at = b.stop = 0;
        CHECK(fwrite(disk, (scr + scr_n) * 512u, 1, f) == 1);
    }
    CHECK(!fclose(f));
}

int main(int argc, char **argv)
{
    if (argc > 2 && argv[1][0] != 'l') {
        versions(argv[2], argv[1][0] == 't');
        printf("ok\n");
        return 0;
    }
    if (argc > 1 && argv[1][0] == 'o') { odd_states(); printf("ok\n"); return 0; }
    if (argc > 1) goto big_ones;
    static uint8_t first[LI_PARTS][DISK * 256 / 8];
    static uint8_t held[DISK * 512];
    what = "small volumes";
    for (nbuf = 9; nbuf <= 20; nbuf += 3, late = nbuf % 2u ? 24u : nbuf + 4u)
        for (int n = 0; n < 60; n++) {
            card(1200, 900);
            mixed(1 + n % 12, n * n / 3);
            CHECK(same() == LB_OK && build(0) == LB_OK);
            verify();
            CHECK(!m.left_out && !m.bad_folders && same() == LB_SAME);
        }
    what = "updates";
    one_spelling = 1;
    late = 0;
    for (nbuf = 9; nbuf <= 12; nbuf += 3, late = 24)
        for (int n = 0; n < 40; n++) {
            card(1200, 900);
            mixed(1 + (int)rnd(20), 300);
            CHECK(build(0) == LB_OK);
            for (int k = 0; k < 4; k++) {
                remember();
                change();
                CHECK(same() == LB_OK);
                tag_reads = 0;
                CHECK(build(0) == LB_OK);
                CHECK(tag_reads == to_read());
                verify();
                CHECK(same() == LB_SAME);
                uint32_t len[LI_PARTS];
                for (unsigned p = 0; p < LI_PARTS; p++) { len[p] = x.part[p].bytes; CHECK(len[p] <= sizeof first[p]); memcpy(first[p], part[p], len[p]); }
                tag_reads = 0;
                CHECK(build(1) == LB_OK && tag_reads == b.read);
                load();
                for (unsigned p = 0; p < LI_PARTS; p++) if (!(len[p] == x.part[p].bytes && !memcmp(first[p], part[p], len[p]))) { printf("part %u, case %d %d\n", p, n, k); CHECK(0); }
            }
            b.serial = 0;
        }
    one_spelling = 0;
    nbuf = 10;
    late = 24;                                   /* (as the player has it) */
    what = "readings";
    for (int n = 0; n < 60; n++) {
        static const uint32_t bufs[3] = { 9, 10, 24 };
        nbuf = bufs[n % 3];
        late = n % 2 ? 24 : 0;
        japanese = 1 + n % 10;
        card(1500, 1200);
        mixed(1 + (int)rnd(10), 1 + (int)rnd(400));
        CHECK(build(1) == LB_OK);
        verify();
        for (int k = 0; k < 2; k++) {            /* an update: a name's reading may be one that no file has any more */
            change();
            CHECK(build(0) == LB_OK);
            verify();
        }
        CHECK(build(1) == LB_OK);
        verify();
        b.serial = 0;
    }
    CHECK(readings_seen > 5000u && names_read > 500u);
    nbuf = 10;
    late = 24;
    japanese = 3;
    going_on(0);
    japanese = 0;
    what = "a change of each kind is seen";
    card(1200, 900);
    mixed(10, 100);
    CHECK(build(0) == LB_OK && same() == LB_SAME);
    files[50].size++; CHECK(same() == LB_OK); files[50].size--;
    files[50].time += 32; CHECK(same() == LB_OK); files[50].time -= 32;
    files[50].gone = 1; CHECK(same() == LB_OK); files[50].gone = 0;
    files[50].cluster++; CHECK(same() == LB_OK); files[50].cluster--;
    what = "a file comes or goes during the build";
    number();
    files[nfiles - 1].dir = song_file[nsong - 1]->dir;           /* in the last folder with songs */
    volume();
    CHECK(build(0) == LB_OK && same() == LB_SAME);
    for (int gone = 0; gone < 2; gone++) {
        files[nfiles - 1].gone = gone;
        opens = 0;
        appears_at = 11;                         /* the ten folders are counted, then the first is opened again */
        CHECK(build(0) == LB_EMOVED);
        appears_at = 0;
        files[nfiles - 1].gone = 0;
        CHECK(same() == LB_SAME);                /* the old copy counts */
    }
    what = "a change of each kind is seen";
    dirs[9].name[0] = 'X'; CHECK(same() == LB_OK); dirs[9].name[0] = 'd';
    CHECK(same() == LB_SAME);
    what = "folders that can't be read";
    dirs[3].bad = 1; dirs[5].bad = 2;
    CHECK(same() == LB_OK && build(0) == LB_OK);
    verify();
    CHECK(m.bad_folders && same() == LB_SAME);
    what = "deep folders";
    clear();
    for (int i = 0; i < 40; i++) { add_dir(i, "in"); strcpy(add_file(i + 1, "a.mp3")->t.text.title, "t"); }
    volume();
    CHECK(build(0) == LB_OK);
    verify();
    CHECK(m.folders == LI_DEPTH && m.left_folders == 1);
    what = "folders that hold one above them";   /* (w_open would stop at the name "again") */
    for (int n = 0; n < 60; n++) {
        card(1500, 1200);
        clear();
        for (int i = 1; i < 120; i++) { char s[16]; snprintf(s, sizeof s, "d%d", i); add_dir(rnd(3) ? i - 1 - (int)rnd(i < 20 ? (uint32_t)i : 20u) : (int)rnd((uint32_t)i), s); }
        for (int i = 0; i < 120; i++) strcpy(add_file((int)rnd(120), "a.mp3")->t.text.title, "t");
        volume();
        CHECK(build(1) == LB_OK);
        verify();
        uint32_t songs = m.songs, folders = m.folders, loops = 0;
        for (int i = 0; i < 120; i++) {
            if (rnd(4)) continue;
            int up = i;
            for (int k = (int)rnd(6); k && up; k--) up = dirs[up].parent;
            dirs[i].again = 1 + up;
            loops++;
        }
        CHECK(same() == LB_OK && build(0) == LB_OK);
        verify();
        CHECK(m.songs == songs && m.folders == folders && m.bad_folders == loops && same() == LB_SAME);
    }
    what = "too little room";
    for (uint32_t c = 2; c < 200; c += 3)
        for (uint32_t s = 1; s < 200; s = s * 2u + 5u) {
            card(c, s);
            tidy(30, 12, (int)(c & 1u));
            int r = build(0);
            CHECK(r == LB_OK || r == LB_EROOM);
            if (r) continue;
            verify();
        }
    what = "every song its own names";           /* more names than any sample of a tidy card */
    alike = 0;
    for (uint32_t c = 60; c < 400; c += 17) {
        card(c, c);
        tidy(900, 1, 1);
        for (int i = 0; i < nfiles; i++) { spoken(files[i].t.text.artist, 7000u + (uint32_t)i, 3); spoken(files[i].t.text.album, 9000u + (uint32_t)i, 3); }
        CHECK(build(0) == LB_OK);
        verify();
    }
    what = "a sample that misleads";             /* names whose hashes it leaves out, all but a few */
    unsigned second = 0;
    for (uint32_t c = 60; c < 400; c += 17) {
        card(c, c);
        tidy(900, 1, 1);
        uint32_t q = 50000;
        for (int i = 0; i < nfiles; i++) {
            char *a = files[i].t.text.artist;
            do spoken(a, q++, 3); while (!(nm_hash(NM_SEED, a) >> 32 & 1u));
            *files[i].t.text.album = 0;
        }
        CHECK(build(0) == LB_OK);
        verify();
        second += b.careful;
    }
    CHECK(second > 3);
    alike = 1;
    what = "more artists' entries than songs";   /* (M-203) */
    for (int n = 50; n <= 10000; n = n * 3 / 2 < 2000 ? n * 3 / 2 : n < 10000 ? 10000 : n + 1)
        for (int o = 0; o < 4; o++) {
            uint32_t size = n == 10000 ? LF_MIN : ((uint32_t)n + (uint32_t)n / 8u + 749u) / 750u * 1024u;
            uint32_t least = size - 1u - 2u * LF_COPY(size);
            card(LF_COPY(size), o & 1 ? least : n == 10000 ? 4u * least : 6000u);
            clear();
            for (int i = 0; i < n; i++) {
                char t[40];
                snprintf(t, sizeof t, "f%d.mp3", i);
                struct tags_lib *l = &add_file(0, t)->t.text;
                snprintf(l->title, 64, "t%d", i);
                snprintf(l->artist, 64, "artist %d", o & 2 ? i * 37 % 50 : i);
                snprintf(l->album_artist, 64, "band %d", o & 2 ? i * 41 % 60 : i);
                snprintf(l->album, 64, "al %d", i % 90);
            }
            volume();
            CHECK(build(0) == LB_OK);
            verify();
            CHECK(b.kinds[0] > m.songs && m.left_out <= (o & 1 && n < 10000 ? (uint32_t)n / 10u : 0u));
        }
    what = "the internal volume's size";
    card(128, 128);
    tidy(100, 12, 0);
    CHECK(build(0) == LB_OK);
    verify();
    printf("copies of 64 KB: %u of %d songs\n", m.songs, nsong);
    CHECK(m.songs > 380);
    what = "each access failing";
    card(1200, 900);
    mixed(6, 60);
    CHECK(build(0) == LB_OK);
    change();
    memcpy(held, disk, sizeof held);
    struct ix was = x;
    ops = 0;
    CHECK(build(0) == LB_OK);
    for (uint32_t f = 1, all = ops; f <= all; f++) {
        memcpy(disk, held, sizeof held);
        x = was;
        ops = 0;
        fail_at = f;
        int r = build(0);
        fail_at = 0;
        if (r == LB_OK) { verify(); continue; }  /* (the old copy couldn't be read: the tags were) */
        CHECK(r == LB_EIO && x.cur == was.cur && same() == LB_OK);
        CHECK(!memcmp(disk + was.cur * copy * 512u, held + was.cur * copy * 512u, copy * 512u));
    }
    what = "stopped everywhere";
    memcpy(disk, held, sizeof held);
    x = was;
    calls = 0;
    CHECK(build(0) == LB_OK);
    for (uint32_t f = 1, all = calls; f <= all; f++) {
        memcpy(disk, held, sizeof held);
        x = was;
        calls = 0;
        stop_at = f;
        CHECK(build(0) == LB_ESTOP && x.cur == was.cur);
    }
    stop_at = 0;
    x = was;
    calls = 0;
    CHECK(same() == LB_OK);
    calls = 0; stop_at = 1; CHECK(same() == LB_ESTOP); stop_at = 0;

    what = "going on, first build";
    going_on(1);
    what = "going on, update";
    going_on(0);
    bad_saves();
    puts("ok");
    return 0;

big_ones:;
    late = 24;
    static const struct { const char *name; int albums, each, one; } big[] = {
        { "5,000, a folder an album", 417, 12, 0 }, { "20,000, a folder an album", 1700, 12, 0 }, { "20,000, one folder in random order", 1700, 12, 1 },
        { "12,000, an album each", 12000, 1, 1 }, { "100,000, a folder an album", 8400, 12, 0 }, { "100,000, one folder in random order", 8400, 12, 1 } };
    for (unsigned i = argc > 2 ? 4 : 0; i < (argc > 2 ? 6u : 4u); i++) {
        what = big[i].name;
        alike = 0;
        tidy(big[i].albums, big[i].each, big[i].one);
        static const int most[] = { 5000, 20000, 20000, 12000, 100000, 100000 };
        if (nfiles > most[i]) nfiles = most[i];
        uint32_t size = ((uint32_t)nfiles + 749u) / 750u * 1024u;    /* (munix/libfile.h, without the room for more) */
        if (size < LF_MIN) size = LF_MIN;
        card(LF_COPY(size), size - 1u - 2u * LF_COPY(size));
        volume();
        nrd = nwr = srd = swr = 0;
        CHECK(build(0) == LB_OK);
        uint32_t a = nrd, c = srd, d = nwr, e = swr;
        verify();
        nrd = a; srd = c; nwr = d; swr = e;
        costs(big[i].name);
        CHECK(!m.left_out);
        nrd = nwr = srd = swr = tag_reads = 0;
        files[77].time += 32;
        CHECK(build(0) == LB_OK && tag_reads == 1);
        a = nrd; c = srd; d = nwr; e = swr;
        verify();
        printf("  one file changed: %u reads of %u sectors, %u writes of %u\n", a, c, d, e);
    }
    puts("ok");
    return 0;
}
#endif
