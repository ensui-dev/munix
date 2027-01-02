/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library's index, built: see munix/libbuild.h. The steps of lb_build:
 *   count   every folder once; the folders' part
 *   songs   the files again, with their tags: records, titles, and an entry for each name met (munix/names.h). The file
 *           names' first letters, the entries and the numbers of each song's entries go to the scratch space
 *   names   artists, genres, albums, each put in order: the names' parts; the final number of each entry
 *   finals  the records once more, now with the names' final numbers
 *   orders  by title, album (which also tells whose album it is), artist and genre
 *   lists   the playlists, if there is someone for them (lb.lists)
 * The state is saved while the songs are read, before the finals and after them. (Stopped in the finals: from the start.)
 * Buffers: the first `S` sectors sort; the last three, and between sorts all but the first, belong to the steps.
 */
#include "munix/crc32.h"
#include "munix/fs.h"
#include "munix/libbuild.h"
#include "munix/libid.h"
#include "munix/pager.h"

struct ent { uint32_t h[2], text, link; };        /* a name as met; text: place, bits 24-31 kind; link: an album's artist's entry */
struct refs { uint32_t ent[3], zero; };           /* a song's entries by kind, or NM_NONE */
_Static_assert(sizeof(struct ent) == 16 && sizeof(struct refs) == 16, "32 to a sector");
enum { ARTIST = 0, ALBUM, GENRE, TITLES };         /* what is put in order */
#define NAME_BYTES 66u                  /* a name's in the parts to come: li_name twice, LI_SHOWN */
#define SONG_BYTES 40u                  /* a song's: four orders, two li_run, li_named */
#define REST_BYTES (17u * 512u + 12u * 32u + 2u * 8u + 608u)      /* rounding, end marks, letters */
#define VARIOUS "Various artists"

static uint32_t *sector(struct lb *b, uint32_t i) { return b->buf + 128u * i; }
static uint32_t extra(const struct lb *b) { return b->nbuf - 3u; }       /* the first sector no sort uses */

static int ix_err(int e) { return e == IX_OK ? LB_OK : e == IX_EFULL ? LB_EROOM : LB_EIO; }

/* element i (size bytes each, a power of two) of a run of them that begins at sector `at`; r: which of the four
   remembered buffers, in sector `bufn`. NULL: b->err is set */
static const void *get(struct lb *b, unsigned r, uint32_t bufn, uint32_t at, uint32_t i, uint32_t size)
{
    uint32_t s = at + i * size / 512u;
    if (b->have[r] != s + 1u) {
        b->have[r] = 0;
        if (b->x->io->rd(b->x->io->ctx, s, 1, sector(b, bufn))) { b->err = LB_EIO; return 0; }
        b->have[r] = s + 1u;
    }
    return (const uint8_t *)sector(b, bufn) + i * size % 512u;
}
/* a part's buffer behind those with a number of their own: k = 0 or 1, WIDE sectors, if there is room */
#define WIDE XS_WIDE
static void wide(struct lb *b, struct ix_s *s, uint32_t k)
{
    uint32_t at = LB_BUF_MIN + k * WIDE;
    if (b->nbuf >= at + WIDE) ix_wide(s, sector(b, at), WIDE);
}
static void forget(struct lb *b) { __builtin_memset(b->have, 0, sizeof b->have); }

static int text_at(struct lb *b, unsigned r, uint32_t bufn, uint32_t place, char to[TAGS_LIB_TEXT])
{
    uint32_t at = ix_part_sector(&b->w, LI_TEXTS), off = (place & LR_TITLE_MAX) * 4u;
    for (uint32_t i = 0; i < TAGS_LIB_TEXT; i += 4u) {
        const char *p = get(b, r, bufn, at, off / 4u + i / 4u, 4);
        if (!p) return b->err;
        __builtin_memcpy(to + i, p, 4);
        if (!p[0] || !p[1] || !p[2] || !p[3]) return LB_OK;
    }
    to[TAGS_LIB_TEXT - 1u] = 0;
    return LB_OK;
}

/* the text a name goes by where names are put in order: its reading, if it has one (1), or itself (0). < 0: b->err */
static int sort_text(struct lb *b, unsigned r, uint32_t bufn, uint32_t place, char to[TAGS_LIB_TEXT])
{
    char s[TAGS_LIB_TEXT];
    if (text_at(b, r, bufn, place, to)) return b->err;
    place = (place & LR_TITLE_MAX) + lr_strlen(to) / 4u + 1u;
    if (place >= b->w.part[LI_TEXTS].bytes / 4u) return 0;
    const char *p = get(b, r, bufn, ix_part_sector(&b->w, LI_TEXTS), place, 4);
    if (!p) return b->err;
    if (*p != LI_READING) return 0;
    if (text_at(b, r, bufn, place, s)) return b->err;
    __builtin_memcpy(to, s + 1, TAGS_LIB_TEXT - 1u);
    return 1;
}

/* ---- scratch runs written front to back (the parts have ix_s) */
struct run { uint32_t at, n, *buf; };
static int run_put(struct lb *b, struct run *r, const void *d, uint32_t size)
{
    __builtin_memcpy((uint8_t *)r->buf + r->n * size % 512u, d, size);
    r->n++;
    if (r->n * size % 512u) return LB_OK;
    return b->x->io->wr(b->x->io->ctx, r->at + r->n * size / 512u - 1u, 1, r->buf) ? LB_EIO : LB_OK;
}
static int run_end(struct lb *b, struct run *r, uint32_t size)
{
    if (r->n * size % 512u == 0) return LB_OK;
    return b->x->io->wr(b->x->io->ctx, r->at + r->n * size / 512u, 1, r->buf) ? LB_EIO : LB_OK;
}

/* ---- folders */
static uint64_t sig_step(uint64_t h, const struct lb_ent *e, uint32_t name)
{
    uint32_t v[4] = { name, e->size, e->time, e->cluster };
    h = lib_id_byte(h, e->dir ? 'D' : 'F');
    for (unsigned i = 0; i < 16u; i++) h = lib_id_byte(h, (uint8_t)(v[i / 4u] >> 8u * (i % 4u)));
    return h;
}

static int step(struct lb *b, struct lb_ent *e)
{
    __builtin_memset(e, 0, sizeof *e);
    return b->walk->next(b->walk->ctx, e);
}

static int same(struct lb *b)
{
    struct ix *x = b->x;
    const struct li_meta *m = (const struct li_meta *)(const void *)x->meta;
    if (x->cur < 0 || m->serial != b->serial || m->sectors != b->sectors) return LB_OK;
    uint32_t have = 0;
    for (uint32_t i = 0; i < m->folders; i++) {
        struct li_folder f;
        struct lb_ent e;
        uint64_t h = LIB_ROOT_ID;
        if (ix_read(x, LI_FOLDERS, i * sizeof f, &f, sizeof f, b->buf, &have)) return LB_OK;
        int r = b->walk->open(b->walk->ctx, &f);
        if (!r) while ((r = step(b, &e)) > 0) h = sig_step(h, &e, pg_name_hash(e.name));
        if (r == LB_WALK_STOP) return LB_ESTOP;
        if (r) h = lib_id_byte(h, 'B');
        if (f.sig[0] != (uint32_t)h || f.sig[1] != (uint32_t)(h >> 32)) return LB_OK;
    }
    return LB_SAME;
}

/* folder i of those found so far: its sector is written once it is full */
static const struct li_folder *found(struct lb *b, const struct run *q, uint32_t i)
{
    return i / 16u == q->n / 16u ? (const struct li_folder *)(const void *)q->buf + i % 16u : get(b, 0, 2, q->at, i, sizeof(struct li_folder));
}
/* 1: the folder at `cluster` is f or one that f lies in, on a damaged volume: gone into, it would bring all its songs
   again, LI_DEPTH times. < 0: b->err */
static int inside(struct lb *b, const struct run *q, const struct li_folder *f, uint32_t cluster)
{
    if (!cluster) return 1;                      /* (the top folder) */
    while (f->cluster != cluster) {
        if (li_depth(f) < 2u) return 0;
        if (!(f = found(b, q, f->parent))) return b->err;
    }
    return 1;
}

