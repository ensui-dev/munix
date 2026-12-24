/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A folder in name order, a chunk at a time: munix/pager.h. */
#include <stdint.h>
#include "munix/pager.h"

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

uint32_t pg_name_hash(const char *name)
{
    uint32_t h = 2166136261u;
    for (; *name; name++)
        h = (h ^ (uint32_t)up((unsigned char)*name)) * 16777619u;
    return h ? h : 1u;
}

static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }

/* ---- keys ---------------------------------------------------------------------------------------------------- */
/* an entry as the order sees it, without building its key: the bytes from the group's prefix on (m of them, whole
   characters), its group, its place; the full name's hash only when a comparison needs it */
struct view { const char *s, *full; unsigned m; uint32_t hash; uint16_t ord; uint8_t dir; };

static void view_of(struct view *v, const struct pager *p, const struct fs_entry *e, int dir, unsigned ord)
{
    unsigned lcp = p->lcp[dir], n = slen(e->name);
    if (lcp > n) lcp = n;
    v->s = e->name + lcp;
    v->m = fs_utf8_fit(v->s, PG_KEY - 1);
    v->full = e->name;
    v->hash = 0;
    v->ord = (uint16_t)ord;
    v->dir = (uint8_t)dir;
}

/* < 0: a before b (two stored keys) */
static int key_cmp(const struct pg_key *a, const struct pg_key *b)
{
    if (a->dir != b->dir) return a->dir ? -1 : 1;  /* folders first */
    const char *x = a->k, *y = b->k;
    while (*x && up((unsigned char)*x) == up((unsigned char)*y)) { x++; y++; }
    int c = up((unsigned char)*x) - up((unsigned char)*y);
    if (c) return c;
    if (a->hash != b->hash) return a->hash < b->hash ? -1 : 1;
    return (int)a->ord - (int)b->ord;
}

/* < 0: the entry before the stored key (the same order as key_cmp) */
static int view_cmp(struct view *v, const struct pg_key *k)
{
    if (v->dir != k->dir) return v->dir ? -1 : 1;
    unsigned i = 0;
    while (i < v->m && k->k[i] && up((unsigned char)v->s[i]) == up((unsigned char)k->k[i])) i++;
    int a = i < v->m ? up((unsigned char)v->s[i]) : 0, b = up((unsigned char)k->k[i]);
    if (a != b) return a - b;
    if (!v->hash) v->hash = pg_name_hash(v->full);   /* (only on a tie of the bytes) */
    if (v->hash != k->hash) return v->hash < k->hash ? -1 : 1;
    return (int)v->ord - (int)k->ord;
}

static void key_of(struct pg_key *k, struct view *v)
{
    unsigned i = 0;
    for (; i < v->m; i++) k->k[i] = v->s[i];
    for (; i < PG_KEY; i++) k->k[i] = 0;
    if (!v->hash) v->hash = pg_name_hash(v->full);
    k->hash = v->hash;
    k->ord = v->ord;
    k->dir = v->dir;
    k->pad = 0;
}

/* ---- the passes ---------------------------------------------------------------------------------------------- */
/* each listed entry in directory order: its view; 0 at the end, < 0 an fs error */
struct walk { struct pager *p; struct fs_dir *d; struct fs_entry *e; uint32_t listed; unsigned ord; int kind; };
static int walk_start(struct walk *w, struct pager *p, struct fs_dir *d, struct fs_entry *e)
{
    w->p = p; w->d = d; w->e = e; w->listed = 0; w->ord = 0; w->kind = 0;
    p->err = fs_opendir(p->vol, d, &p->folder);
    return p->err;
}
static int walk_next(struct walk *w, struct view *v)
{
    int r;
    while ((r = fs_readdir(w->d, w->e)) > 0) {
        w->ord++;
        int k = w->p->keep(w->e);
        if (!k) continue;
        if (w->listed++ >= w->p->max) continue; /* past the most listed (counted by pg_open) */
        w->kind = k;
        view_of(v, w->p, w->e, k == PG_FOLDER, w->ord);
        return 1;
    }
    w->p->err = r < 0 ? r : 0;
    return r;
}

