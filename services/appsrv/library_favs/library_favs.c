/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The favourites as a list of the library. See munix/library_favs.h. */
#include "munix/library_favs.h"

_Static_assert(sizeof(struct lq_file) == sizeof(struct fav_rec) && __builtin_offsetof(struct lq_file, name) == __builtin_offsetof(struct fav_rec, name) &&
               __builtin_offsetof(struct lq_file, size) == __builtin_offsetof(struct fav_rec, size) && __builtin_offsetof(struct lq_file, vol) == __builtin_offsetof(struct fav_rec, vol) &&
               _Alignof(struct lq_file) >= _Alignof(struct fav_rec), "a file is asked for as a record");

static void file_of(const struct fav_rec *r, struct lq_file *f)
{
    *f = (struct lq_file){ .id = { (uint32_t)r->id, (uint32_t)(r->id >> 32) }, .name = r->name, .size = r->size, .vol = r->vol };
}
static int current(const struct library_favs *f)
{
    const struct fav_store *s = &f->fa->st;
    return f->seq == s->seq && f->order == s->order && f->changes == s->nchg;
}

#define STEP 16u                                 /* songs: a sector of the store, up to about 7 reads for each from elsewhere */
static int look(void *ctx, struct lib_reader *q, uint32_t lists, uint32_t *n)
{
    struct library_favs *f = ctx;
    const struct fav_store *s = &f->fa->st;
    uint32_t have = ~0u, *buf;
    int e = 0;
    if (f->lists == lists && current(f) && f->ready) return 0;
    if (!favapp_take(f->fa)) return LIBAPP_BUSY;
    if (f->lists != lists || !current(f)) {      /* from the start */
        f->lists = lists;
        f->seq = s->seq;
        f->order = s->order;
        f->changes = s->nchg;
        f->ready = 0;
        f->n = f->at = 0;
        __builtin_memset(f->show, 0, sizeof f->show);
    }
    uint32_t end = q ? fav_places(s) : 0;
    buf = q ? lq_spare(q) : 0;
    for (unsigned k = 0; f->at < end && k < STEP; k++, f->at++) {
        struct fav_rec r;
        struct lq_file at;
        uint32_t num = 0;
        int is = fav_place(s, f->at, &r, buf, &have);
        if (is > 0 && r.vol != lq_meta(q)->serial) {
            file_of(&r, &at);
            if (lq_match(q, &at, &num)) is = -1;
        }
        if (is < 0) { e = LQ_EIO; break; }
        if (!is || num == LIB_NOROW) continue;
        f->show[f->at / 32u] |= 1u << f->at % 32u;
        f->n++;
    }
    if (!e && f->at < end) e = LIBAPP_BUSY;
    if (!e) {
        f->ready = 1;
        *n = f->n;
        e = !f->said || f->said_lists != lists || f->said_order != s->order;     /* (else its changes were only written) */
        f->said = 1;
        f->said_lists = lists;
        f->said_order = s->order;
    }
    favapp_give(f->fa);
    return e;
}

static int row(void *ctx, uint32_t n, uint32_t upto, struct lq_file *to, uint32_t *buf)
{
    struct library_favs *f = ctx;
    const struct fav_store *s = &f->fa->st;
    struct fav_rec r;
    uint32_t have = ~0u;
    int newer = upto != ~0u, e = 0;
    if (!favapp_take(f->fa)) return LIBAPP_BUSY;
    if (!f->ready || !current(f)) e = LIBAPP_BUSY;       /* (changed since look()) */
    for (uint32_t i = fav_places(s); !e && i--;) {
        if (!(f->show[i / 32u] >> i % 32u & 1u)) continue;
        if (!newer && n--) continue;
        if (fav_place(s, i, &r, buf, &have) <= 0) { e = LQ_EIO; break; }
        if (newer) {
            if (r.order > upto) continue;
            newer = 0;                           /* (the records are in the order they were added) */
            if (n--) continue;
        }
        file_of(&r, to);
        e = 1;
    }
    favapp_give(f->fa);
    return e;
}

static uint32_t newest(void *ctx) { return ((struct library_favs *)ctx)->fa->st.order - 1u; }

static int are(void *ctx, const struct lq_file *l, unsigned n, uint32_t *is, uint32_t *buf)
{
    struct library_favs *f = ctx;
    if (!favapp_take(f->fa)) return LIBAPP_BUSY;
    int e = fav_find(&f->fa->st, (const struct fav_rec *)(const void *)l, n, is, buf);
    favapp_give(f->fa);
    return e ? LQ_EIO : LQ_OK;
}

static int set(void *ctx, const struct lq_file *l, unsigned what, uint32_t *is, uint32_t *why, uint32_t *buf)
{
    struct library_favs *f = ctx;
    if (!favapp_take(f->fa)) return LIBAPP_BUSY;
    *why = favapp_set(f->fa, (const struct fav_rec *)(const void *)l, what, is, buf);
    favapp_give(f->fa);
    return LQ_OK;
}

void library_favs_init(struct library_favs *f, struct favapp *fa, struct libapp *la)
{
    __builtin_memset(f, 0, sizeof *f);
    f->fa = fa;
    f->list = (struct libapp_favs){ f, look, row, newest, are, set };
    la->favs = &f->list;
}