static __attribute__((noinline)) int count(struct lb *b, uint32_t *queued)
{
    struct ix_s out;
    struct run q = { b->scratch, 0, sector(b, 1) };
    uint32_t songs = 0, cap = b->scratch_n > 4095u ? 65535u : b->scratch_n * 16u;
    struct li_folder f = { .id = { (uint32_t)LIB_ROOT_ID, (uint32_t)(LIB_ROOT_ID >> 32) } }, g;
    int e = ix_err(ix_part_open(&out, &b->w, LI_FOLDERS, 0, sector(b, 0)));
    if (!e && !cap) e = LB_EROOM;
    if (!e) e = run_put(b, &q, &f, sizeof f);
    for (uint32_t i = 0; !e && i < q.n; i++) {
        const struct li_folder *p = found(b, &q, i);
        if (!p) return b->err;
        f = *p;
        uint32_t first = songs < LI_FIRST_MAX ? songs : LI_FIRST_MAX;
        f.first = (uint16_t)first;
        f.run |= first >> 16 << 26;
        uint64_t h = LIB_ROOT_ID, id = f.id[0] | (uint64_t)f.id[1] << 32;
        struct lb_ent t;
        int r = b->walk->open(b->walk->ctx, &f);
        while (!r && (r = step(b, &t)) > 0) {
            uint32_t name = pg_name_hash(t.name);
            h = sig_step(h, &t, name);
            r = 0;
            if (t.list) { f.run |= LI_HAS_LISTS; continue; }
            if (!t.dir) { b->read = ++songs; continue; }
            if (li_depth(&f) + 1u >= LI_DEPTH || q.n >= cap) { b->m.left_folders++; continue; }
            if ((e = inside(b, &q, &f, t.cluster)) < 0) return e;
            if (e) { b->m.bad_folders++; e = 0; continue; }
            uint64_t c = lib_folder_id(id, name);
            g = (struct li_folder){ .id = { (uint32_t)c, (uint32_t)(c >> 32) }, .name = name, .cluster = t.cluster,
                                    .run = (t.run <= 0xFFFFFu ? t.run : 0) | (li_depth(&f) + 1u) << 20, .parent = (uint16_t)i };
            if ((e = run_put(b, &q, &g, sizeof g)) != LB_OK) return e;
        }
        if (r == LB_WALK_STOP) return LB_ESTOP;
        if (r) { h = lib_id_byte(h, 'B'); b->m.bad_folders++; }
        f.sig[0] = (uint32_t)h;
        f.sig[1] = (uint32_t)(h >> 32);
        e = ix_err(ix_put(&out, &f, sizeof f));
    }
    if (e) return e;
    b->m.folders = q.n;
    *queued = q.n / 16u + 1u;
    b->read = 0;                                 /* (first: the two are equal only while the lists are sorted) */
    b->to_read = songs;
    b->total = songs;
    if (b->most && songs > b->most) return LB_ESMALL;
    return ix_err(ix_part_close(&out));
}

/* ---- a song from the current copy, if its file is the same */
struct old {
    uint32_t folder, first, end, have[2];        /* the folder in the current copy: its songs; none: first = end */
    uint16_t artist, album, genre;               /* whose texts are in lb.tag, from the song before */
    uint8_t valid;
};
static int old_text(struct lb *b, struct old *o, uint32_t place, char to[TAGS_LIB_TEXT])
{
    uint32_t off = (place & LR_TITLE_MAX) * 4u, all = b->x->part[LI_TEXTS].bytes;
    uint32_t n = off >= all ? 0 : all - off < TAGS_LIB_TEXT ? all - off : TAGS_LIB_TEXT;
    if (!n || ix_read(b->x, LI_TEXTS, off, to, n, sector(b, 6), &o->have[1])) return 0;
    to[n - 1u] = 0;
    return 1;
}
/* and its reading, or none */
static int old_both(struct lb *b, struct old *o, uint32_t place, char *to, char *reading)
{
    *reading = 0;
    if (!old_text(b, o, place, to)) return 0;
    place = (place & LR_TITLE_MAX) + lr_strlen(to) / 4u + 1u;
    if (place >= b->x->part[LI_TEXTS].bytes / 4u) return 1;
    if (ix_read(b->x, LI_TEXTS, place * 4u, reading, 4, sector(b, 6), &o->have[1])) return 0;
    if (*reading != LI_READING) { *reading = 0; return 1; }
    char s[TAGS_LIB_TEXT];
    if (!old_text(b, o, place, s)) { *reading = 0; return 0; }
    __builtin_memcpy(reading, s + 1, TAGS_SORT_TEXT);
    reading[TAGS_SORT_TEXT - 1u] = 0;
    return 1;
}
static int old_name(struct lb *b, struct old *o, unsigned part, uint32_t n, struct li_name *to, char *text, char *reading)
{
    return !ix_read(b->x, part, n * sizeof *to, to, sizeof *to, sector(b, 7), &o->have[0]) &&
           (reading ? old_both(b, o, to->text, text, reading) : old_text(b, o, to->text, text));
}
static int old_folder(struct lb *b, uint32_t i, struct li_folder f[2])
{
    const struct li_meta *m = (const struct li_meta *)(const void *)b->x->meta;
    uint32_t have = 0;
    f[1].first = (uint16_t)m->songs;
    f[1].run = m->songs >> 16 << 26;
    return !ix_read(b->x, LI_FOLDERS, i * sizeof *f, f, i + 1u < m->folders ? sizeof f[0] * 2u : sizeof f[0], sector(b, 7), &have);
}
static __attribute__((noinline)) void old_find(struct lb *b, struct old *o, const uint32_t id[2])
{
    const struct li_meta *m = (const struct li_meta *)(const void *)b->x->meta;
    o->first = o->end = o->have[0] = 0;
    for (uint32_t n = 0, i = o->folder; n < m->folders; n++, i++) {
        struct li_folder f[2];
        if (i >= m->folders) i = 0;
        uint32_t s = i * sizeof f[0] / 512u;
        /* (a sector at a time, not a folder) */
        if (o->have[0] != s + 1u) {
            uint32_t h = 0;
            o->have[0] = 0;
            if (ix_read(b->x, LI_FOLDERS, s * 512u, f, 4, sector(b, 7), &h)) return;
            o->have[0] = s + 1u;
        }
        const struct li_folder *p = (const struct li_folder *)(const void *)sector(b, 7) + i % 16u;
        if (p->id[0] != id[0] || p->id[1] != id[1]) continue;
        o->have[0] = 0;
        o->folder = i + 1u;                      /* the next one is most likely the next asked for */
        if (!old_folder(b, i, f)) return;
        uint32_t songs = m->songs;
        o->first = li_first(&f[0]) < songs ? li_first(&f[0]) : songs;
        o->end = li_first(&f[1]) < songs ? li_first(&f[1]) : songs;
        if (o->first > o->end) o->first = o->end;
        return;
    }
    o->have[0] = 0;
}
static __attribute__((noinline)) int old_song(struct lb *b, struct old *o, const struct lb_ent *e, uint32_t name)
{
    const struct li_meta *m = (const struct li_meta *)(const void *)b->x->meta;
    struct lb_tags *t = &b->tag;
    struct lib_rec r;
    struct lib_song s;
    struct li_name n;
    uint32_t i = o->first;
    for (;; i++) {
        if (i >= o->end || ix_read(b->x, LI_SONGS, i * sizeof r, &r, sizeof r, sector(b, 5), &b->have[1])) return 0;
        if (r.name == name) break;
    }
    if (i == o->first) o->first++;               /* (the same order as last time: found at once) */
    if (r.size != e->size || (r.time ^ e->time) > LR_SOUND) return 0;
    if (!o->valid) __builtin_memset(t, 0, sizeof *t);
    int as = o->valid && r.artist == o->artist, al = o->valid && r.album == o->album, ge = o->valid && r.genre == o->genre;
    o->valid = 0;
    lr_unpack(&r, &s);
    char (*by)[TAGS_SORT_TEXT] = t->text.sort;
    if (!old_both(b, o, s.title, t->text.title, by[0])) return 0;
    if (!as) *t->text.artist = *by[1] = 0;
    if (!as && r.artist != LR_NONE && (r.artist >= m->artists || !old_name(b, o, LI_ARTISTS, r.artist, &n, t->text.artist, by[1]))) return 0;
    if (!ge) *t->text.genre = 0;
    if (!ge && r.genre != LR_NONE && (r.genre >= m->genres || !old_name(b, o, LI_GENRES, r.genre, &n, t->text.genre, 0))) return 0;
    if (!al) *t->text.album = *t->text.album_artist = *by[2] = *by[3] = 0;
    if (!al && r.album != LR_NONE) {
        if (r.album >= m->albums || !old_name(b, o, LI_ALBUMS, r.album, &n, t->text.album, by[2])) return 0;
        if ((n.text & LI_TAGGED) && (n.link >= m->artists || !old_name(b, o, LI_ARTISTS, n.link, &n, t->text.album_artist, by[3]))) return 0;
    }
    t->text.disc = s.disc;
    t->track = s.track;
    t->year = s.year;
    t->len_s = r.len_s;
    t->sound = r.time & LR_SOUND;
    o->artist = r.artist;
    o->album = r.album;
    o->genre = r.genre;
    o->valid = 1;
    return 1;
}

