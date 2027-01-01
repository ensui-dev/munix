/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library index's two copies: munix/idxfile.h. */
#include "munix/idxfile.h"
#include "munix/crc32.h"

#define MAGIC 0x5849584Du                        /* "MXIX" */
struct hdr {
    uint32_t magic, version, seq, copy, used, table_crc;
    struct ix_part part[IX_PARTS];
    uint32_t meta[IX_META / 4u], zero[29], crc;
};
_Static_assert(sizeof(struct hdr) == 512u, "a sector");

static uint32_t table_sectors(uint32_t copy) { return ((copy + IX_BLOCK - 1u) / IX_BLOCK + 127u) / 128u; }
static uint32_t data_at(uint32_t copy) { return 1u + table_sectors(copy); }
static uint32_t base(const struct ix *x, int c) { return c ? x->copy : 0u; }

static int good(const struct ix *x, const struct hdr *h)
{
    if (h->magic != MAGIC || h->version != IX_VERSION || h->copy != x->copy || !h->seq ||
        h->crc != munix_crc32(0, h, 508u) || h->used < data_at(x->copy) || h->used > x->copy) return 0;
    for (unsigned p = 0; p < IX_PARTS; p++) {
        const struct ix_part *q = &h->part[p];
        if (q->bytes && (q->at < data_at(x->copy) || q->at >= h->used || (q->bytes - 1u) / 512u >= h->used - q->at)) return 0;
    }
    return 1;
}

int ix_open(struct ix *x, const struct ix_io *io, uint32_t copy_sectors, uint32_t *buf)
{
    __builtin_memset(x, 0, sizeof *x);
    x->io = io;
    x->copy = copy_sectors;
    x->cur = -1;
    int lost = 0;
    for (int c = 0; c < 2; c++) {
        const struct hdr *h = (const struct hdr *)buf;
        if (io->rd(io->ctx, base(x, c), 1, buf)) { lost++; continue; }
        if (!good(x, h) || h->seq <= x->max_seq) continue;
        x->cur = (int8_t)c;
        x->seq = x->max_seq = h->seq;
        x->used = h->used;
        for (unsigned p = 0; p < IX_PARTS; p++) x->part[p] = h->part[p];
        for (unsigned i = 0; i < IX_META / 4u; i++) x->meta[i] = h->meta[i];
    }
    return lost == 2 ? IX_EIO : IX_OK;
}

int ix_read(const struct ix *x, unsigned part, uint32_t off, void *dst, uint32_t n, uint32_t *buf, uint32_t *have)
{
    if (x->cur < 0 || part >= IX_PARTS || off > x->part[part].bytes || n > x->part[part].bytes - off) return IX_ERANGE;
    uint8_t *d = dst;
    while (n) {
        uint32_t s = base(x, x->cur) + x->part[part].at + off / 512u, at = off % 512u, k = 512u - at < n ? 512u - at : n;
        if (*have != s + 1u) {
            *have = 0;
            if (x->io->rd(x->io->ctx, s, 1, buf)) return IX_EIO;
            *have = s + 1u;
        }
        __builtin_memcpy(d, (const uint8_t *)buf + at, k);
        d += k; off += k; n -= k;
    }
    return IX_OK;
}

int ix_check(struct ix *x, uint32_t *pos, uint32_t *buf)
{
    if (x->cur < 0) return IX_EBAD;
    uint32_t b = base(x, x->cur), first = data_at(x->copy), at = first + *pos * IX_BLOCK, want = 0;
    if (at >= x->used) return 0;
    uint32_t n = x->used - at < IX_BLOCK ? x->used - at : IX_BLOCK;
    if (x->io->rd(x->io->ctx, b + 1u + *pos / 128u, 1, buf)) return IX_EIO;
    want = buf[*pos % 128u];
    if (x->io->rd(x->io->ctx, b + at, n, buf)) return IX_EIO;
    if (munix_crc32(0, buf, n * 512u) != want) { x->cur = -1; return IX_EBAD; }
    ++*pos;
    return at + n < x->used;
}

int ix_begin(struct ix_w *w, struct ix *x, uint32_t *buf)
{
    __builtin_memset(w, 0, sizeof *w);
    w->x = x;
    w->to = x->cur == 0;
    w->next = data_at(x->copy);
    if (w->next >= x->copy) return IX_EFULL;
    __builtin_memset(buf, 0, 512);
    if (x->io->wr(x->io->ctx, base(x, w->to), 1, buf) || x->io->rd(x->io->ctx, base(x, w->to), 1, buf)) return IX_EIO;
    return buf[0] == MAGIC ? IX_EIO : IX_OK;
}

int ix_part_open(struct ix_s *s, struct ix_w *w, unsigned part, uint32_t sectors, uint32_t *buf)
{
    uint32_t left = w->x->copy - w->next;
    if (part >= IX_PARTS || w->part[part].at) return IX_ERANGE;
    if (w->next > w->x->copy || sectors > left || !left) return IX_EFULL;
    *s = (struct ix_s){ .w = w, .buf = buf, .wide = 1, .part = (uint8_t)part };
    w->part[part].at = w->next;
    w->next += sectors ? sectors : left;
    s->end = w->next;
    return IX_OK;
}

static int out(struct ix_s *s, uint32_t sector, uint32_t n)
{
    struct ix *x = s->w->x;
    return x->io->wr(x->io->ctx, base(x, s->w->to) + sector, n, s->buf) ? IX_EIO : IX_OK;
}

