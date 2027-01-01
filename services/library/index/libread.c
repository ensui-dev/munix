/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library's lists: see munix/libread.h. */
#include "munix/collate.h"
#include "munix/fs.h"
#include "munix/libid.h"
#include "munix/libread.h"
#include "munix/libwalk.h"

_Static_assert(LIB_LETTERS_N == COL_LETTERS, "the letters apps know are the ones names sort under");
#define TRY(x) do { int e_ = (x); if (e_) return e_; } while (0)

static int get(struct lib_reader *q, unsigned part, uint32_t i, void *to, uint32_t size)
{
    static const uint8_t buf_of[LI_PARTS] = { [LI_FOLDERS] = 1, [LI_SONGS] = 1, [LI_TEXTS] = 3, [LI_ARTISTS] = 2,
                                              [LI_ALBUMS] = 2, [LI_GENRES] = 2 };        /* the others: 0 */
    unsigned b = buf_of[part];
    const uint32_t had = q->have[b];
    if (ix_read(q->x, part, i * size, to, size, q->buf + 128u * b, &q->have[b])) return LQ_EIO;
    return q->have[b] != had && q->turn && q->turn() ? LQ_EIO : LQ_OK;
}

int lq_get(struct lib_reader *q, unsigned part, uint32_t i, void *to, uint32_t size) { return get(q, part, i, to, size); }

/* do the header's counts fit the parts (M-124)? */
static int counted(const struct ix *x)
{
    const struct li_meta *m = (const struct li_meta *)(const void *)x->meta;
    const struct ix_part *p = x->part;
    const uint32_t n = m->songs;
    if (n > LI_FIRST_MAX || !m->folders || m->folders > 0xFFFFu || m->artists > NM_MAX || m->albums > NM_MAX || m->genres > NM_MAX ||
        m->shown > m->artists + 1u || m->art_albums > n || m->gen_albums > n || m->lists > LI_LISTS_MAX) return 0;
    return p[LI_FOLDERS].bytes == m->folders * 32u && p[LI_SONGS].bytes == n * 32u && p[LI_ARTISTS].bytes == (m->artists + 2u) * 32u &&
           p[LI_ALBUMS].bytes == (m->albums + 2u) * 32u && p[LI_GENRES].bytes == (m->genres + 2u) * 32u && p[LI_BY_TITLE].bytes == n * 4u &&
           p[LI_BY_ARTIST].bytes == n * 4u && p[LI_BY_ALBUM].bytes == n * 4u && p[LI_BY_GENRE].bytes == n * 4u &&
           p[LI_SHOWN].bytes == m->shown * 2u && p[LI_ART_ALBUMS].bytes == m->art_albums * 8u && p[LI_GEN_ALBUMS].bytes == m->gen_albums * 8u &&
           p[LI_LETTERS].bytes == 16u * COL_LETTERS && p[LI_BY_NAME].bytes == n * 8u && p[LI_LISTS].bytes == m->lists * 128u;
}
int lq_open(struct ix *x, const struct ix_io *io, uint32_t copy_sectors, uint32_t *buf)
{
    int e = ix_open(x, io, copy_sectors, buf);
    if (!e && x->cur >= 0 && !counted(x)) x->cur = -1;
    return e;
}

/* number i of an order, or of the artists shown */
static int number(struct lib_reader *q, unsigned part, uint32_t i, uint32_t *n)
{
    uint16_t h = 0;
    if (part == LI_LISTS) { *n = i; return LQ_OK; }
    if (part != LI_SHOWN) return get(q, part, i, n, 4);
    int e = get(q, part, i, &h, 2);
    *n = h;
    return e;
}

/* ---- a list: `n` rows from `first` on of a part; its rows are songs, names or runs of an order */
struct span { uint8_t part, kind; uint32_t first, n; };
enum { RUNS = 0x80 };                   /* in kind: rows of LI_ART_ALBUMS or LI_GEN_ALBUMS, not of names */