/* ---- songs */
static uint32_t final_at(const struct lb *b, uint32_t ents);
struct songs { struct ix_s rec, text; struct run file, ents, refs; uint32_t n; };

/* where everything goes: worked out from the count and the card's room alone, so the same again when a saved state goes on */
static int layout(struct lb *b, struct songs *o)
{
    uint32_t rest, total = b->total;
    int e;
    __builtin_memset(o, 0, sizeof *o);
    /* the scratch space: two sort areas, the file names' letters and the entries' numbers for `cap` songs, the
       rest for the names */
    uint32_t all = b->save_at ? b->save_at - b->scratch : b->scratch_n;
    b->cap = total < LI_FIRST_MAX ? total : LI_FIRST_MAX - 1u;
    while (b->cap && (2u * xs_sectors(b->cap + 1u) + (b->cap + 31u) / 32u * 2u) > all * 2u / 3u) b->cap -= (b->cap + 63u) / 64u;
    b->sort_area = xs_sectors(b->cap + 1u);
    b->letters_at = b->scratch + 2u * b->sort_area;
    b->refs_at = b->letters_at + (b->cap + 31u) / 32u;
    b->ents_at = b->refs_at + (b->cap + 31u) / 32u;
    if (b->ents_at + 8u > b->scratch + all) return LB_EROOM;
    rest = b->scratch + all - b->ents_at;
    uint32_t fin = rest / 9u + 1u;               /* 2 bytes for each entry of 16 */
    b->fin_at = b->ents_at + rest - fin;
    b->ents_cap = (rest - fin) * 32u;
    if (b->ents_cap > fin * 256u) b->ents_cap = fin * 256u;
    if ((e = ix_err(ix_part_open(&o->rec, &b->w, LI_SONGS, (b->cap + 15u) / 16u + 1u, sector(b, 0)))) != LB_OK ||
        (e = ix_err(ix_part_open(&o->text, &b->w, LI_TEXTS, 0, sector(b, 1)))) != LB_OK) return e;
    o->file = (struct run){ b->letters_at, 0, sector(b, 2) };
    o->ents = (struct run){ b->ents_at, 0, sector(b, 3) };
    o->refs = (struct run){ b->refs_at, 0, sector(b, 8) };
    return LB_OK;
}

/* ---- the state on the card: two places used in turn, each a header, lb from `w` on, struct songs, and the songs'
   five half full sectors */
#define SAVE_MAGIC (0x3356534Du + IX_VERSION)    /* "MSV3": with every change of what is saved, another; an index of
                                                    another version isn't known, nor what was saved for it */
enum { AT_SONGS = 1, AT_ORDERS };                /* going on: with the songs (or behind the last); after the finals */
struct save { uint32_t magic, serial, seq, no, phase, size, crc, folders, folder_crc, own; };
#define LB_SIZE ((uint32_t)(sizeof(struct lb) - __builtin_offsetof(struct lb, w)))
#define HALF 5u
#define SAVE_BYTES (LB_SIZE + (uint32_t)sizeof(struct songs))
#define SAVE_SECTORS (1u + (SAVE_BYTES + 511u) / 512u + HALF)

static uint32_t *half(struct lb *b, uint32_t i) { return sector(b, i < 4u ? i : 8u); }
/* piece i (a sector) of what is saved, to or from the buffer p */
static void piece(struct lb *b, struct songs *o, uint32_t i, uint8_t *p, int load)
{
    for (uint32_t k = 0, off = i * 512u; k < 512u; ) {
        uint32_t in = off + k, n;
        uint8_t *m;
        if (in < LB_SIZE) { m = (uint8_t *)&b->w + in; n = LB_SIZE - in; }
        else if (in < SAVE_BYTES) { m = (uint8_t *)o + (in - LB_SIZE); n = SAVE_BYTES - in; }
        else { if (!load) __builtin_memset(p + k, 0, 512u - k); return; }
        if (n > 512u - k) n = 512u - k;
        if (load) __builtin_memcpy(m, p + k, n);
        else __builtin_memcpy(p + k, m, n);
        k += n;
    }
}
/* uses the buffer's sector 7 */
static int save(struct lb *b, struct songs *o, uint32_t phase)
{
    if (!b->save_at) return LB_OK;
    const struct ix_io *d = b->x->io;
    uint32_t at = b->save_at + (++b->saves & 1u) * SAVE_SECTORS, *p = sector(b, 7), crc = 0, n = SAVE_SECTORS - 1u - HALF;
    struct save h = { SAVE_MAGIC, b->serial, b->x->max_seq, b->saves, phase, SAVE_BYTES, 0, b->w.part[LI_FOLDERS].bytes,
                      b->w.part[LI_FOLDERS].crc, 0 };
    for (uint32_t i = 0; i < n + HALF; i++) {
        const uint32_t *q = i < n ? p : half(b, i - n);
        if (i < n) piece(b, o, i, (uint8_t *)p, 0);
        crc = munix_crc32(crc, q, 512u);
        if (d->wr(d->ctx, at + 1u + i, 1, q)) return LB_EIO;
    }
    h.crc = crc;
    h.own = munix_crc32(0, &h, sizeof h - 4u);
    __builtin_memset(p, 0, 512);
    __builtin_memcpy(p, &h, sizeof h);
    return d->wr(d->ctx, at, 1, p) ? LB_EIO : LB_OK;
}
/* nothing saved counts any more */
static int unsave(struct lb *b)
{
    __builtin_memset(sector(b, 7), 0, 512);
    for (uint32_t i = 0; b->save_at && i < 2u; i++)
        if (b->x->io->wr(b->x->io->ctx, b->save_at + i * SAVE_SECTORS, 1, sector(b, 7))) return LB_EIO;
    return LB_OK;
}
static int head_of(struct lb *b, uint32_t i, struct save *h)
{
    if (b->x->io->rd(b->x->io->ctx, b->save_at + i * SAVE_SECTORS, 1, sector(b, 7))) return 0;
    __builtin_memcpy(h, sector(b, 7), sizeof *h);
    return h->magic == SAVE_MAGIC && h->own == munix_crc32(0, h, sizeof *h - 4u) && h->serial == b->serial &&
           h->seq == b->x->max_seq && h->size == SAVE_BYTES && h->no && (h->no & 1u) == i;
}
/* Is a saved state one to go on from (M-124)? Where things lie, in RAM and on the card, is never taken from it: that is worked
   out as at the start, from the count just made (c). Only what tells how far the work was, and its results so far, come from
   the file, and each is checked. 0: it doesn't fit */
