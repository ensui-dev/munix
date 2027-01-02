/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The UI app's glyph cache. See glyph_cache.h. */
#include <stdint.h>
#include "munix/glyph_cache.h"
#include "munix/svc_font.h"

#define HDR ((uint32_t)sizeof(struct fnt_glyph))
#define REC_STRIKE pad                           /* the record's pad byte keeps its strike */

/* ---- the service's own requests ---- */
#if !defined(GC_HOST)
static int32_t svc_info(uint32_t strike, uint32_t w[5])
{
    sys_msg m;
    int32_t r = fnt_info(FNT_ALL | strike, &m);   /* the whole list: the image's complete strikes too (F-5) */
    for (unsigned i = 0; i < 5; i++) w[i] = m.w[i + 1 < 6 ? i + 1 : 5];
    return r;
}
static int32_t svc_glyphs(uint32_t strike, const uint32_t *cps, uint32_t n, void *out, uint32_t size, uint32_t *bytes,
                          uint32_t *done)
{
    sys_msg m;
    int32_t r = fnt_glyphs(FNT_ALL | strike, cps, n, out, size, &m);
    *bytes = r == APP_OK ? m.w[1] : 0u;
    *done = r == APP_OK ? m.w[2] : 0u;
    return r;
}
static const struct gc_io svc_io = { svc_info, svc_glyphs };
#endif

static struct fnt_glyph *rec(struct gc *c, uint32_t off) { return (struct fnt_glyph *)(void *)(c->ring + off); }
static unsigned slot_of(uint32_t cp, unsigned s) { return ((cp * 2654435761u) >> 25 ^ s * 37u) & (GC_INDEX - 1u); }

static int find(struct gc *c, uint32_t cp, unsigned s)
{
    for (unsigned k = slot_of(cp, s), i = 0; i < GC_INDEX; i++, k = (k + 1u) & (GC_INDEX - 1u)) {
        if (!c->idx[k]) return -1;
        const struct fnt_glyph *g = rec(c, c->idx[k] - 1u);
        if (g->cp == cp && g->REC_STRIKE == s) return (int)k;
    }
    return -1;
}

/* the index slot k freed, the probe chain behind it closed up (linear probing's backward shift) */
static void unindex(struct gc *c, unsigned k)
{
    c->idx[k] = 0;
    for (unsigned j = (k + 1u) & (GC_INDEX - 1u); c->idx[j]; j = (j + 1u) & (GC_INDEX - 1u)) {
        const struct fnt_glyph *g = rec(c, c->idx[j] - 1u);
        unsigned home = slot_of(g->cp, g->REC_STRIKE);
        /* j's entry may move to k if its home is not in (k, j] (cyclically) */
        if ((j > k && (home <= k || home > j)) || (j < k && home <= k && home > j)) {
            c->idx[k] = c->idx[j];
            c->idx[j] = 0;
            k = j;
        }
    }
}

#define NOWRAP 0xFFFFFFFFu                       /* (a ring filled to its very end wraps at its size) */

#if defined(GC_HOST) && defined(GC_CHECK)
#include <stdio.h>
#include <stdlib.h>
/* the records from tail must lead to head (through the wrap), and count c->nrec */
static void walk(struct gc *c, const char *where)
{
    uint32_t at = c->tail, n = 0;
    int wrapped = c->wrap_at != NOWRAP;
    while (n < c->nrec) {
        if (wrapped && at == c->wrap_at) { at = 0; wrapped = 0; }
        if (at % 4u || at + HDR > c->ring_size) { printf("%s: record at %u (tail %u head %u wrap %u n %u/%u)\n", where,
                                                      at, c->tail, c->head, c->wrap_at, n, c->nrec); exit(3); }
        at += HDR + rec(c, at)->len;
        n++;
    }
    if (wrapped && at == c->wrap_at) at = 0;
    if (at != c->head) { printf("%s: walk ends at %u, head %u (tail %u wrap %u n %u)\n", where, at, c->head, c->tail,
                                c->wrap_at, c->nrec); exit(3); }
}
#define WALK(c, w) walk(c, w)
#else
#define WALK(c, w) ((void)0)
#endif

