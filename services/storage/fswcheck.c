// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) the MUNIX contributors
// A volume marked as not cleanly removed, looked at before it is written to: munix/fswcheck.h.
#include "munix/fswcheck.h"

#define NONE  0xFFFFFFFFu
#define AGAIN 2                                  /* no reads left in this step */

static uint32_t g16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t g32(const uint8_t *p) { return g16(p) | g16(p + 2) << 16; }
static int clus_ok(const struct fs_vol *v, uint32_t c) { return c >= 2u && c < v->clusters + 2u; }

static int rd(struct fsw_check *k, uint32_t lba, uint32_t n, void *b)
{
    if (!k->reads) return AGAIN;
    k->reads--;
    int e = k->v->read(k->v->ctx, lba, n, b);
    __asm volatile("" ::: "memory");
    return k->v->gen != k->w->vgen ? FSW_ESTALE : e ? FS_EIO : 0;
}

/* the FAT's entry of cluster c */
static int entry(struct fsw_check *k, uint32_t c, uint32_t *next)
{
    const struct fs_vol *v = k->v;
    uint32_t s = c / 128u;
    if (s >= v->fat_sectors) return FSW_EDIRTY;
    if (k->fat_at == NONE || s < k->fat_at || s - k->fat_at >= k->nwin) {
        uint32_t base = s - s % k->nwin, n = v->fat_sectors - base;
        k->fat_at = NONE;
        int e = rd(k, v->fat_lba + base, n < k->nwin ? n : k->nwin, k->fat);
        if (e) return e;
        k->fat_at = base;
    }
    *next = k->fat[c - k->fat_at * 128u];
    if (v->type == FS_FAT32) {
        *next &= 0x0FFFFFFFu;
        if (*next >= 0x0FFFFFF8u) *next = NONE;
    } else if (*next >= 0xFFFFFFF8u) {
        *next = NONE;
    }
    return 0;
}

/* exFAT: the bitmap's word that holds cluster c's bit */
static int word(struct fsw_check *k, uint32_t c, uint32_t *x)
{
    uint32_t s = (c - 2u) / 4096u, in = s;
    if (k->bits_at == NONE || s < k->bits_at || s - k->bits_at >= k->nbits) {
        const struct fs_extent *m = k->w->map, *end = m + k->w->nmap;
        while (m < end && in >= m->sectors) in -= m++->sectors;
        if (m == end) return FSW_EDIRTY;
        uint32_t n = m->sectors - in;
        k->bits_at = NONE;
        int e = rd(k, m->lba + in, n < k->nwin ? n : k->nwin, k->bits);
        if (e) return e;
        k->bits_at = s;
        k->nbits = n < k->nwin ? n : k->nwin;    /* (a piece of the bitmap may end inside the window) */
    }
    *x = k->bits[(c - 2u) / 32u - k->bits_at * 128u];
    return 0;
}

/* clusters c .. c + n - 1 belong to what is being followed */
static int met(struct fsw_check *k, uint32_t c, uint32_t n)
{
    if (k->collect) {
        for (uint32_t i = 0; i < k->nown; i++)
            if (c < k->own[i].c + k->own[i].n && k->own[i].c < c + n) return FSW_EDIRTY;     /* two of our own share it */
        k->owned += n;
        if (k->got && k->own[k->nown - 1u].c + k->own[k->nown - 1u].n == c) {
            k->own[k->nown - 1u].n += n;
        } else {
            if (k->nown == FSW_CHECK_OWN) return FSW_EPIECES;
            k->own[k->nown].c = c;
            k->own[k->nown++].n = n;
        }
    } else {
        k->seen += n;
        if (k->seen > k->v->clusters) return FSW_EDIRTY;     /* more than there are: a circle, or some are shared */
        for (uint32_t i = 0; i < k->nown; i++) {
            uint32_t a = c > k->own[i].c ? c : k->own[i].c;
            uint32_t b = c + n < k->own[i].c + k->own[i].n ? c + n : k->own[i].c + k->own[i].n;
            if (a < b) k->hits += b - a;
        }
    }
    k->got += n;
    return 0;
}