/* how many names a kind's list has: "unknown" only if it has songs */
static int all_names(struct lib_reader *q, unsigned part, uint32_t names, uint32_t *n)
{
    struct li_name o;
    TRY(get(q, part, names, &o, sizeof o));
    *n = names + (o.first < lq_meta(q)->songs);
    return LQ_OK;
}
/* what lies between a name's `first` (or link) and the next one's */
static int between(struct lib_reader *q, unsigned part, uint32_t names, uint32_t num, int link, struct span *s)
{
    struct li_name o[2];
    if (num > names) return LQ_EINVAL;
    TRY(get(q, part, num, &o[0], sizeof o[0]));
    TRY(get(q, part, num + 1u, &o[1], sizeof o[1]));
    s->first = link ? o[0].link : o[0].first;
    const uint32_t end = link ? o[1].link : o[1].first, most = !link ? lq_meta(q)->songs : part == LI_ARTISTS ? lq_meta(q)->art_albums : lq_meta(q)->gen_albums;
    if (s->first > end || end > most) return LQ_EIO;
    s->n = end - s->first;
    return LQ_OK;
}
static int run_songs(struct lib_reader *q, unsigned part, uint32_t runs, uint32_t i, struct li_run *r, uint32_t *n)
{
    struct li_run next = { .first = lq_meta(q)->songs };
    TRY(get(q, part, i, r, sizeof *r));
    if (i + 1u < runs) TRY(get(q, part, i + 1u, &next, sizeof next));
    if (r->first > next.first || next.first > lq_meta(q)->songs) return LQ_EIO;
    *n = next.first - r->first;
    return LQ_OK;
}
/* of a genre's runs, those of one artist */
static int genre_artist(struct lib_reader *q, uint32_t artist, struct span *s)
{
    uint32_t i = s->first, end = i + s->n;
    struct li_run r;
    s->n = 0;
    if (artist > lq_meta(q)->artists) return LQ_EINVAL;
    if (artist == lq_meta(q)->artists) artist = LR_NONE;
    for (; i < end; i++) {
        TRY(get(q, LI_GEN_ALBUMS, i, &r, sizeof r));
        if (r.artist == artist && !s->n++) s->first = i;
        if (r.artist != artist && s->n) break;
    }
    return s->n ? LQ_OK : LQ_EINVAL;
}

static int span_of(struct lib_reader *q, const struct lib_list *l, struct span *s)
{
    const struct li_meta *m = lq_meta(q);
    uint32_t albums = m->albums;
    *s = (struct span){ .kind = LIB_R_SONG };
    switch (l->list) {
    case LIB_L_SONGS: s->part = LI_BY_TITLE; s->n = m->songs; return LQ_OK;
    case LIB_L_ARTISTS: s->part = LI_SHOWN; s->kind = LIB_R_ARTIST; s->n = m->shown; return LQ_OK;
    case LIB_L_ALBUMS: s->part = LI_ALBUMS; s->kind = LIB_R_ALBUM; return all_names(q, LI_ALBUMS, albums, &s->n);
    case LIB_L_GENRES: s->part = LI_GENRES; s->kind = LIB_R_GENRE; return all_names(q, LI_GENRES, m->genres, &s->n);
    case LIB_L_ARTIST_ALBUMS:
        s->part = LI_ART_ALBUMS; s->kind = LIB_R_ALBUM | RUNS;
        return between(q, LI_ARTISTS, m->artists, l->a, 1, s);
    case LIB_L_ARTIST_SONGS: s->part = LI_BY_ARTIST; return between(q, LI_ARTISTS, m->artists, l->a, 0, s);
    case LIB_L_ALBUM_SONGS:
        if (l->a > albums) {                     /* one artist's songs without an album */
            struct li_run r;
            uint32_t i = l->a - albums - 1u;
            if (i >= m->art_albums) return LQ_EINVAL;
            TRY(run_songs(q, LI_ART_ALBUMS, m->art_albums, i, &r, &s->n));
            s->part = LI_BY_ARTIST;
            s->first = r.first;
            return LQ_OK;
        }
        s->part = LI_BY_ALBUM;
        return between(q, LI_ALBUMS, albums, l->a, 0, s);
    case LIB_L_GENRE_SONGS: s->part = LI_BY_GENRE; return between(q, LI_GENRES, m->genres, l->a, 0, s);
    case LIB_L_GENRE_ARTISTS:                    /* (rows: the runs' different artists; lq_* count them) */
        s->part = LI_GEN_ALBUMS; s->kind = LIB_R_ARTIST | RUNS;
        return between(q, LI_GENRES, m->genres, l->a, 1, s);
    case LIB_L_GENRE_ALBUMS:
        s->part = LI_GEN_ALBUMS; s->kind = LIB_R_ALBUM | RUNS;
        TRY(between(q, LI_GENRES, m->genres, l->a, 1, s));
        return genre_artist(q, l->b, s);
    case LIB_L_PLAYLISTS: s->part = LI_LISTS; s->kind = LIB_R_PLAYLIST; s->n = m->lists; return q->lists ? LQ_OK : LQ_EINVAL;
    case LIB_L_PLAYLIST_SONGS: s->part = LI_LIST_SONGS; return q->lists ? q->lists->songs(q, l->a, &s->first, &s->n) : LQ_EINVAL;
    default: return LQ_EINVAL;
    }
}