int ix_put(struct ix_s *s, const void *d, uint32_t n)
{
    const uint8_t *p = d;
    uint32_t first = s->w->part[s->part].at;
    if (n > (s->end - first) * 512u - s->bytes) return IX_EFULL;       /* (all or nothing) */
    s->crc = munix_crc32(s->crc, d, n);
    while (n) {
        uint32_t all = s->wide * 512u, at = s->bytes % all, k = all - at < n ? all - at : n;
        __builtin_memcpy((uint8_t *)s->buf + at, p, k);
        s->bytes += k; p += k; n -= k;
        if (s->bytes % all == 0 && out(s, first + s->bytes / 512u - s->wide, s->wide)) return IX_EIO;
    }
    return IX_OK;
}

int ix_part_close(struct ix_s *s)
{
    struct ix_w *w = s->w;
    struct ix_part *q = &w->part[s->part];
    uint32_t at = s->bytes % (s->wide * 512u), next = q->at + (s->bytes + 511u) / 512u, n = (at + 511u) / 512u;
    if (at) {
        __builtin_memset((uint8_t *)s->buf + at, 0, n * 512u - at);
        if (out(s, next - n, n)) return IX_EIO;
    }
    q->bytes = s->bytes;
    q->crc = s->crc;
    if (s->end == w->next) w->next = next;       /* the last one given out: the rest is free again */
    else {                                       /* else every sector up to the next part gets known contents */
        __builtin_memset(s->buf, 0, 512);
        for (; next < s->end; next++) if (out(s, next, 1)) return IX_EIO;
    }
    return IX_OK;
}

uint32_t ix_part_sector(const struct ix_w *w, unsigned part) { return base(w->x, w->to) + w->part[part].at; }

int ix_part_again(struct ix_s *s, struct ix_w *w, unsigned part, uint32_t *buf)
{
    if (part >= IX_PARTS || !w->part[part].at) return IX_ERANGE;
    *s = (struct ix_s){ .w = w, .buf = buf, .wide = 1, .part = (uint8_t)part };
    s->end = w->part[part].at + (w->part[part].bytes + 511u) / 512u;
    return IX_OK;
}

int ix_finish(struct ix_w *w, const uint32_t meta[IX_META / 4u], uint32_t *buf)
{
    struct ix *x = w->x;
    const struct ix_io *io = x->io;
    uint32_t b = base(x, w->to), first = data_at(x->copy), *tab = buf + 128, bcrc = 0, tcrc = 0, crc[IX_PARTS] = { 0 };
    __builtin_memset(tab, 0, 512);
    for (uint32_t s = first; s < w->next; s++) {
        uint32_t i = s - first, blk = i / IX_BLOCK;
        if (io->rd(io->ctx, b + s, 1, buf)) return IX_EIO;
        bcrc = munix_crc32(i % IX_BLOCK ? bcrc : 0u, buf, 512u);
        for (unsigned p = 0; p < IX_PARTS; p++) {
            const struct ix_part *q = &w->part[p];
            uint32_t o = (s - q->at) * 512u;
            if (s < q->at || !q->bytes || s - q->at > (q->bytes - 1u) / 512u) continue;
            crc[p] = munix_crc32(crc[p], buf, q->bytes - o < 512u ? q->bytes - o : 512u);
        }
        if (i % IX_BLOCK != IX_BLOCK - 1u && s + 1u != w->next) continue;
        tab[blk % 128u] = bcrc;
        if (blk % 128u != 127u && s + 1u != w->next) continue;
        if (io->wr(io->ctx, b + 1u + blk / 128u, 1, tab)) return IX_EIO;
        tcrc = munix_crc32(tcrc, tab, 512u);
        __builtin_memset(tab, 0, 512);
    }
    for (unsigned p = 0; p < IX_PARTS; p++) if (w->part[p].bytes && crc[p] != w->part[p].crc) return IX_EIO;
    uint32_t back = 0, nt = ((w->next - first + IX_BLOCK - 1u) / IX_BLOCK + 127u) / 128u;
    for (uint32_t t = 0; t < nt; t++) {
        if (io->rd(io->ctx, b + 1u + t, 1, buf)) return IX_EIO;
        back = munix_crc32(back, buf, 512u);
    }
    if (back != tcrc) return IX_EIO;

    struct hdr *h = (struct hdr *)buf;
    __builtin_memset(h, 0, sizeof *h);
    h->magic = MAGIC;
    h->version = IX_VERSION;
    h->seq = x->max_seq + 1u;
    h->copy = x->copy;
    h->used = w->next;
    h->table_crc = tcrc;
    for (unsigned p = 0; p < IX_PARTS; p++) h->part[p] = w->part[p];
    for (unsigned i = 0; i < IX_META / 4u; i++) h->meta[i] = meta[i];
    h->crc = munix_crc32(0, h, 508u);
    uint32_t want = h->crc;
    if (io->wr(io->ctx, b, 1, buf) || io->rd(io->ctx, b, 1, buf)) return IX_EIO;
    if (!good(x, h) || h->crc != want) return IX_EIO;
    x->cur = w->to;
    x->seq = x->max_seq = h->seq;
    x->used = h->used;
    for (unsigned p = 0; p < IX_PARTS; p++) x->part[p] = h->part[p];
    for (unsigned i = 0; i < IX_META / 4u; i++) x->meta[i] = h->meta[i];
    return IX_OK;
}