static void evict_one(struct gc *c)
{
    struct fnt_glyph *g = rec(c, c->tail);
    int k = find(c, g->cp, g->REC_STRIKE);
    if (k >= 0 && c->idx[k] - 1u == c->tail) unindex(c, (unsigned)k);
    c->tail += HDR + g->len;
    c->nrec--;
    c->evicted++;
    if (c->tail == c->wrap_at) { c->tail = 0; c->wrap_at = NOWRAP; }
    if (!c->nrec) { c->head = c->tail = 0; c->wrap_at = NOWRAP; }
    WALK(c, "evict");
}

/* n bytes in the ring (the oldest records go to make room); its offset */
static uint32_t alloc(struct gc *c, uint32_t n)
{
    for (;;) {
        if (!c->nrec) { c->head = c->tail = 0; c->wrap_at = NOWRAP; }
        if (c->wrap_at == NOWRAP) {                /* records in [tail, head) */
            if (c->head + n <= c->ring_size) break;
            if (c->nrec && n <= c->tail) { c->wrap_at = c->head; c->head = 0; break; }
            evict_one(c);
        } else {                                 /* records in [tail, c->wrap_at) and [0, head) */
            if (c->head + n <= c->tail) break;
            evict_one(c);
        }
    }
    uint32_t at = c->head;
    c->head += n;
    c->nrec++;
    return at;                                   /* (walked after the record is written: insert) */
}

static void insert(struct gc *c, const struct fnt_glyph *g, unsigned s)
{
    uint32_t n = HDR + g->len;
    if (n > c->ring_size || find(c, g->cp, s) >= 0) return;
    uint32_t at = alloc(c, n);
    uint8_t *d = c->ring + at;
    const uint8_t *src = (const uint8_t *)g;
    for (uint32_t i = 0; i < n; i++) d[i] = src[i];
    rec(c, at)->REC_STRIKE = (uint8_t)s;
    WALK(c, "insert");
    unsigned k = slot_of(g->cp, s);
    for (unsigned i = 0; i < GC_INDEX && c->idx[k]; i++) k = (k + 1u) & (GC_INDEX - 1u);
    if (c->idx[k]) {                             /* the index is full: drop the oldest, then try again */
        evict_one(c);
        insert(c, g, s);
        return;
    }
    c->idx[k] = (uint16_t)(at + 1u);
}

static void reset(struct gc *c)
{
    for (unsigned i = 0; i < GC_INDEX; i++) c->idx[i] = 0;
    c->head = c->tail = 0;
    c->wrap_at = NOWRAP;
    c->nrec = 0;
}

static int read_strikes(struct gc *c)
{
    uint32_t w[5];
    c->nstrikes = 0;
    for (unsigned s = 0; s < GC_STRIKES; s++) {
        if (c->io->info(s, w) || !w[0]) break;
        if (s == 0) c->gen = w[3];
        c->strike[s] = (struct gc_strike){ (uint8_t)w[1], (uint8_t)(w[1] >> 8), (uint8_t)(w[1] >> 16),
                                           (uint8_t)(w[1] >> 24), (uint8_t)w[2], (uint8_t)(w[2] >> 24) };
        c->font[s] = (struct ui_font){ (uint8_t)w[1], (uint8_t)(w[1] >> 8), (uint8_t)w[2], (uint8_t)(w[2] >> 8),
                                       (uint8_t)(w[2] >> 16), 0, 0, (uint8_t)(w[1] >> 24), 0, { .b = c->ring } };
        c->nstrikes = s + 1;
    }
    return c->nstrikes ? 0 : -1;
}

/* the image's strike flagged `flag` of font f's own style, size and weight; -1: none */
static int own(const struct gc *c, const struct ui_font *f, unsigned flag)
{
    unsigned style = f->bpp == 1 ? FNT_PIXEL : FNT_SMOOTH;
    for (unsigned s = 0; s < c->nstrikes; s++)
        if ((c->strike[s].flags & flag) && c->strike[s].style == style && c->strike[s].size == f->size &&
            c->strike[s].weight == f->weight)
            return (int)s;
    return -1;
}
/* may the image's own font have cp: Latin letters with marks, and the signs that go with them */
static int is_letter(uint32_t cp) { return (cp >= 0xA0u && cp < 0x250u) || (cp >= 0x1E00u && cp < 0x1F00u) || (cp >= 0x2010u && cp < 0x20D0u); }

