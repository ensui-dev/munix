/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The favourites' store: munix/favs.h. */
#include <stdint.h>
#include "munix/favs.h"
#include "munix/crc32.h"

#define HDR_MAGIC 0x5646584du                    /* "MXFV" */
#define LOG_MAGIC 0x4c46584du                    /* "MXFL" */
#define LOG_AT    (1u + FAV_MAX / FAV_PER_SECT)  /* a half's first log sector */
#define SEQ_JUMP  64u                            /* past anything an unreadable sector could hold */
#define TRIES     3u
#define TIDY_AT   (FAV_LOG - FAV_PEND)           /* log sectors used from which on the list moves: room is left for what waits */

struct hdr { uint32_t magic, version, seq, count, rec_crc, order, log_bad, zero[120], crc; };
struct logs { uint32_t magic, seq, place, zero; struct fav_rec r; uint32_t pad[115], crc; };
_Static_assert(sizeof(struct fav_rec) == 32u && sizeof(struct hdr) == 512u && sizeof(struct logs) == 512u,
               "the stored formats");
_Static_assert(2u * FAV_HALF == AREA_FAV_COUNT && FAV_LOG <= 16u, "two halves fill the piece");

enum { MV_NONE, MV_HEADER_OFF, MV_RECORDS, MV_CHANGES, MV_LOG, MV_HEADER };

static uint32_t half_at(int h) { return h ? FAV_HALF : 0u; }

static int same(const struct fav_rec *a, const struct fav_rec *b)
{
    if (a->id == b->id && (a->size == b->size || a->vol == b->vol)) return 1;
    return a->name == b->name && a->size == b->size && a->vol == b->vol;
}

/* r is taken away by a change from i up to n */
static int removed(const struct fav_store *f, const struct fav_rec *r, unsigned i, unsigned n)
{
    for (; i < n; i++)
        if ((f->chg[i].flags & FAV_F_REMOVE) && same(&f->chg[i], r)) return 1;
    return 0;
}

static int rd(const struct fav_store *f, uint32_t s, void *buf)
{
    int e = f->a->read(f->a->ctx, s, 1, buf);
    return e == AREA_EIO ? f->a->read(f->a->ctx, s, 1, buf) : e;    /* (one retry) */
}

static uint32_t crc_of(const void *sect) { return munix_crc32(0, sect, 508u); }

/* f->out written to sector s, and read back into it: 0 = it is there */
static int put(struct fav_store *f, uint32_t s)
{
    uint32_t want = munix_crc32(0, f->out, 512u);
    int e = f->a->write(f->a->ctx, s, 1, f->out);
    if (!e) e = rd(f, s, f->out);
    if (e || munix_crc32(0, f->out, 512u) != want) { f->errors++; return -1; }
    return 0;
}

/* ---- opening --------------------------------------------------------------------------------------------------- */
/* the half's header into f->in: 1 valid, 0 not, < 0 unreadable */
static int header(struct fav_store *f, int h)
{
    const struct hdr *k = (const struct hdr *)f->in;
    if (rd(f, half_at(h), f->in)) return -1;
    return k->magic == HDR_MAGIC && k->crc == crc_of(k) && k->seq && (k->version != FAV_VERSION || k->count <= FAV_MAX);
}

/* the log of half h: its valid entries that carry seq into chg[]; every sequence seen counts for max_seq. Returns the
   sectors that could not be read */
static unsigned read_log(struct fav_store *f, int h, uint32_t seq)
{
    const struct logs *k = (const struct logs *)f->in;
    unsigned lost = 0;
    f->nchg = f->log_next = 0;
    for (unsigned i = 0; i < FAV_LOG; i++) {
        if (rd(f, half_at(h) + LOG_AT + i, f->in)) { lost++; continue; }
        if (k->magic != LOG_MAGIC || k->crc != crc_of(k) || k->place != i) continue;
        if (k->seq > f->max_seq) f->max_seq = k->seq;
        if (k->seq != seq || (f->log_bad >> i & 1u)) continue;
        f->log_next = (uint8_t)(i + 1u);
        if (k->r.order >= f->order) f->order = k->r.order + 1u;
        /* a write that seemed to fail and landed after all is there twice, one after the other */
        if (f->nchg && !__builtin_memcmp(&f->chg[f->nchg - 1u], &k->r, sizeof k->r)) continue;
        f->chg[f->nchg++] = k->r;
    }
    f->kept = f->nchg;
    return lost;
}

/* an added song counts when no later change takes it away */
static int added(const struct fav_store *f, unsigned i, unsigned n)
{
    return !(f->chg[i].flags & FAV_F_REMOVE) && !removed(f, &f->chg[i], i + 1u, n);
}