struct now { struct ix_w w; struct li_meta m; uint32_t total; };
/* one of them in the buffer's sector i, not on the stack: nobody uses 5 and 6 before the next song */
_Static_assert(sizeof(struct now) <= 512u, "a sector");
static struct now *kept(struct lb *b, uint32_t i)
{
    struct now *c = (struct now *)(void *)sector(b, i);
    c->w = b->w;
    c->m = b->m;
    c->total = b->total;
    return c;
}
static uint32_t sectors_of(const struct ix_part *p) { return p->bytes / 512u + (p->bytes % 512u != 0); }
static __attribute__((noinline)) int far_as(struct lb *b, struct songs *o, const struct now *c, uint32_t phase)
{
    const struct now *t = kept(b, 5);
    const struct li_meta *m = &t->m;
    const struct songs then = *o, *was = &then;
    b->careful = 0;
    b->total = c->total;
    b->m = c->m;
    if (b->nsample > 32u || b->thin > 31u) return 0;
    if (phase == AT_SONGS) {
        b->w = c->w;
        __builtin_memset(b->letter, 0xFF, sizeof b->letter);
        if (layout(b, o)) return 0;
        uint32_t n = was->n, room = o->text.end - b->w.part[LI_TEXTS].at;
        if (n > b->cap || was->rec.bytes != n * sizeof(struct lib_rec) || was->file.n != n || was->refs.n != n || !was->ents.n ||
            was->ents.n > b->ents_cap || was->text.bytes % 4u || was->text.bytes / 512u >= room) return 0;
        o->n = o->file.n = o->refs.n = n;
        o->ents.n = was->ents.n;
        o->rec.bytes = was->rec.bytes;
        o->rec.crc = was->rec.crc;
        o->text.bytes = was->text.bytes;
        o->text.crc = was->text.crc;
        return 1;
    }
    if (phase != AT_ORDERS) return 0;
    struct ix_part *p = b->w.part;
    const uint32_t first = c->w.part[LI_FOLDERS].at, next = b->w.next, copy = b->x->copy;
    if (next < first || next > copy) return 0;
    for (unsigned i = 0; i < IX_PARTS; i++)
        if (p[i].at ? p[i].at < first || p[i].at > next || sectors_of(&p[i]) > next - p[i].at : p[i].bytes) return 0;
    if (p[LI_FOLDERS].at != first || p[LI_FOLDERS].bytes != c->w.part[LI_FOLDERS].bytes || m->songs > c->total ||
        p[LI_SONGS].bytes != m->songs * sizeof(struct lib_rec) || p[LI_BY_TITLE].bytes != m->songs * 4u) return 0;
    const uint32_t names[3] = { m->artists, m->albums, m->genres };
    for (unsigned k = 0; k < 3; k++)
        if (names[k] > NM_MAX || p[LI_NAMES + k].bytes != (names[k] + 2u) * sizeof(struct li_name)) return 0;
    /* the areas of the sorts: layout() opens the first parts for it, and then those saved count again */
    b->w = c->w;
    if (layout(b, o)) return 0;
    b->w = t->w;
    b->w.x = b->x;
    b->w.to = c->w.to;
    if (m->songs > b->cap) return 0;
    b->m.songs = m->songs;
    b->m.left_out = c->total - m->songs;
    b->m.artists = m->artists;
    b->m.albums = m->albums;
    b->m.genres = m->genres;
    b->m.various = m->various;
    o->n = m->songs;                             /* (the letters' rows are taken as they are: numbers for a reader, who looks) */
    return 1;
}

/* the state saved last, if it belongs to the folders just counted: its phase, else 0 (then lb is as it was) */
static __attribute__((noinline)) uint32_t load(struct lb *b, struct songs *o, uint32_t queued)
{
    struct save h[2];
    const struct ix_io *d = b->x->io;
    if (!b->save_at) return 0;
    const struct now *c = kept(b, 6);
    int ok[2] = { head_of(b, 0, &h[0]), head_of(b, 1, &h[1]) };
    b->saves = ok[0] ? h[0].no : 0;
    if (ok[1] && h[1].no > b->saves) b->saves = h[1].no;
    for (uint32_t t = 0; t < 2u; t++) {
        uint32_t i = (b->saves + t) & 1u, at = b->save_at + i * SAVE_SECTORS, crc = 0, k = 0;
        if (!ok[i] || h[i].folders != b->w.part[LI_FOLDERS].bytes || h[i].folder_crc != b->w.part[LI_FOLDERS].crc) continue;
        for (; k + 1u < SAVE_SECTORS && !d->rd(d->ctx, at + 1u + k, 1, sector(b, 7)); k++) crc = munix_crc32(crc, sector(b, 7), 512u);
        if (k + 1u < SAVE_SECTORS || crc != h[i].crc) continue;
        for (k = 0; k + 1u < SAVE_SECTORS; k++) {        /* (once more: lb may only change when all of it is right) */
            uint32_t *p = k < SAVE_SECTORS - 1u - HALF ? sector(b, 7) : half(b, k - (SAVE_SECTORS - 1u - HALF));
            if (d->rd(d->ctx, at + 1u + k, 1, p)) { b->err = LB_EIO; return 0; }
            if (p == sector(b, 7)) piece(b, o, k, (uint8_t *)p, 1);
        }
        if (!far_as(b, o, c, h[i].phase)) return 0;
        b->err = LB_OK;
        b->read = o->n;
        forget(b);
        return queued > 2u * b->sort_area ? 0 : h[i].phase;      /* (the count's list has been over it) */
    }
    return 0;
}

static int put_text(struct songs *o, const char *s, const char *sort, uint32_t *place)
{
    static const char zero[4];
    uint32_t n = lr_strlen(s) + 1u;
    *place = o->text.bytes / 4u;
    int e = ix_put(&o->text, s, n);
    if (!e && n % 4u) e = ix_put(&o->text, zero, 4u - n % 4u);
    if (e || !*sort) return ix_err(e);
    char r[TAGS_SORT_TEXT + 4u] = { LI_READING };             /* (the zeros behind it too) */
    n = lr_strlen(sort);
    __builtin_memcpy(r + 1, sort, n);
    return ix_err(ix_put(&o->text, r, (n + 5u) & ~3u));
}

/* How many different names there are decides how much room the parts to come need, but a name met again after a while is
   an entry of its own. So a sample: the hashes whose lowest `thin` bits are zero, at most 32 of them */
static void sampled(struct lb *b, uint32_t h)
{
    if (h & ((1u << b->thin) - 1u)) return;
    for (unsigned i = 0; i < b->nsample; i++) if (b->sample[i] == h) return;
    while (b->nsample == 32u && b->thin < 31u) {      /* (more bits than that there aren't) */
        unsigned n = 0;
        b->thin++;
        for (unsigned i = 0; i < 32u; i++) if (!(b->sample[i] & ((1u << b->thin) - 1u))) b->sample[n++] = b->sample[i];
        b->nsample = (uint8_t)n;
    }
    if (b->nsample < 32u && !(h & ((1u << b->thin) - 1u))) b->sample[b->nsample++] = h;
}
/* not fewer than there are, but for bad luck: three times the usual error of such a count is added */
static uint32_t different(const struct lb *b, uint32_t ents)
{
    uint32_t n = b->thin ? (b->nsample + 16u) << b->thin : b->nsample;
    return b->careful || n > ents ? ents : n;
}

static int name_entry(struct lb *b, struct songs *o, unsigned kind, uint64_t h, const char *name, const char *sort,
                      uint32_t link, uint32_t *to)
{
    uint64_t both = *sort ? nm_hash(h, sort) : h;            /* (files may differ in the reading: one_reading) */
    *to = nm_find(&b->names[kind], both);
    if (*to != NM_NONE) return LB_OK;
    struct ent n = { { (uint32_t)h, (uint32_t)(h >> 32) }, 0, link };
    int e = put_text(o, name, sort, &n.text);
    if (e) return e;
    if (*sort) b->readings = 1;
    n.text |= kind << 24;
    *to = o->ents.n;
    b->kinds[kind]++;
    sampled(b, (uint32_t)(h >> 32));
    nm_add(&b->names[kind], both, *to);
    return run_put(b, &o->ents, &n, sizeof n);
}

#define TEXTS_MAX (9u * TAGS_LIB_TEXT)  /* a song's five texts and four readings */
/* is there room for one more song with four new names, and for all the parts to come? */
static uint32_t sort_room(const struct lb *b, uint32_t n, uint32_t ents);
static int fits(const struct lb *b, const struct songs *o, uint32_t n)
{
    if (!sort_room(b, b->kinds[ARTIST] + 2u, o->ents.n + 4u)) return 0;
    uint32_t all = (o->text.end - b->w.part[LI_TEXTS].at) * 512u, ents = o->ents.n + 4u;
    uint32_t need = TEXTS_MAX + (different(b, o->ents.n) + 4u) * NAME_BYTES + (n + 1u) * SONG_BYTES + REST_BYTES;
    return n < b->cap && ents <= b->ents_cap && all > need && o->text.bytes < all - need &&
           (o->text.bytes + TEXTS_MAX) / 4u <= LR_TITLE_MAX;
}

static void file_title(char to[TAGS_LIB_TEXT], const char *name, int ext)
{
    uint32_t n = lr_strlen(name), dot = n;
    while (dot && name[dot] != '.') dot--;
    if (dot && !ext) n = dot;
    if (n < TAGS_LIB_TEXT) { __builtin_memcpy(to, name, n); to[n] = 0; return; }
    n = fs_utf8_fit(name, TAGS_LIB_TEXT - 4u);
    __builtin_memcpy(to, name, n);
    __builtin_memcpy(to + n, "\xE2\x80\xA6", 4);
}