static void sift_down(struct pg_slot *s, uint16_t *h, unsigned n, unsigned i)
{
    for (;;) {
        unsigned l = 2 * i + 1, r = l + 1, m = i;
        if (l < n && key_cmp(&s[h[l]].key, &s[h[m]].key) > 0) m = l;
        if (r < n && key_cmp(&s[h[r]].key, &s[h[m]].key) > 0) m = r;
        if (m == i) return;
        uint16_t t = h[i]; h[i] = h[m]; h[m] = t;
        i = m;
    }
}
static void sift_up(struct pg_slot *s, uint16_t *h, unsigned i)
{
    while (i) {
        unsigned q = (i - 1) / 2;
        if (key_cmp(&s[h[i]].key, &s[h[q]].key) <= 0) return;
        uint16_t t = h[i]; h[i] = h[q]; h[q] = t;
        i = q;
    }
}

/* the smallest per_page entries with lo <= key < hi and key > after (each NULL: no bound), sorted into out */
static int collect(struct pager *p, const struct pg_key *lo, const struct pg_key *hi, const struct pg_key *after,
                   struct pg_slot *out, struct fs_dir *d, struct fs_entry *e)
{
    struct walk w;
    int r = walk_start(&w, p, d, e);
    if (r) return r;
    uint16_t *h = p->heap;                       /* (the caller's: no state shared between pagers) */
    unsigned n = 0, cap = p->per_page;
    struct view v;
    while ((r = walk_next(&w, &v)) > 0) {
        if (lo && view_cmp(&v, lo) < 0) continue;
        if (hi && view_cmp(&v, hi) >= 0) continue;
        if (after && view_cmp(&v, after) <= 0) continue;
        int grow = n < cap;
        unsigned slot;
        if (grow) slot = n;                      /* a free slot, added at the heap's end */
        else if (view_cmp(&v, &out[h[0]].key) < 0) slot = h[0];   /* replaces the largest */
        else continue;
        struct pg_slot *o = &out[slot];
        key_of(&o->key, &v);
        unsigned m = fs_utf8_fit(e->name, PG_NAME - 1), i = 0;
        for (; i < m; i++) o->name[i] = e->name[i];
        o->name[i] = 0;
        o->cluster = e->cluster;
        o->size = e->size > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)e->size;
        o->contiguous = e->contiguous;
        o->kind = (uint8_t)w.kind;
        if (grow) { h[n] = (uint16_t)slot; sift_up(out, h, n); n++; }
        else sift_down(out, h, n, 0);
    }
    if (r < 0) return r;
    for (unsigned m = n; m > 1; m--) {           /* heap sort over the indices */
        uint16_t t = h[0]; h[0] = h[m - 1]; h[m - 1] = t;
        sift_down(out, h, m - 1, 0);
    }
    /* h ascending: place i gets slot h[i], in place (an earlier swap moved slot j to place h[j] when j < i) */
    for (unsigned i = 0; i < n; i++) {
        unsigned j = h[i];
        while (j < i) j = h[j];
        if (j != i) { struct pg_slot t = out[i]; out[i] = out[j]; out[j] = t; }
    }
    return (int)n;
}

