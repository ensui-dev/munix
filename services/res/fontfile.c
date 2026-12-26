/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* MUNIX font files: munix/fontfile.h. */
#include <stdint.h>
#include "munix/fontfile.h"

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* sector n through the cache (least recently used out) */
static const uint8_t *sector(struct fontfile *f, uint32_t n)
{
    if (n >= f->sectors) return 0;
    struct ff_sector *lru = &f->cache[0];
    for (unsigned i = 0; i < f->ncache; i++) {
        struct ff_sector *c = &f->cache[i];
        if (c->used && c->n == n) {
            c->used = ++f->clock;
            f->hits++;
            return c->b;
        }
        if (c->used < lru->used) lru = c;
    }
    f->reads++;
    lru->used = 0;
    if (f->read(f->ctx, n, lru->b)) return 0;
    lru->n = n;
    lru->used = ++f->clock;
    return lru->b;
}

/* len bytes at byte offset off of the file into dst (they may cross sector boundaries) */
static int bytes(struct fontfile *f, uint32_t off, uint8_t *dst, unsigned len)
{
    while (len) {
        const uint8_t *s = sector(f, off / 512u);
        if (!s) return -1;
        unsigned at = off % 512u, n = 512u - at < len ? 512u - at : len;
        for (unsigned i = 0; i < n; i++) dst[i] = s[at + i];
        dst += n; off += n; len -= n;
    }
    return 0;
}

int ff_open(struct fontfile *f, ff_read_fn read, void *ctx, uint32_t sectors, struct ff_sector *cache,
            unsigned ncache)
{
    f->read = read;
    f->ctx = ctx;
    f->sectors = sectors;
    f->cache = cache;
    f->ncache = ncache;
    f->clock = f->reads = f->hits = 0;
    f->nstrikes = 0;
    for (unsigned i = 0; i < ncache; i++) cache[i].used = 0;
    if (ncache < 2) return -2;
    uint8_t h[32];
    if (bytes(f, 0, h, 32)) return -1;
    if (h[0] != 'M' || h[1] != 'X' || h[2] != 'F' || h[3] != 'N' || rd16(h + 4) != 1u || h[7] > FF_STRIKES) return -2;
    f->columns = h[6];
    for (unsigned k = 0; k < h[7]; k++) {
        uint8_t e[17];
        if (bytes(f, rd32(h + 8 + 4 * k), e, 17)) return -1;
        struct ff_strike *s = &f->strike[k];
        s->size = e[0]; s->bpp = e[1]; s->style = e[2]; s->weight = e[3];
        s->ascent = e[4]; s->descent = e[5]; s->line_h = e[6]; s->mask_bits = e[7];
        s->table = rd32(e + 8);
        s->count = rd32(e + 12);
        s->flags = e[16];
        if ((s->bpp != 1 && s->bpp != 4) || s->table % 512u) return -2;
    }
    f->nstrikes = h[7];
    return 0;
}

int ff_find(const struct fontfile *f, unsigned style, unsigned size)
{
    int best = -1;
    unsigned bd = ~0u;
    for (unsigned k = 0; k < f->nstrikes; k++) {
        if (f->strike[k].style != style) continue;
        unsigned d = f->strike[k].size > size ? f->strike[k].size - size : size - f->strike[k].size;
        if (d < bd) { bd = d; best = (int)k; }
    }
    return best;
}

int ff_glyph(struct fontfile *f, unsigned s, uint32_t cp, uint8_t *out, unsigned max)
{
    if (max < sizeof(struct ff_glyph_hdr)) return 0;
    struct ff_glyph_hdr *g = (struct ff_glyph_hdr *)(void *)out;
    *g = (struct ff_glyph_hdr){ .cp = cp, .flags = FF_MISSING };
    if (s >= f->nstrikes) return -2;
    const struct ff_strike *st = &f->strike[s];
    g->bpp = st->bpp;
    g->mask_bits = st->mask_bits;
    if (cp > 0xFFFFu) return (int)sizeof *g;
    uint8_t w[4];
    if (bytes(f, st->table + 4u * (cp >> 8), w, 4)) return -1;
    uint32_t blk = rd32(w);
    if (!blk) return (int)sizeof *g;
    if (blk % 512u) return -2;
    if (bytes(f, blk + 2u * (cp & 0xFFu), w, 2)) return -1;
    uint32_t at = rd16(w);
    if (!at) return (int)sizeof *g;
    uint8_t r[8];
    if (bytes(f, blk + at, r, 8)) return -1;
    unsigned len = rd16(r + 6), padded = (len + 3u) & ~3u;
    if (sizeof *g + padded > max) return 0;
    g->adv = r[0];
    g->dx = (int8_t)r[1];
    g->top = (int8_t)r[2];
    g->w = r[3];
    g->h = r[4];
    g->flags = 0;
    g->len = (uint16_t)padded;
    if (len && bytes(f, blk + at + 8u, out + sizeof *g, len)) return -1;
    for (unsigned i = len; i < padded; i++) out[sizeof *g + i] = 0;
    return (int)(sizeof *g + padded);
}