/* the records of half h, checked against its header; counts the favourites. 0 ok, -1 wrong, -2 unreadable */
static int read_records(struct fav_store *f, int h, uint32_t count, uint32_t want)
{
    uint32_t crc = 0;
    const struct fav_rec *r = (const struct fav_rec *)f->in;
    f->total = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (i % FAV_PER_SECT == 0) {
            uint32_t n = count - i < FAV_PER_SECT ? count - i : FAV_PER_SECT;
            if (rd(f, half_at(h) + 1u + i / FAV_PER_SECT, f->in)) return -2;
            crc = munix_crc32(crc, f->in, n * sizeof *r);
        }
        if (!removed(f, &r[i % FAV_PER_SECT], 0, f->nchg)) f->total++;
    }
    for (unsigned i = 0; i < f->nchg; i++) f->total += (uint32_t)added(f, i, f->nchg);
    return crc == want ? 0 : -1;
}

void fav_open(struct fav_store *f, const struct area *a)
{
    __builtin_memset(f, 0, sizeof *f);
    f->a = a;
    f->cur = -1;
    if (!a || a->sectors < 2u * FAV_HALF) { f->rdonly = 1; return; }
    struct { uint32_t version, seq, count, crc, order; uint16_t bad; int ok; } h[2];
    unsigned lost = 0, unread = 0;
    for (int i = 0; i < 2; i++) {
        const struct hdr *k = (const struct hdr *)f->in;
        h[i].ok = header(f, i);
        if (h[i].ok < 0) lost++;
        if (h[i].ok <= 0) continue;
        h[i].version = k->version; h[i].seq = k->seq; h[i].count = k->count; h[i].crc = k->rec_crc;
        h[i].order = k->order; h[i].bad = (uint16_t)k->log_bad;
        if (k->seq > f->max_seq) f->max_seq = k->seq;
    }
    if (lost == 2u) { f->rdonly = 1; return; }   /* a failure of the flash, not a cut: write over nothing */
    /* the later half first; the other one's log is read too, for the sequences in it */
    int first = h[1].ok > 0 && (h[0].ok <= 0 || h[1].seq > h[0].seq);
    for (int t = 0; t < 2; t++) {
        int i = t ? !first : first;
        f->order = 0;
        f->log_bad = 0;
        if (f->cur >= 0) break;
        if (h[i].ok > 0 && h[i].version != FAV_VERSION) { f->rdonly = 1; f->nchg = f->kept = 0; f->total = 0; return; }
        if (h[i].ok <= 0) { lost += read_log(f, i, 0); f->force = 1; continue; }
        f->order = h[i].order;
        f->log_bad = h[i].bad;
        lost += read_log(f, i, h[i].seq);
        int e = read_records(f, i, h[i].count, h[i].crc);
        if (e) { f->force = 1; unread += e == -2; continue; }
        f->cur = (int8_t)i;
        f->seq = h[i].seq;
        f->count = h[i].count;
        break;
    }
    if (f->cur < 0 && unread) f->rdonly = 1;     /* a list is there and can't be read: write over nothing */
    if (f->cur < 0) { f->nchg = f->kept = f->log_next = 0; f->total = f->order = 0; f->log_bad = 0; }
    else {                                       /* the sequences in the other half's log */
        uint8_t n = f->nchg, next = f->log_next;
        struct logs *k = (struct logs *)f->in;
        int o = !f->cur;
        for (unsigned i = 0; i < FAV_LOG; i++)
            if (rd(f, half_at(o) + LOG_AT + i, f->in)) lost++;
            else if (k->magic == LOG_MAGIC && k->crc == crc_of(k) && k->seq > f->max_seq) f->max_seq = k->seq;
        f->nchg = f->kept = n;
        f->log_next = next;
        if (h[o].ok < 0) f->force = 1;
    }
    if (lost) f->max_seq += SEQ_JUMP;
}

/* ---- asking ---------------------------------------------------------------------------------------------------- */
/* record i of the current half; buf holds its sector (*have: which one, ~0 = none) */
static const struct fav_rec *record(const struct fav_store *f, uint32_t i, uint32_t *buf, uint32_t *have)
{
    uint32_t s = i / FAV_PER_SECT;
    if (*have != s) {
        if (rd(f, half_at(f->cur) + 1u + s, buf)) return 0;
        *have = s;
    }
    return (const struct fav_rec *)buf + i % FAV_PER_SECT;
}