static __attribute__((noinline)) int song(struct lb *b, struct songs *o, const struct lb_ent *e, uint32_t name, uint32_t folder, uint64_t folder_id)
{
    struct tags_lib *t = &b->tag.text;
    struct lib_rec r = { .name = name, .size = e->size, .time = (e->time & ~LR_SOUND) | b->tag.sound, .folder = (uint16_t)folder,
                         .artist = LR_NONE, .album = LR_NONE, .genre = LR_NONE, .len_s = b->tag.len_s };
    struct refs has = { { NM_NONE, NM_NONE, NM_NONE }, 0 };
    struct lib_song s = { .cluster = e->cluster, .year = b->tag.year, .track = b->tag.track, .disc = t->disc, .format = e->format & 15u,
                          .contiguous = e->contiguous };
    uint8_t key[COL_KEY];
    char *const each[5] = { t->title, t->artist, t->album, t->album_artist, t->genre };
    for (unsigned i = 0; i < 5; i++) nm_trim(each[i]);
    for (unsigned i = 0; i < 4; i++) nm_trim(t->sort[i]);
    if (!*t->title) {
        file_title(t->title, e->name, b->tag.ext);
        if (*t->title == LI_READING) *t->title = '?';
    }
    for (unsigned i = 0; i < 4; i++) if (!col_reading(each[i], t->sort[i])) *t->sort[i] = 0;
    int err = put_text(o, t->title, t->sort[0], &s.title);
    if (!err && *t->artist) err = name_entry(b, o, ARTIST, nm_hash(NM_SEED, t->artist), t->artist, t->sort[1], NM_NONE, &has.ent[ARTIST]);
    if (!err && *t->album) {
        uint64_t of = folder_id;
        uint32_t by = NM_NONE;
        if (*t->album_artist) {
            of = nm_hash(NM_SEED, t->album_artist);
            err = name_entry(b, o, ARTIST, of, t->album_artist, t->sort[3], NM_NONE, &by);
        }
        if (!err) err = name_entry(b, o, ALBUM, nm_hash(lib_id_byte(of, 0), t->album), t->album, t->sort[2], by, &has.ent[ALBUM]);
    }
    if (!err && *t->genre) err = name_entry(b, o, GENRE, nm_hash(NM_SEED, t->genre), t->genre, "", NM_NONE, &has.ent[GENRE]);
    if (err) return err;
    if (lr_pack(&r, &s)) return LB_EROOM;
    col_key(e->name, key);
    err = run_put(b, &o->file, key, sizeof key);
    if (!err) err = run_put(b, &o->refs, &has, sizeof has);
    return err ? err : ix_err(ix_put(&o->rec, &r, sizeof r));
}

static __attribute__((noinline)) int songs_begin(struct lb *b, struct songs *o)
{
    uint32_t va;
    int e = layout(b, o);
    if (e) return e;
    for (unsigned k = 0; k < 3; k++) nm_begin(&b->names[k]);
    __builtin_memset(b->kinds, 0, sizeof b->kinds);
    b->nsample = b->thin = b->readings = 0;
    forget(b);
    /* entry 0: for the albums without an album artist whose songs' artists differ */
    return name_entry(b, o, ARTIST, nm_hash(NM_SEED, VARIOUS), VARIOUS, "", NM_NONE, &va);
}

/* from song o->n on */
static __attribute__((noinline)) int songs(struct lb *b, struct songs *o, int all)
{
    const struct li_meta *old = (const struct li_meta *)(const void *)b->x->meta;
    struct old was = { 0 };
    uint32_t n = o->n, total = b->total, saved = n;
    int e, full = 0;
    if (b->x->cur < 0 || old->serial != b->serial) all = 1;
    for (uint32_t i = 0; i < b->m.folders && n < total && !full; i++) {
        struct li_folder f;
        const struct li_folder *p = get(b, 0, 4, ix_part_sector(&b->w, LI_FOLDERS), i, sizeof f);
        if (!p) return b->err;
        f = *p;
        uint32_t end = total;
        if (i + 1u < b->m.folders) {
            if (!(p = get(b, 0, 4, ix_part_sector(&b->w, LI_FOLDERS), i + 1u, sizeof f))) return b->err;
            end = li_first(p);                   /* (LI_FIRST_MAX may stand for more: never reached, b->cap is less) */
        }
        if (n >= end) continue;                  /* no songs in it, or read before: not opened again */
        uint32_t skip = n - li_first(&f);             /* (read before) */
        if (!all) old_find(b, &was, f.id);
        int r = b->walk->open(b->walk->ctx, &f);
        struct lb_ent t;
        while (!r && (r = step(b, &t)) > 0) {
            r = 0;
            if (t.dir || t.list) continue;
            if (skip) { skip--; continue; }
            if (n == end) return LB_EMOVED;
            if (!fits(b, o, n)) { full = 1; break; }
            uint32_t name = pg_name_hash(t.name);
            if (all || !old_song(b, &was, &t, name)) {
                was.valid = 0;
                __builtin_memset(&b->tag, 0, sizeof b->tag);
                if (b->walk->tags(b->walk->ctx, &t, &b->tag) == LB_WALK_STOP) return LB_ESTOP;
            }
            if ((e = song(b, o, &t, name, i, f.id[0] | (uint64_t)f.id[1] << 32)) != LB_OK) return e;
            b->read = ++n;
            if (n - saved < LB_SAVE_EVERY) continue;
            saved = o->n = n;
            was.have[0] = 0;                     /* (its buffer) */
            if ((e = save(b, o, AT_SONGS)) != LB_OK) return e;
        }
        if (r == LB_WALK_STOP) return LB_ESTOP;
        if (!full && n != end) return LB_EMOVED;
    }
    b->m.songs = n;
    b->m.left_out = total - n;
    b->ents = o->ents.n;
    b->fin_at = final_at(b, b->ents);            /* (layout's was for the most there could be) */
    o->n = n;
    if (n != saved && (e = save(b, o, AT_SONGS)) != LB_OK) return e;
    if ((e = run_end(b, &o->file, COL_KEY)) != LB_OK || (e = run_end(b, &o->refs, sizeof(struct refs))) != LB_OK || (e = run_end(b, &o->ents, sizeof(struct ent))) != LB_OK ||
        (e = ix_err(ix_part_close(&o->text))) != LB_OK) return e;
    return ix_err(ix_part_close(&o->rec));
}

/* ---- sorting */
static void letter(struct lb *b, unsigned list, unsigned l, uint32_t row)
{
    if (l < COL_LETTERS && b->letter[list][l] == 0xFFFFFFFFu) b->letter[list][l] = row;
}

struct naming { struct lb *b; struct ix_s out; unsigned kind; };

/* < 0: b->err; 1: s is a reading */
static int name_text(const struct naming *n, uint32_t num, char s[TAGS_LIB_TEXT], int shown)
{
    struct lb *b = n->b;
    uint32_t x = extra(b), place;
    if (n->kind == TITLES) {
        const struct lib_rec *r = get(b, 0, x, ix_part_sector(&b->w, LI_SONGS), num, sizeof *r);
        if (!r) return b->err;
        place = lr_title(r);
    } else {
        const struct ent *r = get(b, 0, x, b->ents_at, num, sizeof *r);
        if (!r) return b->err;
        place = r->text;
    }
    return (shown ? text_at : sort_text)(b, 1, x + 1u, place, s);
}

static int name_more(void *ctx, uint32_t num, uint32_t from, uint8_t key[NM_MORE])
{
    char s[TAGS_LIB_TEXT];
    int e = name_text(ctx, num, s, 0);
    if (e < 0) return e;
    col_key_from(s, from, key, NM_MORE);
    return 0;
}

static int name_cmp(void *ctx, uint32_t a, uint32_t c, int *err)
{
    char s[2][TAGS_LIB_TEXT];
    for (int shown = 0, more = 1; shown <= more; shown++) {  /* read alike: by the names themselves */
        int p = name_text(ctx, a, s[0], shown), q = name_text(ctx, c, s[1], shown), d;
        if (p < 0 || q < 0) { *err = 1; return 0; }
        if ((d = col_cmp(s[0], s[1])) != 0) return d;
        if (!shown) more = p | q;
    }
    return 0;
}