int pg_open(struct pager *p, struct fs_vol *v, const struct fs_entry *folder, pg_keep_fn keep, unsigned per_page,
            uint32_t max, struct pg_key *samp, uint16_t *count, unsigned cap, uint16_t *heap, struct fs_dir *d,
            struct fs_entry *e)
{
    p->heap = heap;
    p->vol = v;
    p->folder = *folder;
    p->keep = keep;
    p->total = p->dirs = p->left_out = 0;
    p->max = max ? max : 1u;
    p->lcp[0] = p->lcp[1] = 0;
    p->per_page = (uint16_t)(per_page ? per_page : 1u);
    p->samp = samp;
    p->count = count;
    p->cap = (uint16_t)cap;
    p->nsamp = 0;
    p->piece_r = -1;
    /* pass 1: counts and each group's common prefix (the first name kept, cut down by every other one) */
    p->err = fs_opendir(v, d, folder);
    if (p->err)
        return p->err;
    char first[2][FS_NAME_MAX + 1];
    int have[2] = { 0, 0 }, r;
    while ((r = fs_readdir(d, e)) > 0) {
        int k = keep(e);
        if (!k) continue;
        if (p->total >= p->max) { p->left_out++; continue; }
        int g = k == PG_FOLDER;
        if (!have[g]) {
            unsigned n = slen(e->name);
            for (unsigned i = 0; i <= n; i++) first[g][i] = e->name[i];
            p->lcp[g] = (uint16_t)n;
            have[g] = 1;
        } else {
            unsigned i = 0, lim = p->lcp[g];
            while (i < lim && up((unsigned char)first[g][i]) == up((unsigned char)e->name[i])) i++;
            p->lcp[g] = (uint16_t)i;
        }
        p->total++;
        p->dirs += (uint32_t)g;
    }
    p->err = r < 0 ? r : 0;
    if (r < 0) return r;
    for (int g = 0; g < 2; g++)                  /* the key starts at a character's start */
        while (have[g] && p->lcp[g] && ((unsigned char)first[g][p->lcp[g]] & 0xC0u) == 0x80u) p->lcp[g]--;
    count[0] = (uint16_t)(p->total > 0xFFFFu ? 0xFFFFu : p->total);
    if (p->total <= p->per_page || !cap)
        return 0;                                /* one chunk: no samples */
    /* pass 2: samples, about two per chunk, by reservoir (a fixed seed), then sorted */
    uint32_t want = 2u * p->total / p->per_page;
    unsigned m = want < cap ? (unsigned)want : cap;
    struct walk w;
    struct view vw;
    uint32_t seed = 0x9E3779B9u ^ p->total, i = 0;
    if ((r = walk_start(&w, p, d, e)) != 0) return r;
    while ((r = walk_next(&w, &vw)) > 0) {
        uint32_t j = i;
        if (i >= m) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            j = seed % (i + 1u);
        }
        if (j < m) key_of(&samp[j], &vw);
        i++;
    }
    if (r < 0) return r;
    if (i < m) m = (unsigned)i;
    for (unsigned a = 1; a < m; a++) {           /* insertion sort: m is small */
        struct pg_key k = samp[a];
        unsigned b = a;
        while (b && key_cmp(&k, &samp[b - 1]) < 0) { samp[b] = samp[b - 1]; b--; }
        samp[b] = k;
    }
    p->nsamp = (uint16_t)m;
    /* pass 3: the entries of each range (range r: samp[r - 1] <= key < samp[r]) */
    for (unsigned q = 0; q <= m; q++) count[q] = 0;
    if ((r = walk_start(&w, p, d, e)) != 0) return r;
    while ((r = walk_next(&w, &vw)) > 0) {
        unsigned lo = 0, hi = m;                 /* the samples <= the entry */
        while (lo < hi) {
            unsigned mid = (lo + hi) / 2;
            if (view_cmp(&vw, &samp[mid]) >= 0) lo = mid + 1; else hi = mid;
        }
        if (count[lo] < 0xFFFFu) count[lo]++;
    }
    return r < 0 ? r : 0;
}

int pg_chunk(struct pager *p, uint32_t i, struct pg_slot *out, uint32_t *first, struct fs_dir *d, struct fs_entry *e)
{
    *first = i;
    if (i >= p->total)
        return 0;
    unsigned r = 0;
    uint32_t at = 0;                             /* the range holding i, and its first position */
    while (r < p->nsamp && at + p->count[r] <= i) { at += p->count[r]; r++; }
    const struct pg_key *lo = r ? &p->samp[r - 1] : 0, *hi = r < p->nsamp ? &p->samp[r] : 0;
    if (p->count[r] <= p->per_page) {
        *first = at;
        return collect(p, lo, hi, 0, out, d, e);
    }
    /* a range larger than a chunk: its pieces in order, from the last one read when that is before this one */
    uint32_t piece = (i - at) / p->per_page, k = 0;
    const struct pg_key *after = 0;
    if (p->piece_r == (int)r && p->piece_at >= at) {
        uint32_t done = (p->piece_at - at) / p->per_page;   /* the piece read last */
        if (done < piece) { k = done + 1u; after = &p->piece_last; }
    }
    int c = 0;
    for (; k <= piece; k++) {
        c = collect(p, lo, hi, after, out, d, e);
        if (c <= 0) return c;
        p->piece_r = (int)r;
        p->piece_at = at + k * p->per_page;
        p->piece_n = (uint32_t)c;
        p->piece_last = out[c - 1].key;
        after = &p->piece_last;
    }
    *first = at + piece * p->per_page;
    return c;
}