int fav_find(const struct fav_store *f, const struct fav_rec *song, unsigned n, uint32_t *is, uint32_t *buf)
{
    uint32_t have = ~0u;
    *is = 0;
    for (uint32_t i = 0; i < f->count; i++) {
        const struct fav_rec *r = record(f, i, buf, &have);
        if (!r) return FAV_EIO;
        for (unsigned j = 0; j < n; j++)
            if (!(*is >> j & 1u) && same(r, &song[j]) && !removed(f, r, 0, f->nchg)) *is |= 1u << j;
    }
    for (unsigned i = 0; i < f->nchg; i++)
        if (added(f, i, f->nchg))
            for (unsigned j = 0; j < n; j++)
                if (same(&f->chg[i], &song[j])) *is |= 1u << j;
    return FAV_OK;
}

int fav_place(const struct fav_store *f, uint32_t i, struct fav_rec *out, uint32_t *buf, uint32_t *have)
{
    const struct fav_rec *r;
    if (i >= f->count) {
        r = &f->chg[i - f->count];
        if (!added(f, i - f->count, f->nchg)) return 0;
    } else {
        if (!(r = record(f, i, buf, have))) return FAV_EIO;
        if (removed(f, r, 0, f->nchg)) return 0;
    }
    *out = *r;
    return 1;
}

int fav_next(const struct fav_store *f, uint32_t *pos, struct fav_rec *out, uint32_t *buf)
{
    uint32_t have = ~0u;
    int e = 0;
    while (*pos < fav_places(f) && (e = fav_place(f, *pos, out, buf, &have)) >= 0)
        if (++*pos, e) return 1;
    return e;
}

int fav_set(struct fav_store *f, const struct fav_rec *song, int on, uint32_t *buf)
{
    uint32_t n = 0, pos = 0;
    struct fav_rec r;
    int e;
    while ((e = fav_next(f, &pos, &r, buf)) > 0)
        if (same(&r, song)) n++;                 /* (several records can be this song: its copies, added apart) */
    if (e < 0) return e;
    if (on ? n != 0 : n == 0) return FAV_OK;
    if (on && f->total >= FAV_MAX) return FAV_EFULL;
    if ((unsigned)(f->nchg - f->kept) >= FAV_PEND) return FAV_EBUSY;
    r = *song;
    r.order = f->order++;
    r.flags = on ? 0u : FAV_F_REMOVE;
    r.zero = 0;
    f->chg[f->nchg++] = r;
    f->total = on ? f->total + 1u : f->total - n;
    return FAV_OK;
}

/* ---- writing --------------------------------------------------------------------------------------------------- */
static void clear_out(struct fav_store *f) { __builtin_memset(f->out, 0, sizeof f->out); }

static int can_log(const struct fav_store *f)
{
    /* (force, after TRIES moves: the other half can't be replaced; better into this one's log than nowhere) */
    return f->cur >= 0 && f->log_next < FAV_LOG && (!f->force || f->fails >= TRIES);
}

static int move_failed(struct fav_store *f)
{
    f->mv = MV_NONE;
    if (f->fails < 255u) f->fails++;
    return FAV_RETRY;
}

/* the records in f->out (mv_out of them so far) written when their sector is full, or at the end; 0 = go on */
static int flush(struct fav_store *f, int end)
{
    uint32_t n = f->mv_out % FAV_PER_SECT, s;
    if (!f->mv_out || (n && !end)) return 0;
    if (!n && end) return 0;                     /* (written when it filled up) */
    if (!n) n = FAV_PER_SECT;
    s = half_at(!f->cur) + 1u + (f->mv_out - 1u) / FAV_PER_SECT;
    f->mv_crc = munix_crc32(f->mv_crc, f->out, n * sizeof(struct fav_rec));
    int e = put(f, s);
    clear_out(f);
    return e;
}

static int take(struct fav_store *f, const struct fav_rec *r)
{
    ((struct fav_rec *)f->out)[f->mv_out % FAV_PER_SECT] = *r;
    f->mv_out++;
    return flush(f, 0);
}

/* a step of the move to the other half: its header off, the records, the changes, its log emptied, its header.
   (With no half yet, cur = -1: !cur is 0, and count is 0.) */