/* the genre's artists one after the other: *i the next run (s->first to start). 1 = r: its first run, *songs; 0 = the end */
static int next_artist(struct lib_reader *q, const struct span *s, uint32_t *i, struct li_run *r, uint32_t *songs)
{
    uint32_t end = s->first + s->n, n;
    struct li_run t;
    if (*i >= end) return 0;
    TRY(run_songs(q, LI_GEN_ALBUMS, lq_meta(q)->gen_albums, *i, r, songs));
    while (++*i < end) {
        TRY(run_songs(q, LI_GEN_ALBUMS, lq_meta(q)->gen_albums, *i, &t, &n));
        if (t.artist != r->artist) break;
        *songs += n;
    }
    return 1;
}
static int length(struct lib_reader *q, const struct span *s, uint32_t *n)
{
    uint32_t i = s->first, songs;
    struct li_run r;
    int e;
    *n = s->n;
    if (s->kind != (LIB_R_ARTIST | RUNS)) return LQ_OK;
    for (*n = 0; (e = next_artist(q, s, &i, &r, &songs)) > 0;) ++*n;
    return e;
}

int lq_len(struct lib_reader *q, const struct lib_list *l, uint32_t *n)
{
    struct span s;
    TRY(span_of(q, l, &s));
    return length(q, &s, n);
}

/* ---- rows */
/* the "unknown" rows' identities: one for each kind, and one for each artist's songs without an album (from the artist's
   own), so that a list opened from such a row is found again after an update */
static void unknown_id(unsigned kind, uint32_t id[2]) { id[0] = kind; id[1] = 0x3F3F3F3Fu; }
static int no_album_id(struct lib_reader *q, uint32_t artist, uint32_t id[2])
{
    struct li_name o;
    unknown_id(LIB_R_ALBUM, id);
    if (artist >= lq_meta(q)->artists) { id[0] += 0x100u; return LQ_OK; }
    TRY(get(q, LI_ARTISTS, artist, &o, sizeof o));
    id[0] ^= o.id[0];
    id[1] ^= o.id[1];
    return LQ_OK;
}

static int text(struct lib_reader *q, uint32_t place, char *to, uint32_t cap)
{
    char t[64];
    uint32_t off = (place & LR_TITLE_MAX) * 4u, i = 0;
    for (; i < sizeof t; i += 4u) {
        TRY(get(q, LI_TEXTS, off / 4u + i / 4u, t + i, 4));
        if (!t[i] || !t[i + 1u] || !t[i + 2u] || !t[i + 3u]) break;
    }
    t[sizeof t - 1u] = 0;
    uint32_t n = lr_strlen(t);
    if (n >= cap) {
        n = fs_utf8_fit(t, cap - 4u);
        __builtin_memcpy(t + n, "\xE2\x80\xA6", 4);
        n += 3u;
    }
    __builtin_memcpy(to, t, n + 1u);
    return LQ_OK;
}

int lq_cant(const struct lib_reader *q, const struct lib_rec *rec)
{
    uint32_t rate;
    unsigned ch;
    lr_sound_of(rec->time & LR_SOUND, &rate, &ch);
    return q->cant ? q->cant(rec->where >> 20 & 15u, rate, ch) : 0;
}

