/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Sorting through scratch sectors: munix/extsort.h. A buffer full of entries is sorted in place (heap sort: no recursion,
 * no more RAM) and written as a run; then runs are merged, as many at a time as the buffer has sectors less one, from one
 * area to the other until one run is left. */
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
    if (x->io->wr(x->io->ctx, x->area[0] + (x->n - x->fill) / XS_PER, xs_sectors(x->fill), x->buf)) return XS_EIO;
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
static int merge(struct xs *x, uint32_t first, uint32_t k)
{
    uint32_t pos[16], end[16], from = x->area[x->at], to = x->area[x->at ^ 1u];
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
        *ent(ob, out % XS_PER) = *ent(x->buf + b * 512u, pos[b] % XS_PER);
        pos[b]++;
        if (pos[b] < end[b] && pos[b] % XS_PER == 0 &&
            x->io->rd(x->io->ctx, from + pos[b] / XS_PER, 1, x->buf + b * 512u)) return XS_EIO;
        if ((++out % XS_PER == 0 || !left) &&
            x->io->wr(x->io->ctx, to + (start + out - 1u) / XS_PER, 1, ob)) return XS_EIO;
        if (err) return XS_EIO;
    }
    return XS_OK;
}

int xs_end(struct xs *x)
{
    if (x->nbuf < XS_BUF_MIN) return XS_EFULL;
    if (x->fill && flush(x)) return XS_EIO;
    uint32_t ways = x->nbuf - 1u < 16u ? x->nbuf - 1u : 16u;
    while (x->run < x->n) {
        uint32_t runs = (x->n + x->run - 1u) / x->run;
        for (uint32_t r = 0; r < runs; r += ways)
            if (merge(x, r, runs - r < ways ? runs - r : ways)) return XS_EIO;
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
