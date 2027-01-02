/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* What apps keep: munix/appdata.h */
#include "munix/appdata.h"

#define MAGIC 0x3144414Du                        /* "MAD1" */
#define TEMP  "APPDATA.NEW"
struct head {                                    /* the first bytes of a head's sector, the rest is 0 */
    uint32_t magic, seq, n, data;                /* data: the bytes' CRC-32 */
    struct appdata_who who;
    uint32_t crc;                                /* of all before it */
};

static int same(const void *a, const void *b, uint32_t n)
{
    const uint8_t *p = a, *q = b;
    while (n--) if (*p++ != *q++) return 0;
    return 1;
}
static int same_name(const char *a, const char *b)               /* as the volumes compare names: capitals or not */
{
    for (;; a++, b++) {
        unsigned x = (uint8_t)*a, y = (uint8_t)*b;
        if (x - 'a' < 26u) x -= 32u;
        if (y - 'a' < 26u) y -= 32u;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

/* 1: *e is now the entry of that name in the folder *e was (root: cluster 0) */
static int look(const struct appdata *a, const char *name, unsigned dir)
{
    struct appdata_work *k = a->k;
    int r = a->f->opendir(a->v, &k->d, k->e.cluster ? &k->e : 0);
    if (r) return r;
    while ((r = a->f->readdir(&k->d, &k->e)) > 0)
        if ((k->e.attr & FS_ATTR_DIR) == dir && same_name(k->e.name, name)) return 1;
    return r;
}

/* the file's first sector. AD_NONE: there is none that can be used */
static int find(const struct appdata *a, uint32_t *lba)
{
    struct fs_extent x;
    uint32_t n = 0, all;
    a->k->e.cluster = 0;
    int r = look(a, a->f->home, FS_ATTR_DIR);
    if (r > 0) r = a->k->e.cluster ? look(a, APPDATA_NAME, 0) : 0;
    if (r <= 0) return r ? r : AD_NONE;
    if (a->k->e.size != AD_SECTORS * 512u) return AD_NONE;
    r = a->f->extents(a->v, &a->k->e, &x, 1, &n, &all);
    if (r == FS_ENOSPC || (!r && (n != 1u || x.sectors < AD_SECTORS))) return AD_NONE;
    *lba = x.lba;
    return r;
}

/* the app's halves among the heads, the newer one first. free: a place nobody has (AD_SLOTS: none) */
struct place { uint32_t slot, free; int have; uint8_t half[2], good[2]; struct head h[2]; };
static int heads(const struct appdata *a, uint32_t lba, uint32_t gen, const struct appdata_who *who, struct place *p)
{
    p->slot = p->free = AD_SLOTS;
    p->have = 0;
    for (uint32_t s = 0; s < AD_DATA; s += AD_HALF) {
        if (a->v->read(a->v->ctx, lba + s, AD_HALF, a->k->buf)) {
            uint32_t lost = 0;                   /* a cut can leave a sector that can't be read: only that half is lost */
            for (uint32_t i = 0; i < AD_HALF; i++)
                if (a->v->read(a->v->ctx, lba + s + i, 1, a->k->buf + 128u * i)) { a->k->buf[128u * i] = 0; lost++; }
            if (lost == AD_HALF) return FS_EIO;  /* the card itself */
        }
        if (a->v->gen != gen) return FS_ESTALE;
        for (uint32_t i = 0; i < AD_HALF; i += 2u) {
            const struct head *h[2] = { (const void *)&a->k->buf[128u * i], (const void *)&a->k->buf[128u * (i + 1u)] };
            uint8_t good[2];
            for (unsigned j = 0; j < 2u; j++)
                good[j] = h[j]->magic == MAGIC && h[j]->n <= APPDATA_MAX && a->f->crc(0, h[j], sizeof *h[j] - 4u) == h[j]->crc;
            unsigned first = good[1] && (!good[0] || (int32_t)(h[1]->seq - h[0]->seq) > 0);
            if (!good[0] && !good[1]) {
                if (p->free == AD_SLOTS) p->free = (s + i) / 2u;
            } else if (!p->have && same(h[first]->who.id, who->id, sizeof who->id)) {
                p->have = 1;
                p->slot = (s + i) / 2u;
                for (unsigned j = 0; j < 2u; j++) {
                    unsigned b = first ^ j;
                    p->half[j] = (uint8_t)b;
                    p->good[j] = good[b] && same(h[b]->who.id, who->id, sizeof who->id);
                    p->h[j] = *h[b];
                }
            }
        }
    }
    return 0;
}

/* the newest half whose bytes are whole, into buf. -1 in *j: none. Bytes that can't be read: an error only if the other half doesn't help,
   so that a card just pulled out never looks like one without the record */
static int newest(const struct appdata *a, uint32_t lba, uint32_t gen, const struct place *p, int *j)
{
    int e = 0;
    for (*j = 0; *j < 2; ++*j) {
        if (!p->good[*j]) continue;
        uint32_t at = AD_DATA + (2u * p->slot + p->half[*j]) * AD_HALF, n = p->h[*j].n;
        if (n && a->v->read(a->v->ctx, lba + at, (n + 511u) / 512u, a->k->buf)) { e = FS_EIO; continue; }
        if (a->v->gen != gen) return FS_ESTALE;
        if (a->f->crc(0, a->k->buf, n) == p->h[*j].data) return 0;
    }
    *j = -1;
    return e;
}

int appdata_load(const struct appdata *a, const struct appdata_who *who, void *dst, uint32_t max, uint32_t *n)
{
    struct place p;
    uint32_t lba = 0, gen = a->v->gen;
    int j, e = find(a, &lba);
    *n = 0;
    if (!e) e = heads(a, lba, gen, who, &p);
    if (e) return e;
    if (!p.have) return AD_NONE;
    if ((e = newest(a, lba, gen, &p, &j)) != 0) return e;
    if (j < 0) return AD_NONE;
    if (!a->yes && !same(p.h[j].who.sha, who->sha, sizeof who->sha)) return AD_OTHER;
    *n = p.h[j].n;
    if (*n > max) return FSW_EPARAM;
    const uint8_t *s = (const uint8_t *)a->k->buf;
    for (uint32_t i = 0; i < *n; i++) ((uint8_t *)dst)[i] = s[i];
    return AD_OK;
}

static int made(const struct appdata *a, struct fsw_file *f)     /* the file, made if it isn't there */
{
    struct appdata_work *k = a->k;
    k->e.cluster = 0;
    int r = look(a, a->f->home, FS_ATTR_DIR);
    if (r < 0) return r;
    if (!r && (r = a->f->mkdir(&k->w, 0, a->f->home, &k->e)) != 0) return r;
    struct fs_entry *home = &k->e;
    r = a->f->find(&k->w, home, APPDATA_NAME, f);
    if (!r && f->sectors == AD_SECTORS) return 0;
    if (!r || r == FSW_EPIECES || r == FSW_EPARAM) r = a->f->remove(&k->w, home, APPDATA_NAME);      /* not one of ours */
    if (r && r != FSW_ENOENT) return r;
    r = a->f->remove(&k->w, home, TEMP);         /* (a power cut, the last time) */
    if (r && r != FSW_ENOENT) return r;
    if ((r = a->f->create(&k->w, home, TEMP, AD_SECTORS, f)) != 0) return r;
    for (uint32_t i = 0; i < 128u * AD_HALF; i++) k->buf[i] = 0;
    for (uint32_t s = 0; s < AD_SECTORS && !r; s += AD_HALF) r = a->f->over(&k->w, f, s, AD_HALF, k->buf);
    if (!r) r = a->f->rename(&k->w, home, TEMP, APPDATA_NAME);
    if (r) (void)a->f->remove(&k->w, home, TEMP);
    return r;
}

int appdata_save(const struct appdata *a, const struct appdata_who *who, const void *src, uint32_t n)
{
    struct appdata_work *k = a->k;
    struct place p;
    struct fsw_file f;
    int j = -1;
    if (!a->write) return FSW_EROFS;
    if (n > APPDATA_MAX) return FSW_EPARAM;
    uint32_t gen = a->v->gen;
    int e = a->f->open(&k->w, a->v, a->write, k->buf, AD_HALF);
    if (!e) e = made(a, &f);
    if (!e) e = heads(a, f.lba, gen, who, &p);
    if (!e && p.have && (e = newest(a, f.lba, gen, &p, &j)) == FS_EIO) e = 0;    /* neither can be read: written anew */
    if (e) goto out;
    struct head h = { .magic = MAGIC, .n = n, .who = *who };
    uint32_t half = 0;
    if (!p.have) p.slot = p.free;
    if (p.slot == AD_SLOTS) { e = AD_FULL; goto out; }
    if (j >= 0) {                                /* the other half than the one that is whole */
        if (!a->yes && !same(p.h[j].who.sha, who->sha, sizeof who->sha)) { e = AD_OTHER; goto out; }
        half = p.half[j] ^ 1u;
    }
    if (p.have) h.seq = p.h[0].seq + 1u;         /* newer than any that looks good, whole or not */
    uint8_t *b = (uint8_t *)k->buf;
    for (uint32_t i = 0; i < n; i++) b[i] = ((const uint8_t *)src)[i];
    uint32_t sectors = (n + 511u) / 512u;
    for (uint32_t i = n; i < sectors * 512u; i++) b[i] = 0;
    h.data = a->f->crc(0, b, n);               /* of the copy: an app may change its own meanwhile */
    h.crc = a->f->crc(0, &h, sizeof h - 4u);
    if (n) e = a->f->over(&k->w, &f, AD_DATA + (2u * p.slot + half) * AD_HALF, sectors, b);
    if (e) goto out;
    for (uint32_t i = 0; i < 128u; i++) k->buf[i] = 0;
    *(struct head *)(void *)k->buf = h;
    e = a->f->over(&k->w, &f, 2u * p.slot + half, 1, k->buf);
out:
    a->f->close(&k->w);
    return e;
}