static int song_row(struct lib_reader *q, uint32_t num, struct lib_row *r)
{
    const struct li_meta *m = lq_meta(q);
    struct lib_rec c;
    struct lib_song s;
    TRY(get(q, LI_SONGS, num, &c, sizeof c));
    lr_unpack(&c, &s);
    struct li_folder f;
    TRY(get(q, LI_FOLDERS, c.folder, &f, sizeof f));
    uint64_t id = lib_song_id(f.id[0] | (uint64_t)f.id[1] << 32, c.name);
    r->id[0] = (uint32_t)id;
    r->id[1] = (uint32_t)(id >> 32);
    r->num = num;
    r->len_s = c.len_s;
    r->year = s.year;
    r->track = s.track;
    r->disc = s.disc;
    r->kind = LIB_R_SONG;
    r->why = (uint8_t)lq_cant(q, &c);
    if (r->why) r->flags |= LIB_F_CANT;
    TRY(text(q, s.title, r->text, sizeof r->text));
    if (c.artist >= m->artists) return LQ_OK;
    struct li_name a;
    TRY(get(q, LI_ARTISTS, c.artist, &a, sizeof a));
    return text(q, a.text, r->text2, sizeof r->text2);
}

/* a name's row; num == the number of names: "unknown" */
static int name_row(struct lib_reader *q, unsigned kind, uint32_t num, struct lib_row *r)
{
    const struct li_meta *m = lq_meta(q);
    static const uint8_t part[] = { [LIB_R_ARTIST] = LI_ARTISTS, [LIB_R_ALBUM] = LI_ALBUMS, [LIB_R_GENRE] = LI_GENRES };
    uint32_t names = kind == LIB_R_ARTIST ? m->artists : kind == LIB_R_ALBUM ? m->albums : m->genres;
    struct li_name o[2];
    if (num > names) return LQ_EINVAL;
    TRY(get(q, part[kind], num, &o[0], sizeof o[0]));
    TRY(get(q, part[kind], num + 1u, &o[1], sizeof o[1]));
    if (o[0].first > o[1].first || o[1].first > m->songs) return LQ_EIO;
    r->kind = (uint8_t)kind;
    r->num = num;
    r->songs = o[1].first - o[0].first;
    if (num == names) { r->flags = LIB_F_UNKNOWN; unknown_id(kind, r->id); return LQ_OK; }
    r->id[0] = o[0].id[0];
    r->id[1] = o[0].id[1];
    if (kind == LIB_R_ARTIST && num == m->various) { r->flags = LIB_F_VARIOUS; return LQ_OK; }
    TRY(text(q, o[0].text, r->text, sizeof r->text));
    if (kind != LIB_R_ALBUM) return LQ_OK;
    uint32_t y = o[0].text >> LI_YEAR & 255u;
    r->year = (uint16_t)(y ? 1900u + y : 0u);
    if (o[0].link >= m->artists) return LQ_OK;
    if (o[0].link == m->various) { r->flags = LIB_F_VARIOUS; return LQ_OK; }
    TRY(get(q, LI_ARTISTS, o[0].link, &o[1], sizeof o[1]));
    return text(q, o[1].text, r->text2, sizeof r->text2);
}

/* a run's album; without one, that artist's songs that have none */
static int run_row(struct lib_reader *q, const struct li_run *u, struct lib_row *r)
{
    const struct li_meta *m = lq_meta(q);
    if (u->album != LR_NONE) return name_row(q, LIB_R_ALBUM, u->album, r);
    struct span s;
    struct li_run t;
    uint32_t n;
    TRY(between(q, LI_ARTISTS, m->artists, u->artist == LR_NONE ? m->artists : u->artist, 1, &s));
    if (!s.n) return LQ_EIO;
    TRY(run_songs(q, LI_ART_ALBUMS, m->art_albums, s.first + s.n - 1u, &t, &n));         /* (always the artist's last) */
    r->kind = LIB_R_ALBUM;
    r->flags = LIB_F_UNKNOWN;
    r->num = m->albums + 1u + s.first + s.n - 1u;
    r->songs = n;
    return no_album_id(q, u->artist, r->id);
}

