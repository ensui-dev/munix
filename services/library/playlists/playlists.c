/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library's playlists: see munix/playlists.h. */
#include "munix/collate.h"
#include "munix/fs.h"
#include "munix/libid.h"
#include "munix/libwalk.h"
#include "munix/m3u.h"
#include "munix/pager.h"
#include "munix/playlists.h"

#define BIG (4u << 20)                           /* bytes: no playlist */
#define TRY(x) do { int e_ = (x); if (e_) return e_; } while (0)

/* The builder's buffer, sectors 0-3: the reader's, but 2: the folders in order, and 3: the lists that wait; 4: a part being
   written; 5-8: this */
struct room { struct ix x; struct m3u m; };
_Static_assert(sizeof(struct room) <= 4u * 512u && LB_BUF_MIN >= 9u, "the builder's buffer");
struct job {
    struct lb *b;
    struct lib_reader q;                         /* of the copy that is being written */
    struct ix_s out;
    struct xs_io io;                             /* b->s: the folders with songs, by their names' hashes */
    uint32_t rows, most, at;                     /* at: where the lists wait to be put in order: the copy's end */
    uint64_t in;                                 /* the folder found last, and its number: */
    uint32_t num;
};
#define ALIKE 32u                                /* folders of one name: more are not looked through for a song */
static uint32_t *sector(struct lb *b, uint32_t i) { return b->buf + 128u * i; }
static int ix_err(int e) { return e == IX_OK ? LB_OK : e == IX_EFULL ? LB_EROOM : LB_EIO; }

/* ---- a song from its folder and its name, in a few reads: many albums have a "01.flac" */
static uint32_t be(const uint8_t *k) { return (uint32_t)k[0] << 24 | (uint32_t)k[1] << 16 | (uint32_t)k[2] << 8 | k[3]; }
static __attribute__((noinline)) int sort_folders(struct job *j)
{
    struct lb *b = j->b;
    uint32_t at = ix_part_sector(&b->w, LI_FOLDERS), last = b->m.songs;
    const struct li_folder *f = (const struct li_folder *)(const void *)b->buf;
    j->io = (struct xs_io){ b->x->io->rd, b->x->io->wr, 0, b->x->io->ctx };
    xs_begin(&b->s, &j->io, b->scratch, b->scratch + b->sort_area, b->sort_area, sector(b, 2), 7);
    for (uint32_t i = b->m.folders; i--; last = li_first(&f[i % 16u])) {         /* (from the end: a folder's songs go up to the next one's) */
        if ((i % 16u == 15u || i + 1u == b->m.folders) && b->x->io->rd(b->x->io->ctx, at + i / 16u, 1, b->buf)) return LB_EIO;
        const struct li_folder *o = &f[i % 16u];
        if (li_first(o) >= last) continue;       /* (no more of these than songs: they fit) */
        uint8_t key[XS_KEY] = { (uint8_t)(o->name >> 24), (uint8_t)(o->name >> 16), (uint8_t)(o->name >> 8), (uint8_t)o->name };
        __builtin_memcpy(key + 4, o->id, 8);
        if (xs_add(&b->s, key, i)) return LB_EIO;
    }
    return xs_end(&b->s) ? LB_EIO : LB_OK;
}

/* the song of that name in folder `num`; at: the first of all songs of that name in LI_BY_NAME. They are in the order of
   their numbers, and a folder's songs lie together. 1 = *song */
static int song_in(struct job *j, uint32_t num, uint32_t at, uint32_t name, uint32_t *song)
{
    struct li_folder f;
    struct li_named e;
    if (lq_get(&j->q, LI_FOLDERS, num, &f, sizeof f)) return LB_EIO;
    uint32_t first = li_first(&f), end = j->b->m.songs, lo = at, hi = end, step = 1;
    if (num + 1u < j->b->m.folders) {
        if (lq_get(&j->q, LI_FOLDERS, num + 1u, &f, sizeof f)) return LB_EIO;
        end = li_first(&f);
    }
    while (lo < hi) {                            /* the first one not before the folder's */
        uint32_t i = step && lo + step < hi ? lo + step - 1u : lo + (hi - lo) / 2u;
        if (lq_get(&j->q, LI_BY_NAME, i, &e, sizeof e)) return LB_EIO;
        if (e.name == name && e.num < first) { lo = i + 1u; step *= 2u; } else { hi = i; step = 0; }
    }
    if (lo >= j->b->m.songs) return 0;
    if (lq_get(&j->q, LI_BY_NAME, lo, &e, sizeof e)) return LB_EIO;
    *song = e.num;
    return e.name == name && e.num < end;
}

