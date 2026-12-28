/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Sorting through scratch sectors: munix/extsort.h. A buffer full of entries is sorted in place (heap sort: no recursion,
 * no more RAM) and written as a run; then runs are merged from one area to the other until one run is left: in as few
 * passes as the buffer allows, and with what that leaves of it for writing several sectors at once. */
#include "munix/extsort.h"

static struct xs_ent *ent(uint8_t *buf, uint32_t i)      /* entry i of a buffer of sectors */
{
    return (struct xs_ent *)(void *)(buf + i / XS_PER * 512u + i % XS_PER * sizeof(struct xs_ent));
}

static int before(struct xs *x, const struct xs_ent *a, const struct xs_ent *b, int *err)
{
    for (uint32_t i = 0; i < XS_KEY; i++)
        if (a->key[i] != b->key[i]) return a->key[i] < b->key[i];
    int c = x->io->tie ? x->io->tie(x->io->ctx, a->num, b->num, err) : 0;
    return c ? c < 0 : a->num < b->num;
}

static int sort_buf(struct xs *x, uint32_t n)
{
    int err = 0;
    for (uint32_t end = n, root = n / 2u; end > 1u && !err;) {
        struct xs_ent t;
        if (root) t = *ent(x->buf, --root);
        else { t = *ent(x->buf, --end); *ent(x->buf, end) = *ent(x->buf, 0); }
        uint32_t i = root;
        for (uint32_t c; (c = 2u * i + 1u) < end; i = c) {
            if (c + 1u < end && before(x, ent(x->buf, c), ent(x->buf, c + 1u), &err)) c++;
            if (!before(x, &t, ent(x->buf, c), &err)) break;
            *ent(x->buf, i) = *ent(x->buf, c);
        }
        *ent(x->buf, i) = t;
    }
    return err ? XS_EIO : XS_OK;
}

void xs_begin(struct xs *x, const struct xs_io *io, uint32_t area0, uint32_t area1, uint32_t area_sectors, void *buf,
              uint32_t buf_sectors)
{
    *x = (struct xs){ .io = io, .area = { area0, area1 }, .cap = area_sectors * XS_PER, .buf = buf, .nbuf = buf_sectors,
                      .run = buf_sectors * XS_PER };
}

static int flush(struct xs *x)                    /* the buffer's entries as a run behind those written */
{
    if (sort_buf(x, x->fill)) return XS_EIO;
    uint32_t to = x->area[0] + (x->n - x->fill) / XS_PER, all = xs_sectors(x->fill);
    for (uint32_t s = 0; s < all; s += XS_WIDE)
        if (x->io->wr(x->io->ctx, to + s, all - s < XS_WIDE ? all - s : XS_WIDE, x->buf + s * 512u)) return XS_EIO;
    x->fill = 0;
    return XS_OK;
}

int xs_add(struct xs *x, const uint8_t key[XS_KEY], uint32_t num)
{
    if (x->n >= x->cap) return XS_EFULL;
    if (x->fill == x->run && flush(x)) return XS_EIO;
    struct xs_ent *e = ent(x->buf, x->fill++);
    for (uint32_t i = 0; i < XS_KEY; i++) e->key[i] = key[i];
    e->num = num;
    x->n++;
    return XS_OK;
}

/* the runs first, first + 1, ... (k of them, x->run entries each) into one, at the same place of the other area */
static int merge(struct xs *x, uint32_t first, uint32_t k, uint32_t wide)
{
    uint32_t pos[XS_WAYS], end[XS_WAYS], from = x->area[x->at], to = x->area[x->at ^ 1u];
    uint32_t start = first * x->run, left = 0, out = 0;
    uint8_t *ob = x->buf + k * 512u;
    int err = 0;
    for (uint32_t r = 0; r < k; r++) {
        pos[r] = start + r * x->run;
        end[r] = pos[r] + x->run < x->n ? pos[r] + x->run : x->n;
        left += end[r] - pos[r];
        if (x->io->rd(x->io->ctx, from + pos[r] / XS_PER, 1, x->buf + r * 512u)) return XS_EIO;
    }
    while (left--) {
        uint32_t b = k;
        for (uint32_t r = 0; r < k; r++)
            if (pos[r] < end[r] && (b == k || before(x, ent(x->buf + r * 512u, pos[r] % XS_PER),
                                                     ent(x->buf + b * 512u, pos[b] % XS_PER), &err))) b = r;
        *ent(ob, out % (wide * XS_PER)) = *ent(x->buf + b * 512u, pos[b] % XS_PER);
        pos[b]++;
        if (pos[b] < end[b] && pos[b] % XS_PER == 0 &&
            x->io->rd(x->io->ctx, from + pos[b] / XS_PER, 1, x->buf + b * 512u)) return XS_EIO;
        if (++out % (wide * XS_PER) == 0 || !left) {
            uint32_t of = (out - 1u) / (wide * XS_PER) * wide;       /* (a run begins with a sector) */
            if (x->io->wr(x->io->ctx, to + start / XS_PER + of, xs_sectors(out) - of, ob)) return XS_EIO;
        }
        if (err) return XS_EIO;
    }
    return XS_OK;
}

static unsigned after(uint32_t runs, uint32_t ways)          /* the passes until one is left */
{
    unsigned n = 0;
    for (; runs > 1u; n++) runs = (runs + ways - 1u) / ways;
    return n;
}
int xs_end(struct xs *x)
{
    if (x->nbuf < XS_BUF_MIN) return XS_EFULL;
    if (x->fill && flush(x)) return XS_EIO;
    uint32_t most = x->nbuf - 1u < XS_WAYS ? x->nbuf - 1u : XS_WAYS;
    while (x->run < x->n) {
        uint32_t runs = (x->n + x->run - 1u) / x->run, ways = 2;
        while (ways < most && after(runs, ways) > after(runs, most)) ways++;
        uint32_t wide = x->nbuf - ways < XS_WIDE ? x->nbuf - ways : XS_WIDE;
        for (uint32_t r = 0; r < runs; r += ways)
            if (merge(x, r, runs - r < ways ? runs - r : ways, wide)) return XS_EIO;
        x->run *= ways;
        x->at ^= 1u;
    }
    x->have = 0;
    return XS_OK;
}

const struct xs_ent *xs_at(struct xs *x, uint32_t i)
{
    uint32_t s = i / XS_PER;
    if (x->have != s + 1u) {
        x->have = 0;
        if (x->io->rd(x->io->ctx, x->area[x->at] + s, 1, x->buf)) return 0;
        x->have = s + 1u;
    }
    return ent(x->buf, i % XS_PER);
}

int xs_get(struct xs *x, uint32_t i, uint32_t *num)
{
    if (i >= x->n) return XS_EFULL;
    const struct xs_ent *e = xs_at(x, i);
    if (!e) return XS_EIO;
    *num = e->num;
    return XS_OK;
}