int lq_rows(struct lib_reader *q, const struct lib_list *l, uint32_t first, uint32_t *n, struct lib_row *r, uint32_t *len)
{
    struct span s;
    uint32_t want = *n, i, songs = 0, skip = first;
    *n = 0;
    TRY(span_of(q, l, &s));
    TRY(length(q, &s, len));
    if (first >= *len) return LQ_OK;
    if (want > *len - first) want = *len - first;
    i = s.first;
    for (uint32_t k = 0; k < want; k++, r++) {
        uint32_t at = s.first + first + k;
        uint32_t num;
        struct li_run u;
        *r = (struct lib_row){ .volume = l->volume };
        if (s.kind == (LIB_R_ARTIST | RUNS)) {
            int e;
            do e = next_artist(q, &s, &i, &u, &songs); while (e > 0 && skip && skip--);
            if (e <= 0) return LQ_EIO;
            TRY(name_row(q, LIB_R_ARTIST, u.artist == LR_NONE ? lq_meta(q)->artists : u.artist, r));
            r->songs = songs;          /* (of this genre) */
        } else if (s.kind & RUNS) {
            TRY(get(q, s.part, at, &u, sizeof u));
            TRY(run_row(q, &u, r));
        } else if (s.kind == LIB_R_ALBUM || s.kind == LIB_R_GENRE) {
            TRY(name_row(q, s.kind, at, r));
        } else {
            TRY(number(q, s.part, at, &num));
            TRY(s.kind == LIB_R_SONG ? song_row(q, num, r) : s.kind == LIB_R_PLAYLIST ? q->lists->row(q, num, r) : name_row(q, s.kind, num, r));
        }
        ++*n;
    }
    return LQ_OK;
}

int lq_song(struct lib_reader *q, const struct lib_list *l, uint32_t row, uint32_t *num, struct lib_rec *rec)
{
    struct span s;
    TRY(span_of(q, l, &s));
    if (s.kind != LIB_R_SONG || row >= s.n) return LQ_EINVAL;
    TRY(number(q, s.part, s.first + row, num));
    return get(q, LI_SONGS, *num, rec, sizeof *rec);
}

int lq_row(struct lib_reader *q, uint32_t num, struct lib_row *r)
{
    *r = (struct lib_row){ 0 };
    return song_row(q, num, r);
}
int lq_name_row(struct lib_reader *q, unsigned kind, uint32_t num, struct lib_row *r)
{
    *r = (struct lib_row){ 0 };
    return name_row(q, kind, num, r);
}
int lq_rec(struct lib_reader *q, uint32_t num, struct lib_rec *rec) { return get(q, LI_SONGS, num, rec, sizeof *rec); }
uint32_t *lq_spare(struct lib_reader *q)
{
    q->have[2] = 0;                              /* (names: none of the three uses it) */
    return q->buf + 256;
}

int lq_folder(struct lib_reader *q, uint32_t num, struct li_folder *f, uint32_t *path, uint32_t max, uint32_t *depth)
{
    struct li_folder t;
    if (num >= lq_meta(q)->folders) return LQ_EINVAL;
    TRY(get(q, LI_FOLDERS, num, f, sizeof *f));
    *depth = li_depth(f);
    if (*depth > max) return LQ_EINVAL;
    t = *f;
    for (uint32_t i = *depth; i--;) {
        path[i] = t.name;
        TRY(get(q, LI_FOLDERS, t.parent, &t, sizeof t));
    }
    return LQ_OK;
}

/* ---- looking up */
static int same_id(const uint32_t a[2], const uint32_t b[2]) { return a[0] == b[0] && a[1] == b[1]; }
/* a name's number from its identity, or LIB_NOROW; the number of names: "unknown" */
static int name_of(struct lib_reader *q, unsigned kind, unsigned part, uint32_t names, const uint32_t id[2], uint32_t *num)
{
    struct li_name o;
    uint32_t u[2];
    *num = names;
    unknown_id(kind, u);
    if (same_id(id, u)) return LQ_OK;
    for (uint32_t i = 0; i < names; i++) {
        TRY(get(q, part, i, &o, sizeof o));
        if (same_id(o.id, id)) { *num = i; return LQ_OK; }
    }
    *num = LIB_NOROW;
    return LQ_OK;
}