/* the strike for code point cp in font f. A metrics-only font (a Large size, F-5) draws its built-in characters
   from the complete strike of its own style and size (D-039), and only from it. Any other lookup takes the strike of
   the font's style (1 bpp: pixel) at the closest size, else any, but never one of the image's: those hold only the
   built-in set and letters with marks (a Japanese character sent there would be missing) */
static int pick(const struct gc *c, const struct ui_font *f, uint32_t cp)
{
    unsigned style = f->bpp == 1 ? FNT_PIXEL : FNT_SMOOTH;
    if (ui_builtin_index(cp) >= 0) return own(c, f, FNT_COMPLETE);     /* (asked only for one whose lines are stored) */
    int best = -1;
    unsigned bd = ~0u;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (unsigned s = 0; s < c->nstrikes; s++) {
            if (c->strike[s].flags & (FNT_COMPLETE | FNT_LETTERS)) continue;
            if (!pass && c->strike[s].style != style) continue;
            unsigned d = c->strike[s].size > f->size ? c->strike[s].size - f->size : f->size - c->strike[s].size;
            if (d < bd) { bd = d; best = (int)s; }
        }
    return best;
}

static uint8_t fetch_buf[512] __attribute__((aligned(4)));   /* a request's reply (a few records at a time) */

/* the records for cps (n <= FNT_MAX) of strike s into the cache */
static void fetch(struct gc *c, unsigned s, const uint32_t *cps, uint32_t n)
{
    if (!c->ring) { c->wants = 1; return; }
    while (n) {
        uint32_t bytes = 0, done = 0;
        int32_t r = c->io->glyphs(s, cps, n, fetch_buf, sizeof fetch_buf, &bytes, &done);
        if (r && r != SYS_EINVAL) c->failed = 1;   /* a read failed: worth another try (SYS_EINVAL: that strike is gone,
                                                      a new font set tells when to ask again) */
        if (r || !done) return;
        c->fetches++;
        uint32_t at = 0;
        if (bytes > sizeof fetch_buf) bytes = sizeof fetch_buf;
        for (uint32_t i = 0; i < done && at + HDR <= bytes; i++) {
            const struct fnt_glyph *g = (const struct fnt_glyph *)(const void *)(fetch_buf + at);
            if (g->len & 3u || g->len > bytes - at - HDR) { c->failed = 1; return; }     /* (not a record: nothing of it is taken) */
            insert(c, g, s);
            at += HDR + g->len;
        }
        cps += done;
        n -= done;
    }
}

static int glyph(void *ctx, const struct ui_font *f, uint32_t cp, const struct ui_font **as, const struct ui_glyph **g)
{
    struct gc *c = ctx;
    int s = is_letter(cp) ? own(c, f, FNT_LETTERS) : -1, first = s >= 0;
    if (!first) s = pick(c, f, cp);
    uint32_t off;
    const struct fnt_glyph *r;
    for (;; first = 0, s = pick(c, f, cp)) {     /* (a letter the image's own font hasn't: from a volume's file) */
        if (s < 0) return 0;
        int k = find(c, cp, (unsigned)s);
        if (k < 0) {
            c->misses++;
            fetch(c, (unsigned)s, &cp, 1);
            k = find(c, cp, (unsigned)s);
            if (k < 0) return 0;
        } else {
            c->hits++;
        }
        off = c->idx[k] - 1u;
        r = rec(c, off);
        if (!(r->flags & FNT_MISSING)) break;
        if (!first) return 0;
    }
    struct ui_font *fo = &c->font[s];
    fo->columns = f->columns;                    /* the file was built for this board's order, as f */
    fo->mask_bits = (uint8_t)r->mask_bits;
    fo->bits.b = c->ring;
    uint32_t lines = off + HDR;
    c->g = (struct ui_glyph){ r->adv, r->dx, r->top, r->w, r->h,
                              (uint16_t)(r->bpp == 1 ? lines / (r->mask_bits == 32 ? 4u : 2u) : lines) };
    *as = fo;
    *g = &c->g;
    return 1;
}

/* the characters of str that font f lacks, fetched a request at a time, a pass per strike: those beyond the built-in set;
   for a metrics-only font (F-5) its built-in ones too, from its complete strike; letters with marks from the image's */