/* the song an entry means. 1 = *num, 0 = none here. own: the playlist's folder */
static __attribute__((noinline)) int song_of(struct job *j, const struct m3u_song *s, uint32_t own, uint32_t *num)
{
    struct xs *x = &j->b->s;
    const struct xs_ent *k;
    uint32_t at = LIB_NOROW, lo = 0, hi = x->n, like = 0, t;
    int e = lq_named(&j->q, s->name, &at, &t);
    if (e <= 0) return e ? LB_EIO : 0;
    if (s->in == j->in) return song_in(j, j->num, at, s->name, num);
    if (!s->folder) {                            /* the playlist's folder, or one above it */
        struct li_folder f;
        for (;; own = f.parent) {
            if (lq_get(&j->q, LI_FOLDERS, own, &f, sizeof f)) return LB_EIO;
            if ((f.id[0] | (uint64_t)f.id[1] << 32) == s->in) { j->in = s->in; j->num = own; return song_in(j, own, at, s->name, num); }
            if (!own) break;
        }
    } else while (lo < hi) {
        uint32_t i = (lo + hi) / 2u;
        if (!(k = xs_at(x, i))) return LB_EIO;
        if (be(k->key) < s->folder) lo = i + 1u; else hi = i;
    }
    for (hi = lo; hi < x->n; hi++) {
        uint32_t id[2];
        if (!(k = xs_at(x, hi))) return LB_EIO;
        if (s->folder && be(k->key) != s->folder) break;     /* (none named: A/B/../x, any may be it) */
        __builtin_memcpy(id, k->key + 4, 8);
        if ((id[0] | (uint64_t)id[1] << 32) == s->in) { j->in = s->in; j->num = k->num; return song_in(j, k->num, at, s->name, num); }
    }
    if (!s->folder || hi - lo > ALIKE) return 0;
    for (; lo < hi && like < 2u; lo++) {         /* a playlist from elsewhere */
        if (!(k = xs_at(x, lo))) return LB_EIO;
        if ((e = song_in(j, k->num, at, s->name, &t)) < 0) return e;
        if (e) { like++; *num = t; }
    }
    return like == 1u;
}

/* the entries of the file that `rd` reads */
static __attribute__((noinline)) int entries(struct job *j, struct m3u *m, uint32_t own, struct li_list *l)
{
    int r;
    m->at = 0;
    while ((r = m3u_next(m)) > 0) {
        struct m3u_song s;
        uint32_t num;
        int is = 0;
        for (int plain = 1; r == M3U_ENTRY && !is && plain >= 0; plain--)
            if (m3u_song(m, plain, &s) && (is = song_of(j, &s, own, &num)) < 0) return is;
        if (!is || j->rows == j->most) { l->missing++; continue; }
        TRY(ix_err(ix_put(&j->out, &num, 4)));
        j->rows++;
        l->n++;
    }
    return LB_OK;                                /* (a file that can't be read to its end: what came before) */
}

/* the way down to folder i, for the paths in its playlists */
static int way(struct job *j, struct m3u *m, struct li_folder f)
{
    m->depth = li_depth(&f);
    for (uint32_t d = m->depth;; d--) {
        m->base[d] = f.id[0] | (uint64_t)f.id[1] << 32;
        if (!d) return LB_OK;
        if (lq_get(&j->q, LI_FOLDERS, f.parent, &f, sizeof f)) return LB_EIO;
    }
}

static void name_of(char to[64], const char *file)
{
    uint32_t n = 0, dot = 0;
    for (; file[n]; n++) if (file[n] == '.') dot = n;
    if (dot < 64u) { __builtin_memcpy(to, file, dot); return; }  /* (the rest is zero) */
    n = fs_utf8_fit(file, 60u);
    __builtin_memcpy(to, file, n);
    __builtin_memcpy(to + n, "\xE2\x80\xA6", 3);
}

static __attribute__((noinline)) int read_all(struct job *j, struct room *o, int (*file)(void *, const struct lb_ent *))
{
    struct lb *b = j->b;
    void *ctx = b->walk->ctx;
    for (uint32_t i = 0; i < b->m.folders; i++) {
        struct li_folder f;
        struct lb_ent t = { 0 };
        if (lq_get(&j->q, LI_FOLDERS, i, &f, sizeof f)) return LB_EIO;
        if (!(f.run & LI_HAS_LISTS)) continue;
        TRY(way(j, &o->m, f));
        int r = b->walk->open(ctx, &f);
        while (!r && (r = b->walk->next(ctx, &t)) > 0) {
            r = 0;
            if (!t.list) { t = (struct lb_ent){ 0 }; continue; }
            struct li_list l = { .first = j->rows };
            uint64_t id = lib_song_id(o->m.base[o->m.depth], pg_name_hash(t.name));
            l.id[0] = (uint32_t)id;
            l.id[1] = (uint32_t)(id >> 32);
            name_of(l.name, t.name);
            if (b->m.lists == LI_LISTS_MAX || t.size > BIG || file(ctx, &t)) { b->m.left_lists++; continue; }
            o->m.size = t.size;
            TRY(entries(j, &o->m, i, &l));
            uint32_t *p = sector(b, 3), k = b->m.lists++ % 4u;       /* (the reader has no texts to read here) */
            __builtin_memcpy(p + 32u * k, &l, sizeof l);
            if (b->x->io->wr(b->x->io->ctx, j->at + (b->m.lists - 1u) / 4u, 1, p)) return LB_EIO;
            t = (struct lb_ent){ 0 };
        }
        if (r == LB_WALK_STOP) return LB_ESTOP;
    }
    return LB_OK;
}