int lq_named(struct lib_reader *q, uint32_t name, uint32_t *at, uint32_t *num)
{
    struct li_named e;
    uint32_t n = lq_meta(q)->songs;
    if (*at == LIB_NOROW) {
        /* the first entry not below `name` lies in lo .. hi. The hashes are spread evenly, so it is close to where its
           value says: that is tried first, in turn with the middle, which ends it however they lie */
        uint32_t lo = 0, hi = n;
        uint64_t from = 0, to = 1ull << 32;      /* what lies at lo and hi */
        for (unsigned turn = 0; lo < hi; turn++) {
            uint32_t i = lo + (hi - lo) / 2u;
            if (!(turn & 1u) && to > from) i = lo + (uint32_t)((uint64_t)(hi - lo - 1u) * ((name - from) >> 8) / (((to - from) >> 8) + 1u));
            TRY(get(q, LI_BY_NAME, i, &e, sizeof e));
            if (e.name < name) { lo = i + 1u; from = e.name; } else { hi = i; to = e.name; }
        }
        *at = lo;
    } else ++*at;
    if (*at >= n) return 0;
    TRY(get(q, LI_BY_NAME, *at, &e, sizeof e));
    if (e.name != name) return 0;
    if (e.num >= n) return LQ_EIO;
    *num = e.num;
    return 1;
}

int lq_match(struct lib_reader *q, const struct lq_file *f, uint32_t *num)
{
    uint32_t at = LIB_NOROW, n;
    int e, here = f->vol == lq_meta(q)->serial;
    *num = LIB_NOROW;
    while ((e = lq_named(q, f->name, &at, &n)) > 0) {
        struct lib_rec r;
        struct li_folder d;
        TRY(get(q, LI_SONGS, n, &r, sizeof r));
        if (r.size != f->size && !here) continue;
        TRY(get(q, LI_FOLDERS, r.folder, &d, sizeof d));
        uint64_t id = lib_song_id(d.id[0] | (uint64_t)d.id[1] << 32, r.name);
        if (f->id[0] == (uint32_t)id && f->id[1] == (uint32_t)(id >> 32)) { *num = n; return LQ_OK; }
        if (here && r.size == f->size && *num == LIB_NOROW) *num = n;
    }
    return e;
}

/* a pass through the records; a folder's songs lie together, so its entry is read once (in the names' buffer) */
static int song_of(struct lib_reader *q, const uint32_t id[2], uint32_t *num)
{
    const struct li_meta *m = lq_meta(q);
    *num = LIB_NOROW;
    for (uint32_t i = 0; i < m->songs; i++) {
        struct lib_rec c;
        struct li_folder f;
        TRY(get(q, LI_SONGS, i, &c, sizeof c));
        TRY(ix_read(q->x, LI_FOLDERS, c.folder * (uint32_t)sizeof f, &f, sizeof f, q->buf + 256u, &q->have[2]) ? LQ_EIO : LQ_OK);
        uint64_t h = lib_song_id(f.id[0] | (uint64_t)f.id[1] << 32, c.name);
        if ((uint32_t)h == id[0] && (uint32_t)(h >> 32) == id[1]) { *num = i; return LQ_OK; }
    }
    return LQ_OK;
}