/* some of the chain; 1: more to do */
static int follow(struct fsw_check *k)
{
    int ex = k->v->type == FS_EXFAT, e;
    uint32_t x = NONE, next;
    if (k->run) {                                /* exFAT, in one piece: only the bitmap knows it */
        uint32_t i = k->c - 2u, n = 32u - (i & 31u), left = k->need - k->got;
        if (n > left) n = left;
        uint32_t m = (n == 32u ? NONE : (1u << n) - 1u) << (i & 31u);
        if ((e = word(k, k->c, &x))) return e;
        if ((x & m) != m) return FSW_EDIRTY;
        if ((e = met(k, k->c, n))) return e;
        k->c += n;
        if (n < left) return 1;
    } else {
        if (!clus_ok(k->v, k->c)) return FSW_EDIRTY;         /* free, bad or no cluster at all */
        if (ex && (e = word(k, k->c, &x))) return e;
        if ((e = entry(k, k->c, &next))) return e;
        if (!(x >> ((k->c - 2u) & 31u) & 1u) || !next) return FSW_EDIRTY;
        if ((e = met(k, k->c, 1))) return e;
        k->c = next;
        /* FAT32: to the end, also beyond the size, as all of it goes when the file is deleted */
        if (next != NONE && !(ex && k->got == k->need)) return 1;
        if (k->got < k->need) return FSW_EDIRTY;             /* shorter than the size */
    }
    k->follow = 0;
    return 1;
}

static uint32_t clusters_of(const struct fs_vol *v, uint32_t lo, uint32_t hi)
{
    if (hi >> 9) return NONE;                    /* 2 TiB and more */
    uint32_t s = (lo >> 9) + (hi << 23) + ((lo & 511u) != 0u);
    return s / v->spc + (s % v->spc != 0u);
}

static int set(struct fsw_check *k, uint32_t c, uint32_t need, int run, int folder)
{
    if (need > k->v->clusters || !clus_ok(k->v, c) || (run && (!need || c - 2u > k->v->clusters - need))) return FSW_EDIRTY;
    k->c = k->first = c;
    k->need = need;
    k->got = 0;
    k->run = run != 0;
    k->folder = folder != 0;
    k->follow = 1;
    return 1;
}

/* one record of the folder at the top; 1: more to do */
static int record(struct fsw_check *k)
{
    const struct fs_vol *v = k->v;
    uint32_t top = k->depth - 1u, rec = k->at[top].rec, next;
    int e;
    if (rec == v->spc * 16u) {                   /* the folder's next cluster (its chain was followed before) */
        if (!k->at[top].left) { k->depth--; return 1; }
        if (k->at[top].run) {
            next = k->at[top].c + 1u;
        } else {
            if ((e = entry(k, k->at[top].c, &next))) return e;
            if (next == NONE) { k->depth--; return 1; }
            if (!clus_ok(v, next)) return FSW_EDIRTY;
        }
        if (k->at[top].left != NONE) k->at[top].left--;
        k->at[top].c = next;
        k->at[top].rec = 0;
        return 1;
    }
    uint32_t lba = v->data_lba + (k->at[top].c - 2u) * v->spc + rec / 16u;
    if (k->dir_at != lba) {
        k->dir_at = NONE;
        if ((e = rd(k, lba, 1, k->dir))) return e;
        k->dir_at = lba;
    }
    const uint8_t *r = (const uint8_t *)k->dir + rec % 16u * 32u;
    k->at[top].rec++;
    if (!r[0]) { k->depth--; return 1; }         /* the end of the folder */
    if (v->type == FS_FAT32) {
        if (r[0] == 0xE5u || r[0] == '.' || (r[11] & 0x08u)) return 1;      /* deleted, . and .., long names, the label */
        uint32_t c = (g16(r + 20) << 16 | g16(r + 26)) & 0x0FFFFFFFu, size = g32(r + 28);
        int folder = (r[11] & FS_ATTR_DIR) != 0;
        if (!c) return size || folder ? FSW_EDIRTY : 1;
        return set(k, c, folder ? 0u : clusters_of(v, size, 0), 0, folder);
    }
    uint32_t t = r[0], c = g32(r + 20), n = clusters_of(v, g32(r + 24), g32(r + 28));
    if (!(t & 0x80u)) return 1;                  /* not in use */
    if (!(t & 0x40u)) {                          /* a new entry; of these only the bitmap and the case table have clusters */
        k->attr = t == 0x85u ? r[4] : 0u;
        return t == 0x81u || t == 0x82u ? set(k, c, n, 0, 0) : 1;
    }
    if (!(r[1] & 1u) || !c || !n) return 1;      /* its further parts: with clusters, if flag 0 says so */
    return set(k, c, n, r[1] & 2u, t == 0xC0u && (k->attr & FS_ATTR_DIR));
}