enum { P_OTHER, P_BUILTIN, P_LETTER };
static void prefetch_from(struct gc *c, const struct ui_font *f, const char *str, int pass)
{
    int builtin = pass == P_BUILTIN, letters = own(c, f, FNT_LETTERS);
    int s = pass == P_LETTER ? letters : pick(c, f, builtin ? 0x41u : 0x3042u);   /* (the strike for this pass's kind) */
    if (s < 0) return;
    uint32_t want[FNT_MAX], cp;
    uint32_t n = 0;
    while (ui_next_cp(&str, &cp)) {
        int b = ui_builtin_index(cp);
        if (cp == UI_CP_BAD || (b >= 0) != builtin || (builtin && (!f->glyph[b].w || !ui_is_stored(f, &f->glyph[b]))) ||
            (!builtin && (cp < 0x80u || (letters >= 0 && is_letter(cp)) != (pass == P_LETTER))) ||
            find(c, cp, (unsigned)s) >= 0)
            continue;
        int dup = 0;
        for (uint32_t i = 0; i < n && !dup; i++) dup = want[i] == cp;
        if (dup) continue;
        want[n++] = cp;
        if (n == FNT_MAX) { fetch(c, (unsigned)s, want, n); n = 0; }
    }
    if (n) fetch(c, (unsigned)s, want, n);
}
static void prefetch(void *ctx, const struct ui_font *f, const char *str)
{
    struct gc *c = ctx;
    prefetch_from(c, f, str, P_BUILTIN);
    prefetch_from(c, f, str, P_LETTER);
    prefetch_from(c, f, str, P_OTHER);
}

int gc_complete(const struct gc *c, const struct ui_font *f)
{
    return pick(c, f, 0x41u) >= 0;
}

static struct ui_font_ext ext;

void gc_lend(struct gc *c, uint8_t *ring, uint32_t size)
{
    c->ring = ring;
    c->ring_size = ring ? size & ~3u : 0;
    c->wants = 0;
    reset(c);
}

int gc_init(struct gc *c, const struct gc_io *io, uint8_t *ring, uint32_t size)
{
    gc_lend(c, ring, size);
#if defined(GC_HOST)
    c->io = io;
#else
    c->io = io ? io : &svc_io;
#endif
    c->hits = c->misses = c->fetches = c->evicted = 0;
    c->failed = c->due = c->tries = 0;
    ext = (struct ui_font_ext){ glyph, c, prefetch };
    int r = read_strikes(c);
    c->kept_gen = c->gen;                        /* (this set is the cache's own) */
    return r;
}

/* 1 if the font list has a strike from a volume's file (the card's or the internal one's): one without
   a flag (the image's own strikes all have one) */
static int volume_strike(const struct gc *c)
{
    uint32_t w[5];
    for (unsigned s = 0; s < GC_STRIKES; s++) {
        if (c->io->info(s, w) || !w[0]) return 0;
        if (!((w[2] >> 24) & (FNT_COMPLETE | FNT_LETTERS))) return 1;
    }
    return 0;
}

int gc_check(struct gc *c)
{
    uint32_t w[5];
    if (c->io->info(0, w) || w[3] == c->gen || w[3] == c->kept_gen) return 0;
    /* a set with no volume's file (it went: a card pulled): keep what is cached and the list as it was, as when no
       file answers at all, so the names on the screen stay drawn; a glyph not cached asks for a strike the list no
       longer has, which draws a box. The image's strikes stay first, so Large stays drawn. The next set with a
       volume's file starts over */
    if (!volume_strike(c)) {
        c->kept_gen = w[3];
        return 0;
    }
    reset(c);
    (void)read_strikes(c);
    c->kept_gen = c->gen;
    return 1;
}

#define AGAIN_MS 250u
#define AGAIN_TRIES 7u                           /* (250 ms << 7 = 32 s) */
int gc_again(struct gc *c, uint32_t ms, uint32_t *wait)
{
    if (!c->failed) {                            /* all there */
        c->due = c->tries = 0;
        return 0;
    }
    if (!c->due) {
        c->due = 1;
        c->again_ms = ms + (AGAIN_MS << c->tries);
    }
    int32_t left = (int32_t)(c->again_ms - ms);
    if (left > 0) {
        if ((uint32_t)left < *wait) *wait = (uint32_t)left;
        return 0;
    }
    c->failed = c->due = 0;
    if (c->tries < AGAIN_TRIES) c->tries++;
    return 1;
}

const struct ui_font_ext *gc_ext(struct gc *c) { (void)c; return &ext; }