static int name_out(void *ctx, uint32_t row, uint32_t num, const uint8_t *key)
{
    struct naming *n = ctx;
    struct lb *b = n->b;
    uint32_t x = extra(b);
    unsigned l = col_key_letter(key);
    if (n->kind == TITLES) {
        letter(b, 0, l, row);
        return ix_err(ix_put(&n->out, &num, 4));
    }
    if (row >= NM_MAX) return LB_OK;             /* (its songs count as without) */
    const struct ent *r = get(b, 0, x, b->ents_at, num, sizeof *r);
    if (!r) return b->err;
    struct li_name o = { .id = { r->h[0], r->h[1] }, .text = r->text & LR_TITLE_MAX, .link = LR_NONE };
    if (n->kind == ARTIST) {
        o.text |= l << LI_YEAR;                       /* (which rows there are comes out later) */
        if (num == 0) b->m.various = row;      /* the made-up one is the first of its name */
    } else letter(b, n->kind == ALBUM ? 2 : 3, l, row);
    if (n->kind == ALBUM && r->link != NM_NONE) {
        const uint16_t *f = get(b, 1, x + 1u, b->fin_at, r->link, 2);
        if (!f) return b->err;
        o.link = *f;
        if (*f != LR_NONE) o.text |= LI_TAGGED;
    }
    return ix_err(ix_put(&n->out, &o, sizeof o));
}

/* n: how many at most. An area has room for an entry a song. Artists can be more, for a song may bring two (M-203): then the two
   areas are one, and the other lies behind the names' entries. 0: no room for it */
static uint32_t final_at(const struct lb *b, uint32_t ents)      /* the entries' final numbers: at the end of the scratch space */
{
    return (b->save_at ? b->save_at : b->scratch + b->scratch_n) - (ents + 255u) / 256u;
}
static uint32_t sort_room(const struct lb *b, uint32_t n, uint32_t ents)
{
    uint32_t need = xs_sectors(n), from = b->ents_at + (ents + 31u) / 32u, to = final_at(b, ents);
    if (need <= b->sort_area) return b->scratch + b->sort_area;
    return need <= 2u * b->sort_area && from <= to && need <= to - from ? from : 0;
}
static int sort_begin(struct lb *b, const struct xs_io *io, uint32_t n)
{
    uint32_t second = sort_room(b, n, b->ents), need = xs_sectors(n);
    if (!second) return LB_EROOM;
    xs_begin(&b->s, io, b->scratch, second, need > b->sort_area ? need : b->sort_area, b->buf, extra(b));
    forget(b);
    return LB_OK;
}

/* Files may disagree about a name's reading, or only some have it: then its entries would lie apart. All get the text with the
   reading that comes first */
static __attribute__((noinline)) int one_reading(struct lb *b, const struct xs_io *io, unsigned kind)
{
    uint32_t x = extra(b), best = 0, undone = 0;
    uint8_t key[XS_KEY] = { 0 };
    char s[TAGS_LIB_TEXT], t[TAGS_LIB_TEXT];
    int err = sort_begin(b, io, b->kinds[kind]);
    if (err) return err;
    for (uint32_t i = 0; i < b->ents; i++) {
        const struct ent *r = get(b, 0, x, b->ents_at, i, sizeof *r);
        if (!r) return b->err;
        if (r->text >> 24 != kind) continue;
        __builtin_memcpy(key, r->h, 8);
        if (text_at(b, 1, x + 1u, r->text, s)) return b->err;
        if (col_reading(s, "\xE3\x81\x82") && xs_add(&b->s, key, i)) return LB_EIO;       /* (a name that may have one) */
    }
    if (xs_end(&b->s)) return LB_EIO;
    forget(b);
    for (uint32_t i = 0, j = 0; i < b->s.n; i = j) {
        int has = 0;
        for (unsigned again = 0; again < 2u; again++) {          /* find the text, then give it to those that go by another */
            for (j = i; j < b->s.n; j++) {
                const struct xs_ent *e = xs_at(&b->s, j);
                if (!e) return LB_EIO;
                if (j > i && __builtin_memcmp(e->key, key, 8)) break;
                __builtin_memcpy(key, e->key, 8);
                uint32_t num = e->num, place;
                const struct ent *r = get(b, 0, x, b->ents_at, num, sizeof *r);
                if (!r) return b->err;
                place = r->text;
                int reads = sort_text(b, 1, x + 1u, place, t);
                if (reads < 0) return b->err;
                if (again) {
                    if (reads == has && !col_cmp(s, t)) continue;
                    if (!undone) {               /* a saved state counts on the entries as they are (and its sector 7 may be ours) */
                        if (unsave(b)) return LB_EIO;
                        forget(b);
                        undone = 1;
                        if (!get(b, 0, x, b->ents_at, num, sizeof *r)) return b->err;
                    }
                    ((struct ent *)(void *)sector(b, x))[num % 32u].text = best;
                    if (b->x->io->wr(b->x->io->ctx, b->ents_at + num / 32u, 1, sector(b, x))) return LB_EIO;
                } else if (j == i || reads > has || (reads && col_cmp(t, s) < 0)) {
                    __builtin_memcpy(s, t, sizeof s);
                    best = place;
                    has = reads;
                }
            }
            if (!has) break;
        }
    }
    return LB_OK;
}

/* the names of a kind in order, or the songs by title */
static __attribute__((noinline)) int names(struct lb *b, const struct xs_io *io, unsigned kind)
{
    int titles = kind == TITLES;
    uint32_t x = extra(b), n = titles ? b->m.songs : b->ents, found = 0;
    struct naming o = { .b = b, .kind = kind };
    const struct nm_io no = { name_more, name_cmp, name_out, &o };
    uint8_t key[XS_KEY];
    char s[TAGS_LIB_TEXT];
    int e;
    if (kind < GENRE && b->readings && (e = one_reading(b, io, kind)) != LB_OK) return e;
    if ((e = sort_begin(b, io, titles ? n : b->kinds[kind])) != LB_OK) return e;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t place;
        uint64_t h = 0;
        if (titles) {
            const struct lib_rec *r = get(b, 0, x, ix_part_sector(&b->w, LI_SONGS), i, sizeof *r);
            if (!r) return b->err;
            place = lr_title(r);
        } else {
            const struct ent *r = get(b, 0, x, b->ents_at, i, sizeof *r);
            if (!r) return b->err;
            if (r->text >> 24 != kind) continue;
            place = r->text;
            h = r->h[0] | (uint64_t)r->h[1] << 32;
        }
        if (sort_text(b, 1, x + 1u, place, s) < 0) return b->err;
        if (titles) col_key(s, key);
        else nm_key(s, h, key);
        if (xs_add(&b->s, key, i)) return LB_EIO;
    }
    if (xs_end(&b->s)) return LB_EIO;
    forget(b);
        if ((e = ix_err(ix_part_open(&o.out, &b->w, titles ? LI_BY_TITLE : LI_NAMES + kind, 0, sector(b, x + 2u)))) != LB_OK ||
        (e = nm_order(&b->s, &no, titles ? NM_TITLES : NM_NAMES, &found)) != LB_OK) return e == XS_EIO ? LB_EIO : e;
    if (titles) return ix_err(ix_part_close(&o.out));
    if (found > NM_MAX) found = NM_MAX;
    struct li_name end[2] = { { .link = LR_NONE }, { .link = LR_NONE } };
    if ((e = ix_err(ix_put(&o.out, end, sizeof end))) != LB_OK || (e = ix_err(ix_part_close(&o.out))) != LB_OK) return e;
    *(kind == ARTIST ? &b->m.artists : kind == ALBUM ? &b->m.albums : &b->m.genres) = found;
    /* the entries' final numbers, a buffer of them at a time */
    uint32_t each = extra(b) - 2u < WIDE ? extra(b) - 2u : WIDE;
    for (uint32_t f = 0; f < n; f += each * 256u) {
        uint32_t k = n - f < each * 256u ? n - f : each * 256u, sec = (k + 255u) / 256u;
        const struct ix_io *d = b->x->io;
        if (d->rd(d->ctx, b->fin_at + f / 256u, sec, sector(b, 2)) || nm_map(&b->s, f, k, (uint16_t *)sector(b, 2)) ||
            d->wr(d->ctx, b->fin_at + f / 256u, sec, sector(b, 2))) return LB_EIO;
    }
    return LB_OK;
}