int lq_find(struct lib_reader *q, const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row)
{
    const struct li_meta *m = lq_meta(q);
    struct span s;
    uint32_t n, num, one = 1, i, songs;
    struct lib_row r;
    struct li_run u;
    uint32_t v;
    int e;
    *row = LIB_NOROW;
    TRY(span_of(q, l, &s));
    TRY(length(q, &s, &n));
    if (hint < n) {
        TRY(lq_rows(q, l, hint, &one, &r, &songs));
        if (one && same_id(r.id, id)) { *row = hint; return LQ_OK; }
    }
    unsigned kind = s.kind & (unsigned)~RUNS;
    if (kind == LIB_R_PLAYLIST) return q->lists->find(q, id, row);
    if (kind == LIB_R_SONG) TRY(song_of(q, id, &num));
    else if (s.kind == (LIB_R_ALBUM | RUNS)) {
        TRY(no_album_id(q, l->list == LIB_L_ARTIST_ALBUMS ? l->a : l->b, r.id));
        num = m->albums;
        if (!same_id(r.id, id)) {
            TRY(name_of(q, kind, LI_ALBUMS, m->albums, id, &num));
            if (num == m->albums) return LQ_OK;  /* (everybody's songs without one: not a row here) */
        }
    } else TRY(name_of(q, kind, kind == LIB_R_ARTIST ? LI_ARTISTS : kind == LIB_R_ALBUM ? LI_ALBUMS : LI_GENRES,
                     kind == LIB_R_ARTIST ? m->artists : kind == LIB_R_ALBUM ? m->albums : m->genres, id, &num));
    if (num == LIB_NOROW) return LQ_OK;
    if (s.part == LI_ALBUMS || s.part == LI_GENRES) { if (num < n) *row = num; return LQ_OK; }
    if (s.kind == (LIB_R_ARTIST | RUNS)) {
        i = s.first;
        for (uint32_t k = 0; (e = next_artist(q, &s, &i, &u, &songs)) > 0; k++)
            if ((u.artist == LR_NONE ? m->artists : u.artist) == num) { *row = k; break; }
        return e < 0 ? e : LQ_OK;
    }
    for (i = 0; i < n; i++) {
        if (s.kind & RUNS) {
            TRY(get(q, s.part, s.first + i, &u, sizeof u));
            v = u.album == LR_NONE ? m->albums : u.album;
        } else TRY(number(q, s.part, s.first + i, &v));
        if (v == num) { *row = i; return LQ_OK; }
    }
    return LQ_OK;
}

int lq_letters(struct lib_reader *q, const struct lib_list *l, uint32_t first[LIB_LETTERS_N])
{
    static const uint8_t table[] = { [LIB_L_SONGS] = 1, [LIB_L_ARTISTS] = 2, [LIB_L_ALBUMS] = 3, [LIB_L_GENRES] = 4 };
    if (l->list < sizeof table && table[l->list]) {
        uint32_t t = (table[l->list] - 1u) * LIB_LETTERS_N;
        for (uint32_t i = 0; i < LIB_LETTERS_N; i++) TRY(get(q, LI_LETTERS, t + i, &first[i], 4));
        return 1;
    }
    struct span s;
    TRY(span_of(q, l, &s));
    if (l->list != LIB_L_GENRE_ARTISTS) return 0;
    uint32_t i = s.first, row = 0, songs, at = 0;
    struct li_run u;
    struct li_name o;
    int e;
    while ((e = next_artist(q, &s, &i, &u, &songs)) > 0 && u.artist != LR_NONE) {
        TRY(get(q, LI_ARTISTS, u.artist, &o, sizeof o));
        for (uint32_t c = o.text >> LI_YEAR & 63u; at <= c && at < LIB_LETTERS_N;) first[at++] = row;
        row++;
    }
    while (at < LIB_LETTERS_N) first[at++] = row;
    return e < 0 ? e : 1;
}

int lq_id(struct lib_reader *q, unsigned list, uint32_t num, uint32_t id[2])
{
    const struct li_meta *m = lq_meta(q);
    int ar = list == LIB_L_ARTISTS, al = list == LIB_L_ALBUMS;
    uint32_t n = ar ? m->artists : al ? m->albums : m->genres;
    struct li_name name;
    if (list == LIB_L_PLAYLISTS && q->lists) {
        struct lib_row r = { 0 };
        TRY(q->lists->row(q, num, &r));
        id[0] = r.id[0];
        id[1] = r.id[1];
        return LQ_OK;
    }
    if ((!ar && !al && list != LIB_L_GENRES) || num > n) return LQ_EINVAL;
    if (num == n) { unknown_id(ar ? LIB_R_ARTIST : al ? LIB_R_ALBUM : LIB_R_GENRE, id); return LQ_OK; }
    TRY(get(q, ar ? LI_ARTISTS : al ? LI_ALBUMS : LI_GENRES, num, &name, sizeof name));
    id[0] = name.id[0];
    id[1] = name.id[1];
    return LQ_OK;
}