static int waiting(struct job *j, uint32_t i, struct li_list *l)
{
    const struct ix_io *io = j->b->x->io;
    uint32_t *p = sector(j->b, 3);
    if (io->rd(io->ctx, j->at + i / 4u, 1, p)) return LB_EIO;
    __builtin_memcpy(l, p + 32u * (i % 4u), sizeof *l);
    return LB_OK;
}
/* in the order of their names: each to its place among those before it */
static __attribute__((noinline)) int in_order(struct job *j, uint16_t *order)
{
    struct lb *b = j->b;
    for (uint32_t i = 0; i < b->m.lists; i++) {
        struct li_list l, o;
        uint32_t lo = 0, hi = i;
        TRY(waiting(j, i, &l));
        while (lo < hi) {
            uint32_t k = (lo + hi) / 2u;
            TRY(waiting(j, order[k], &o));
            if (col_cmp(o.name, l.name) <= 0) lo = k + 1u; else hi = k;
        }
        for (uint32_t k = i; k > lo; k--) order[k] = order[k - 1u];
        order[lo] = (uint16_t)i;
    }
    return LB_OK;
}

int playlists_build(struct lb *b, int (*file)(void *ctx, const struct lb_ent *e),
                    int (*read)(void *ctx, uint32_t off, void *dst, uint32_t n))
{
    struct room *o = (struct room *)(void *)sector(b, 5);
    struct job j = { .b = b, .q = { .x = &o->x, .buf = b->buf }, .in = 0 };
    uint32_t left = b->x->copy - b->w.next, keep = 2u * (LI_LISTS_MAX / 4u) + 3u;    /* the lists twice, and what the builder still writes */
    b->m.lists = b->m.left_lists = 0;
    if (left <= keep) return LB_OK;
    TRY(sort_folders(&j));
    o->x = *b->x;
    o->x.cur = b->w.to;
    __builtin_memcpy(o->x.part, b->w.part, sizeof o->x.part);
    __builtin_memcpy(o->x.meta, &b->m, sizeof o->x.meta);
    o->m.rd = read;
    o->m.ctx = b->walk->ctx;
    left -= keep;
    j.most = left > (1u << 24) ? 1u << 31 : left * 128u;
    TRY(ix_err(ix_part_open(&j.out, &b->w, LI_LIST_SONGS, left, sector(b, 4))));
    j.at = ix_part_sector(&b->w, LI_LIST_SONGS) + left + keep - LI_LISTS_MAX / 4u;
    TRY(read_all(&j, o, file));
    TRY(ix_err(ix_part_close(&j.out)));
    uint16_t *order = (uint16_t *)(void *)sector(b, 0);
    TRY(in_order(&j, order));
    TRY(ix_err(ix_part_open(&j.out, &b->w, LI_LISTS, b->m.lists / 4u + 1u, sector(b, 4))));
    for (uint32_t i = 0; i < b->m.lists; i++) {
        struct li_list l;
        TRY(waiting(&j, order[i], &l));
        TRY(ix_err(ix_put(&j.out, &l, sizeof l)));
    }
    return ix_err(ix_part_close(&j.out));
}

/* ---- as lists of the library */
static int build(struct lb *b) { return playlists_build(b, lw_file, lw_read); }
static int one(struct lib_reader *q, uint32_t num, struct li_list *l)
{
    return num >= lq_meta(q)->lists ? LQ_EINVAL : lq_get(q, LI_LISTS, num, l, sizeof *l);
}
static int songs(struct lib_reader *q, uint32_t num, uint32_t *first, uint32_t *n)
{
    struct li_list l;
    TRY(one(q, num, &l));
    if (l.first > q->x->part[LI_LIST_SONGS].bytes / 4u || l.n > q->x->part[LI_LIST_SONGS].bytes / 4u - l.first) return LQ_EIO;
    *first = l.first;
    *n = l.n;
    return LQ_OK;
}
static int row(struct lib_reader *q, uint32_t num, struct lib_row *r)
{
    struct li_list l;
    TRY(one(q, num, &l));
    r->id[0] = l.id[0];
    r->id[1] = l.id[1];
    r->num = num;
    r->songs = l.n;
    r->kind = LIB_R_PLAYLIST;
    __builtin_memcpy(r->text, l.name, sizeof r->text);
    r->text[sizeof r->text - 1u] = 0;
    return LQ_OK;
}
static int find(struct lib_reader *q, const uint32_t id[2], uint32_t *at)
{
    struct li_list l;
    *at = LIB_NOROW;
    for (uint32_t i = 0; i < lq_meta(q)->lists; i++) {
        TRY(one(q, i, &l));
        if (l.id[0] == id[0] && l.id[1] == id[1]) { *at = i; break; }
    }
    return LQ_OK;
}
const struct lq_lists playlists = { build, songs, row, find };