static int finals(struct lb *b)
{
    struct ix_s out;
    int e = ix_err(ix_part_again(&out, &b->w, LI_SONGS, sector(b, 0)));
    wide(b, &out, 0);
    forget(b);
    for (uint32_t i = 0; !e && i < b->m.songs; i++) {
        const struct lib_rec *p = get(b, 0, 1, ix_part_sector(&b->w, LI_SONGS), i, sizeof *p);
        if (!p) return b->err;
        struct lib_rec r = *p;
        const struct refs *q = i % 32u ? (const struct refs *)(const void *)sector(b, 5) + i % 32u : 0;
        if (!q) {                                /* (its own buffer, front to back) */
            if (b->x->io->rd(b->x->io->ctx, b->refs_at + i / 32u, 1, sector(b, 5))) return LB_EIO;
            q = (const struct refs *)(const void *)sector(b, 5);
        }
        uint16_t *const each[3] = { &r.artist, &r.album, &r.genre };
        for (unsigned k = 0; k < 3; k++) {
            if (q->ent[k] == NM_NONE) continue;
            const uint16_t *f = get(b, k + 1u, k + 2u, b->fin_at, q->ent[k], 2);
            if (!f) return b->err;
            *each[k] = *f;
        }
        e = ix_err(ix_put(&out, &r, sizeof r));
    }
    return e ? e : ix_err(ix_part_close(&out));
}

/* what the orders ask of a song: its record, and whose album it is on (r, bufn: two buffers from there) */
struct whose { struct lib_rec r; uint16_t artist, year; };
static int look(struct lb *b, unsigned r, uint32_t bufn, uint32_t i, int albums, struct whose *o)
{
    const struct lib_rec *p = get(b, r, bufn, ix_part_sector(&b->w, LI_SONGS), i, sizeof *p);
    if (!p) return b->err;
    o->r = *p;
    o->artist = o->r.artist;
    o->year = 0;
    if (!albums || o->r.album == LR_NONE) return LB_OK;
    const struct li_name *a = get(b, r + 1u, bufn + 1u, ix_part_sector(&b->w, LI_ALBUMS), o->r.album, sizeof *a);
    if (!a) return b->err;
    o->artist = (uint16_t)a->link;
    if (a->text >> LI_YEAR & 255u) o->year = (uint16_t)(1900u + (a->text >> LI_YEAR & 255u));
    return LB_OK;
}

static int sort_songs(struct lb *b, const struct xs_io *io, unsigned order)
{
    uint32_t x = extra(b);
    int e = sort_begin(b, io, b->m.songs);
    if (e) return e;
    for (uint32_t i = 0; i < b->m.songs; i++) {
        struct whose w;
        struct lib_song s;
        uint8_t key[LR_KEY];
        if (look(b, 0, x, i, order != LR_ALBUMS, &w)) return b->err;
        const uint8_t *file = get(b, 2, x + 2u, b->letters_at, i, COL_KEY);
        if (!file) return b->err;
        lr_unpack(&w.r, &s);
        const struct lr_place p = { w.artist, w.r.album, w.r.genre, w.year, s.disc, s.track, file };
        lr_key(&p, order, key);
        if (xs_add(&b->s, key, i)) return LB_EIO;
    }
    forget(b);
    return xs_end(&b->s) ? LB_EIO : LB_OK;
}

/* writes a kind's names again, now with their first rows, up to number `to` (not included). In a new place: what a
   saved state goes on from is never written over */
struct renames { struct ix_s out; uint32_t n; unsigned kind; };
static int rename_to(struct lb *b, struct renames *o, uint32_t to, uint32_t first, uint32_t link)
{
    for (; o->n < to; o->n++) {
        const struct li_name *p = get(b, 3, 7, ix_part_sector(&b->w, LI_NAMES + o->kind), o->n, sizeof *p);
        if (!p) return b->err;
        struct li_name r = *p;
        r.first = first;
        r.link = link;
        int e = ix_err(ix_put(&o->out, &r, sizeof r));
        if (e) return e;
    }
    return LB_OK;
}

/* the songs album by album: the order, each album's first row, year and artist. Sector 0 is xs_get's */
static __attribute__((noinline)) int by_album(struct lb *b, const struct xs_io *io)
{
    struct ix_s out, name;
    uint32_t n = b->m.songs, albums = b->m.albums, cur = 0, year = 0, first = 0;
    uint16_t by = LR_NONE;
    int e = sort_songs(b, io, LR_ALBUMS);
    if (e || (e = ix_err(ix_part_open(&out, &b->w, LI_BY_ALBUM, n / 128u + 1u, sector(b, 1)))) != LB_OK ||
        (e = ix_err(ix_part_open(&name, &b->w, LI_ALBUMS, (albums + 2u) / 16u + 1u, sector(b, 2)))) != LB_OK) return e;
    wide(b, &out, 0);
    wide(b, &name, 1);
    for (uint32_t i = 0; i <= n; i++) {
        struct whose w = { .artist = LR_NONE };
        uint32_t num = 0, a = albums;
        if (i < n) {
            if (xs_get(&b->s, i, &num) || look(b, 0, 3, num, 0, &w)) return LB_EIO;
            if (w.r.album != LR_NONE) a = w.r.album;
            if ((e = ix_err(ix_put(&out, &num, 4))) != LB_OK) return e;
        }
        if ((i == n && cur < albums) || a != cur) {          /* album `cur` is complete */
            if (i < n && a != cur + 1u) return LB_EIO;
            const struct li_name *p = get(b, 1, 4, ix_part_sector(&b->w, LI_NAMES + ALBUM), cur, sizeof *p);
            if (!p) return b->err;
            struct li_name o = *p;
            o.text |= year << LI_YEAR;
            o.first = first;
            if (!(o.text & LI_TAGGED)) o.link = by;
            if ((e = ix_err(ix_put(&name, &o, sizeof o))) != LB_OK) return e;
            cur++;
            first = i;
            year = 0;
            by = LR_NONE;
        }
        if (i == n) break;
        /* the album's year: its songs' latest (a collection's songs may have their own, older ones) */
        if (w.r.where >> 24 > year) year = w.r.where >> 24;
        if (w.artist != LR_NONE) by = by == LR_NONE || by == w.artist ? w.artist : b->m.various;
    }
    if (cur != albums) return LB_EIO;
    struct li_name end[2] = { { .first = first, .link = LR_NONE }, { .first = n, .link = LR_NONE } };
    if ((e = ix_err(ix_put(&name, end, sizeof end))) != LB_OK || (e = ix_err(ix_part_close(&name))) != LB_OK) return e;
    return ix_err(ix_part_close(&out));
}

/* the songs by artist or genre, album by album */
static __attribute__((noinline)) int by_name(struct lb *b, const struct xs_io *io, int genres)
{
    struct ix_s out, runs, shown;
    struct renames name = { .kind = genres ? GENRE : ARTIST };
    uint32_t n = b->m.songs, all = genres ? b->m.genres : b->m.artists, last = 0xFFFFFFFFu, nrun = 0, nshown = 0;
    struct li_run r = { 0, 0, 0 };
    int e = sort_songs(b, io, genres ? LR_GENRES : LR_ARTISTS);
    if (e || (e = ix_err(ix_part_open(&out, &b->w, genres ? LI_BY_GENRE : LI_BY_ARTIST, n / 128u + 1u, sector(b, 1)))) != LB_OK ||
        (e = ix_err(ix_part_open(&name.out, &b->w, genres ? LI_GENRES : LI_ARTISTS, (all + 2u) / 16u + 1u, sector(b, 2)))) != LB_OK) return e;
    wide(b, &out, 0);
    wide(b, &name.out, 1);
    if (!genres && (e = ix_err(ix_part_open(&shown, &b->w, LI_SHOWN, all / 256u + 1u, sector(b, 3)))) != LB_OK) return e;
    if ((e = ix_err(ix_part_open(&runs, &b->w, genres ? LI_GEN_ALBUMS : LI_ART_ALBUMS, 0, sector(b, 4)))) != LB_OK) return e;
    for (uint32_t i = 0; i < n; i++) {
        struct whose w;
        uint32_t num;
        if (xs_get(&b->s, i, &num) || look(b, 0, 5, num, 1, &w)) return LB_EIO;
        if ((e = ix_err(ix_put(&out, &num, 4))) != LB_OK) return e;
        uint32_t a = genres ? w.r.genre : w.artist;
        if (a == LR_NONE) a = all;
        if (a != last) {
            if ((e = rename_to(b, &name, a + 1u, i, nrun)) != LB_OK) return e;
            if (!genres) {
                const struct li_name *p = get(b, 3, 7, ix_part_sector(&b->w, LI_NAMES + ARTIST), a, sizeof *p);
                uint16_t row = (uint16_t)a;
                if (!p) return b->err;
                if (a < all) letter(b, 1, p->text >> LI_YEAR & 63u, nshown);
                nshown++;
                if ((e = ix_err(ix_put(&shown, &row, 2))) != LB_OK) return e;
            }
        }
        if (a != last || w.r.album != r.album || w.artist != r.artist) {
            r = (struct li_run){ w.artist, w.r.album, i };
            if ((e = ix_err(ix_put(&runs, &r, sizeof r))) != LB_OK) return e;
            nrun++;
        }
        last = a;
    }
    if ((e = rename_to(b, &name, all + 2u, n, nrun)) != LB_OK || (e = ix_err(ix_part_close(&name.out))) != LB_OK ||
        (e = ix_err(ix_part_close(&runs))) != LB_OK || (e = ix_err(ix_part_close(&out))) != LB_OK) return e;
    if (genres) { b->m.gen_albums = nrun; return LB_OK; }
    b->m.art_albums = nrun;
    b->m.shown = nshown;
    return ix_err(ix_part_close(&shown));
}

