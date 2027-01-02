/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Search in the library: see munix/libsearch.h. */
#include "munix/collate.h"
#include "munix/libsearch.h"
#include "munix/tags.h"

#define TRY(x) do { int e_ = (x); if (e_) return e_; } while (0)

/* the next character that counts, 0: the end. More are alike here than where names are sorted: signs, spaces and
   accents that stand alone don't count. Kana come without their marks from col_next */
uint32_t ls_char(struct col_walk *w, int signs, int *start)
{
    uint32_t c;
    while ((c = col_next(w)) != 0) {
        uint32_t v = c & 0xFFFFFFu;
        if (c >> 24 == 0 && !signs && !(v > '0' && v <= '9' + 1)) {              /* (col_next's signs are one up) */
            if (v != '\'' + 1 && v != 0x2019 + 1) *start = 1;                    /* (It's; but 'Hollows' after a space) */
            continue;
        }
        if (v >= 0x300 && v < 0x370) continue;
        break;
    }
    return c;
}
/* text that is all signs is looked for as it is */
uint32_t ls_text(struct ls_text *k, const char *s)
{
    k->more = 0;
    for (k->signs = 0; ; k->signs = 1) {
        struct col_walk w = { (const uint8_t *)s, 0, 0, 0 };
        while (*w.p == ' ') w.p++;
        for (k->n = 0; k->n < LS_MOST && (k->c[k->n] = ls_char(&w, k->signs, &(int){ 0 })) != 0; k->n++) { }
        if (k->n || k->signs) return k->n;
    }
}

/* 2: a word of s begins with it; 1: it is somewhere else in s (any: whichever comes first); 0 */
static int has(const struct ls_text *k, const char *s, int any)
{
    struct col_walk w = { (const uint8_t *)s, 0, 0, 0 };
    int start = 1, got = 0, no;
    for (uint32_t c; (c = ls_char(&w, k->signs, &start)) != 0; start = 0) {
        if (c != k->c[0]) continue;
        struct col_walk v = w;
        uint32_t i = 1;
        while (i < k->n && ls_char(&v, k->signs, &no) == k->c[i]) i++;
        if (i < k->n) continue;
        got = 1 + start;
        if (start || any) break;
    }
    return got;
}

/* whose text lies at `place`: the last song whose title isn't behind it brought it. 1 = *h; 0: a genre, "Various
   artists" (its text is the UI's), or a name that lies here once more (its number has another place) */
static int whose(struct lib_reader *q, uint32_t place, struct ls_hit *h)
{
    struct lib_rec r;
    struct li_name a;
    uint32_t lo = 0, hi = lq_meta(q)->songs;
    while (hi - lo > 1u) {
        uint32_t i = lo + (hi - lo) / 2u;
        TRY(lq_get(q, LI_SONGS, i, &r, sizeof r));
        if (lr_title(&r) <= place) lo = i; else hi = i;
    }
    TRY(lq_get(q, LI_SONGS, lo, &r, sizeof r));
    *h = (struct ls_hit){ LIB_R_SONG, lo };
    if (lr_title(&r) == place) return 1;
    uint32_t who = r.artist;
    if (r.album < lq_meta(q)->albums) {
        TRY(lq_get(q, LI_ALBUMS, r.album, &a, sizeof a));
        *h = (struct ls_hit){ LIB_R_ALBUM, r.album };
        if ((a.text & LR_TITLE_MAX) == place) return 1;
        if (a.link != who && a.link < lq_meta(q)->artists) {     /* the album's artist */
            uint32_t of = a.link;
            TRY(lq_get(q, LI_ARTISTS, of, &a, sizeof a));
            if ((a.text & LR_TITLE_MAX) == place) who = of;
        }
    }
    if (who >= lq_meta(q)->artists) return 0;
    TRY(lq_get(q, LI_ARTISTS, who, &a, sizeof a));
    *h = (struct ls_hit){ LIB_R_ARTIST, who };
    return (a.text & LR_TITLE_MAX) == place && who != lq_meta(q)->various;
}

int ls_next(struct lib_reader *q, const struct ls_text *k, unsigned kinds, uint32_t *at, uint32_t *sectors, struct ls_hit *h)
{
    static const uint8_t bit[] = { [LIB_R_SONG] = LS_SONGS, [LIB_R_ARTIST] = LS_ARTISTS, [LIB_R_ALBUM] = LS_ALBUMS };
    uint32_t end = lq_meta(q)->songs && k->n ? q->x->part[LI_TEXTS].bytes / 4u : 0, i = *at;
    uint32_t name = LIB_NOROW;                   /* where the name in front lies; its reading may follow */
    unsigned which = kinds & (LS_BEGINS | LS_WITHIN);
    int read = k->more && !k->signs && k->more->text(k->more->ctx, k);
    int had = 0;                                 /* 1: it has the letters, but no word of it begins with them; its reading may */
    while (i < end || had) {
        union { uint32_t w[TAGS_LIB_TEXT / 4u]; char s[TAGS_LIB_TEXT]; } t;
        uint32_t n = 0, w = 0, from = i;
        int reading = 0, got;
        if (i < end) {
            do {
                if (i % 128u == 0) {
                    if (!*sectors) { *at = name != LIB_NOROW ? name : from; return 0; }
                    --*sectors;
                }
                if (lq_get(q, LI_TEXTS, i++, &w, 4)) return LQ_EIO;
                if (n < TAGS_LIB_TEXT / 4u) t.w[n++] = w;
            } while (!((w - 0x01010101u) & ~w & 0x80808080u) && i < end);    /* (until a byte of it is zero) */
            t.s[n * 4u - 1u] = 0;
            reading = t.s[0] == LI_READING;
        }
        if (had && !reading) {                   /* the name in front has none: this text is the next one's */
            i = from;
            from = name;
            got = 1;
        } else {
            if (reading && name == LIB_NOROW) continue;          /* (its name was found: once is enough) */
            got = has(k, t.s, !which);
            if (read && !reading && got < (which ? 2 : 1)) {
                int g = k->more->has(k->more->ctx, t.s);
                if (g > got) got = g;
            }
            if (reading) { from = name; got |= had; }
            else if (which && got == 1) { name = from; had = 1; continue; }
            else if (!got) { name = from; continue; }
        }
        name = LIB_NOROW;
        had = 0;
        if (!got || (which && !(which & (got > 1 ? LS_BEGINS : LS_WITHIN)))) continue;
        int e = whose(q, from, h);
        if (e < 0) return e;
        if (e && (kinds & bit[h->kind])) { *at = i; return 1; }
    }
    *at = LIB_NOROW;
    return 0;
}

int ls_rows(struct lib_reader *q, struct lib_search *s, struct lib_row *r, uint32_t *n) { return ls_rows_by(q, s, r, n, 0); }
int ls_rows_by(struct lib_reader *q, struct lib_search *s, struct lib_row *r, uint32_t *n, const struct ls_more *more)
{
    struct ls_text k;
    struct ls_hit h = { 0 };
    uint32_t most = *n, left = LS_SLICE;
    int e;
    *n = 0;
    s->text[sizeof s->text - 1u] = 0;
    (void)ls_text(&k, s->text);
    k.more = more;
    while (*n < most) {
        if ((e = ls_next(q, &k, s->kinds, &s->at, &left, &h)) <= 0) return e;
        TRY(h.kind == LIB_R_SONG ? lq_row(q, h.num, r) : lq_name_row(q, h.kind, h.num, r));
        if (h.kind == LIB_R_ARTIST && !r->songs) continue;       /* (only on others' albums: not in the list of artists) */
        r++;
        ++*n;
    }
    return LQ_OK;
}