static int over(struct fsw_check *k, int e) { k->v = 0; return e; }

/* the chain set before, as one of our own, in one go */
static int own(struct fsw_check *k, int e)
{
    k->collect = 1;
    while (e == 1 && k->follow) {
        k->reads = 1;
        e = follow(k);
    }
    k->collect = 0;
    return e < 0 ? over(k, e) : 0;
}

int fsw_check_start(struct fsw_check *k, struct fsw *w, struct fs_vol *v, uint32_t *buf, uint32_t n)
{
    *k = (struct fsw_check){ .w = w, .v = v, .dir = buf, .dir_at = NONE, .fat_at = NONE, .bits_at = NONE };
    if (n < FSW_CHECK_MIN || w->v || !w->write) return over(k, FSW_EPARAM);
    k->nwin = v->type == FS_EXFAT ? (n - 1u) / 2u : n - 1u;
    k->fat = buf + 128;
    k->bits = k->fat + 128u * k->nwin;
    uint32_t x;
    k->reads = 1;
    int e = fs_state(v) != FS_READY || v->gen != w->vgen ? FSW_ESTALE : entry(k, 1, &x);
    if (!e && v->type == FS_FAT32 && !(k->fat[1] & 0x04000000u)) e = FSW_EDIRTY;
    if (e) return over(k, e);
    e = own(k, set(k, v->root, 0, 0, 0));
    if (e) return e;
    (void)set(k, v->root, 0, 0, 1);              /* the first thing the steps follow */
    return 0;
}

int fsw_check_own(struct fsw_check *k, const struct fs_entry *f)
{
    if (!k->v) return FSW_ESTALE;
    if (k->seen || k->got) return over(k, FSW_EPARAM);
    int folder = (f->attr & FS_ATTR_DIR) != 0;
    uint32_t n = clusters_of(k->v, (uint32_t)f->size, (uint32_t)(f->size >> 32));
    if (!f->cluster || (k->v->type == FS_EXFAT && !n)) return 0;                             /* empty */
    int e = own(k, set(k, f->cluster, folder && k->v->type == FS_FAT32 ? 0u : n, f->contiguous, 0));
    if (e) return e;
    (void)set(k, k->v->root, 0, 0, 1);
    return 0;
}

int fsw_check_step(struct fsw_check *k, uint32_t reads)
{
    if (!k->v) return FSW_ESTALE;
    k->reads = reads;
    for (;;) {
        int was = k->follow, e = was ? follow(k) : record(k);
        if (e == AGAIN) return 1;
        if (e < 0) return over(k, e);
        if (was && !k->follow && k->folder) {    /* a folder whose clusters are all right: into it */
            if (k->depth == FSW_CHECK_DEPTH) return over(k, FSW_EDIRTY);
            k->at[k->depth].c = k->first;
            k->at[k->depth].rec = 0;
            k->at[k->depth].run = k->run;
            k->at[k->depth++].left = k->need ? k->got - 1u : NONE;       /* (NONE: to the chain's end) */
        }
        if (!k->depth && !k->follow) break;
    }
    struct fsw *w = k->w;
    if (k->v->gen != w->vgen) return over(k, FSW_ESTALE);
    if (k->hits != k->owned) return over(k, FSW_EDIRTY);     /* something of ours is met twice: another file has it too */
    w->sound = w->v = k->v;
    w->sound_gen = w->vgen;
    return over(k, 0);
}