static int move(struct fav_store *f)
{
    int to = !f->cur;
    struct hdr *k = (struct hdr *)f->out;
    switch (f->mv) {
    case MV_HEADER_OFF:
        /* first, so that a half that was unreadable and comes back is not taken for a later state */
        clear_out(f);
        if (put(f, half_at(to)) && ++f->mv_try < TRIES) return FAV_MORE;
        clear_out(f);
        f->mv_try = 0;
        f->mv = MV_RECORDS;
        return FAV_MORE;
    case MV_RECORDS:
        if (f->mv_in < f->count) {
            uint32_t have = ~0u;
            do {
                const struct fav_rec *r = record(f, f->mv_in, f->in, &have);
                if (!r) return move_failed(f);
                f->mv_in++;
                if (!removed(f, r, 0, f->mv_nchg) && take(f, r)) return move_failed(f);
            } while (f->mv_in < f->count && f->mv_in % FAV_PER_SECT);
            return FAV_MORE;
        }
        f->mv_in = 0;
        f->mv = MV_CHANGES;
        /* fall through */
    case MV_CHANGES:
        while (f->mv_in < f->mv_nchg) {
            struct fav_rec r = f->chg[f->mv_in];
            if (added(f, f->mv_in++, f->mv_nchg)) {
                if (take(f, &r)) return move_failed(f);
                if (f->mv_out % FAV_PER_SECT == 0) return FAV_MORE;
            }
        }
        if (flush(f, 1)) return move_failed(f);
        f->mv_in = 0;
        f->mv_bad = 0;
        f->mv = MV_LOG;
        return FAV_MORE;
    case MV_LOG:
        /* emptied, not only outdated: a sequence could come again after this half's header is lost */
        clear_out(f);
        if (put(f, half_at(to) + LOG_AT + f->mv_in)) {
            if (++f->mv_try < TRIES) return FAV_MORE;
            f->mv_bad |= (uint16_t)(1u << f->mv_in);
        }
        f->mv_try = 0;
        if (++f->mv_in < FAV_LOG) return FAV_MORE;
        f->mv = MV_HEADER;
        return FAV_MORE;
    default:
        clear_out(f);
        k->magic = HDR_MAGIC;
        k->version = FAV_VERSION;
        k->seq = f->mv_seq;
        k->count = f->mv_out;
        k->rec_crc = f->mv_crc;
        k->order = f->order;
        k->log_bad = f->mv_bad;
        k->crc = crc_of(k);
        if (put(f, half_at(to))) {
            if (++f->mv_try < TRIES) return FAV_MORE;
            f->force = 1;                        /* it may be there after all: nothing may go into this half's log */
            return move_failed(f);
        }
        f->cur = (int8_t)to;
        f->seq = f->mv_seq;
        f->count = f->mv_out;
        f->log_bad = f->mv_bad;
        f->nchg = (uint8_t)(f->nchg - f->mv_nchg);
        __builtin_memmove(f->chg, f->chg + f->mv_nchg, f->nchg * sizeof f->chg[0]);
        f->kept = f->log_next = f->force = f->fails = 0;
        f->mv = MV_NONE;
        f->moves++;
        return FAV_MORE;
    }
}

int fav_work(struct fav_store *f)
{
    if (f->rdonly) return fav_unkept(f) ? FAV_NEVER : FAV_IDLE;
    while (f->log_next < FAV_LOG && (f->log_bad >> f->log_next & 1u)) f->log_next++;
    int log = fav_unkept(f) && can_log(f);
    /* a change goes first: the move starts again later (not at its header, which may be there already) */
    if (log && f->mv != MV_HEADER) f->mv = MV_NONE;
    if (!f->mv && !log) {
        /* no half yet: an empty one is made ahead, so that the first favourite takes one sector as any other */
        if (!fav_unkept(f) && (f->cur < 0 ? f->fails >= TRIES : f->log_next < TIDY_AT)) return FAV_IDLE;
        f->mv = MV_HEADER_OFF;
        f->mv_try = 0;
        f->mv_nchg = f->nchg;
        f->mv_in = f->mv_out = f->mv_crc = 0;
        f->mv_seq = ++f->max_seq;
    }
    if (f->mv) {
        int e = move(f);
        return e != FAV_MORE || fav_unkept(f) ? e : f->mv ? FAV_TIDY : FAV_IDLE;
    }
    struct logs *k = (struct logs *)f->out;
    uint32_t s = f->log_next++;                  /* (a sector that fails is not used again) */
    clear_out(f);
    k->magic = LOG_MAGIC;
    k->seq = f->seq;
    k->place = s;
    k->r = f->chg[f->kept];
    k->crc = crc_of(k);
    if (put(f, half_at(f->cur) + LOG_AT + s)) return FAV_RETRY;
    f->kept++;
    return fav_unkept(f) ? FAV_MORE : f->log_next >= TIDY_AT ? FAV_TIDY : FAV_IDLE;
}

int fav_flush(struct fav_store *f)
{
    for (unsigned t = 0; fav_unkept(f) && t < 2u * TRIES;) {
        int e = fav_work(f);
        if (e == FAV_NEVER) break;
        if (e == FAV_RETRY) t++;
    }
    while (f->mv == MV_HEADER && !f->rdonly) (void)move(f);   /* (it may be there already: finished, at most TRIES) */
    f->mv = MV_NONE;
    return !fav_unkept(f);
}