/* the songs by their file names' hashes: a file is found from its name without a pass through the records */
static __attribute__((noinline)) int by_file(struct lb *b, const struct xs_io *io)
{
    struct ix_s out;
    uint32_t n = b->m.songs, x = extra(b);
    int e = sort_begin(b, io, n);
    if (e) return e;
    for (uint32_t i = 0; i < n; i++) {
        const struct lib_rec *r = get(b, 0, x, ix_part_sector(&b->w, LI_SONGS), i, sizeof *r);
        if (!r) return b->err;
        const uint8_t key[XS_KEY] = { (uint8_t)(r->name >> 24), (uint8_t)(r->name >> 16), (uint8_t)(r->name >> 8), (uint8_t)r->name };
        if (xs_add(&b->s, key, i)) return LB_EIO;
    }
    if (xs_end(&b->s)) return LB_EIO;
    if ((e = ix_err(ix_part_open(&out, &b->w, LI_BY_NAME, n / 64u + 1u, sector(b, 1)))) != LB_OK) return e;
    wide(b, &out, 0);
    for (uint32_t i = 0; i < n; i++) {
        const struct xs_ent *p = xs_at(&b->s, i);
        if (!p) return LB_EIO;
        const struct li_named o = { (uint32_t)p->key[0] << 24 | (uint32_t)p->key[1] << 16 | (uint32_t)p->key[2] << 8 | p->key[3], p->num };
        if ((e = ix_err(ix_put(&out, &o, sizeof o))) != LB_OK) return e;
    }
    return ix_err(ix_part_close(&out));
}

/* The steps of a build are functions of their own, never inlined: what one keeps on the stack is gone before the next
   one, and sorting is deep enough by itself (the library's task has 1.5 KB) */
#define AGAIN 1                                  /* no LB_ code: from the beginning */

/* all from the beginning: the folders */
static int begin(struct lb *b, uint32_t *queued)
{
    b->read = b->to_read = 0;
    b->err = LB_OK;
    b->saves = 0;
    __builtin_memset(&b->m, 0, sizeof b->m);
    __builtin_memset(b->letter, 0xFF, sizeof b->letter);
    forget(b);
    b->m.serial = b->serial;
    b->m.sectors = b->sectors;
    int e = ix_err(ix_begin(&b->w, b->x, b->buf));
    return e ? e : count(b, queued);
}

/* the songs, or what is saved of them. *at: AT_ORDERS when the names are done too */
static __attribute__((noinline)) int collect(struct lb *b, int all, uint32_t queued, uint32_t *at)
{
    struct songs o;
    uint32_t phase = 0;
    int e = LB_OK;
    if (all || b->careful) e = unsave(b);
    else {
        phase = load(b, &o, queued);
        if (b->err) return b->err;
        if (!phase && b->saves) {                /* (load may have left another state here) */
            e = unsave(b);
            return e ? e : AGAIN;
        }
    }
    *at = phase;
    if (e || phase == AT_ORDERS) return e;
    if (!phase && (e = songs_begin(b, &o)) != LB_OK) return e;
    return songs(b, &o, all);
}

/* the names in order, and their numbers */
static __attribute__((noinline)) int save_orders(struct lb *b)
{
    struct songs o;                              /* (over: only the number of songs still counts, for a display) */
    __builtin_memset(&o, 0, sizeof o);
    o.n = b->m.songs;
    return save(b, &o, AT_ORDERS);
}
static __attribute__((noinline)) int name_all(struct lb *b, const struct xs_io *io)
{
    static const uint8_t kinds[4] = { ARTIST, GENRE, ALBUM, TITLES };
    int e;
    for (unsigned i = 0; i < 4u; i++)
        if ((e = names(b, io, kinds[i])) != LB_OK) return e;
    if ((e = unsave(b)) != LB_OK || (e = finals(b)) != LB_OK) return e;
    return save_orders(b);
}

/* the letters and the header: the index is whole */
static __attribute__((noinline)) int finish(struct lb *b)
{
    struct ix_s s;
    int e;
    const uint32_t rows[4] = { b->m.songs, b->m.shown, b->m.albums, b->m.genres };
    for (unsigned l = 0; l < 4; l++) {           /* a letter without rows: the next one's; behind the last: the end */
        uint32_t next = rows[l];
        if (l == 1 && b->m.shown) {              /* (the row "unknown" isn't under a letter) */
            const uint16_t *p = get(b, 0, 1, ix_part_sector(&b->w, LI_SHOWN), b->m.shown - 1u, 2);
            if (!p) return b->err;
            if (*p == b->m.artists) next--;
        }
        for (unsigned i = COL_LETTERS; i--;) {
            if (b->letter[l][i] == 0xFFFFFFFFu) b->letter[l][i] = next;
            next = b->letter[l][i];
        }
    }
    if ((e = ix_err(ix_part_open(&s, &b->w, LI_LETTERS, 2, b->buf))) != LB_OK ||
        (e = ix_err(ix_put(&s, b->letter, sizeof b->letter))) != LB_OK || (e = ix_err(ix_part_close(&s))) != LB_OK) return e;
    uint32_t meta[IX_META / 4u];
    __builtin_memcpy(meta, &b->m, sizeof meta);
    return ix_err(ix_finish(&b->w, meta, b->buf));
}

static int build(struct lb *b, int all)
{
    const struct xs_io io = { b->x->io->rd, b->x->io->wr, 0, b->x->io->ctx };
    uint32_t at = 0, queued = 0, few = b->nbuf;
    int e = begin(b, &queued);
    if (!e) e = collect(b, all, queued, &at);
    if (e == AGAIN && (e = begin(b, &queued)) == LB_OK) e = collect(b, 0, queued, &at);
    if (e) return e;
    if (b->nbuf_late > few) b->nbuf = b->nbuf_late;
    if ((at == AT_ORDERS || (e = name_all(b, &io)) == LB_OK) && (e = by_album(b, &io)) == LB_OK && (e = by_name(b, &io, 0)) == LB_OK &&
        (e = by_name(b, &io, 1)) == LB_OK) e = by_file(b, &io);
    b->nbuf = few;
    forget(b);
    if (!e && b->lists) e = b->lists(b);
    return e ? e : finish(b);
}

/* the index's sectors for the time of a build: nothing is read or written once somebody said stop */
static int guard_rd(void *ctx, uint32_t s, uint32_t n, void *to)
{
    struct lb *b = ctx;
    return b->stop ? -1 : b->io->rd(b->io->ctx, s, n, to);
}
static int guard_wr(void *ctx, uint32_t s, uint32_t n, const void *from)
{
    struct lb *b = ctx;
    return b->stop ? -1 : b->io->wr(b->io->ctx, s, n, from);
}
static void guard(struct lb *b)
{
    b->io = b->x->io;
    b->guard = (struct ix_io){ guard_rd, guard_wr, b };
    b->x->io = &b->guard;
}
static int unguard(struct lb *b, int e)
{
    b->x->io = b->io;
    return b->stop && e != LB_SAME && e != LB_OK ? LB_ESTOP : e;
}

int lb_build(struct lb *b, int all)
{
    guard(b);
    b->careful = 0;
    b->save_at = b->scratch_n >= 16u * SAVE_SECTORS ? b->scratch + b->scratch_n - 2u * SAVE_SECTORS : 0;
    int e = build(b, all);
    if (e == LB_EROOM && !b->stop) {
        b->careful = 1;                          /* more names than the sample said (or no room at all) */
        e = build(b, all);
    }
    if ((e == LB_EIO || e == LB_EMOVED) && !b->stop) unsave(b);       /* whatever it was: not the same again */
    return unguard(b, e);
}

int lb_same(struct lb *b)
{
    guard(b);
    int e = same(b);
    return unguard(b, b->stop && e == LB_OK ? LB_ESTOP : e);
}
