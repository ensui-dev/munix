/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library's names, each once and in order: see munix/names.h. */
#include "munix/names.h"
#include "munix/collate.h"
#include "munix/librec.h"

uint64_t nm_hash(uint64_t seed, const char *name)
{
    for (uint8_t c; (c = (uint8_t)*name) != 0; name++)
        seed = (seed ^ (c >= 'A' && c <= 'Z' ? c + 32u : c)) * 0x100000001b3ull;
    return seed;
}

void nm_trim(char *name)
{
    uint32_t a = 0, n = lr_strlen(name);
    while (name[a] && (uint8_t)name[a] <= ' ') a++;      /* (also what LI_READING would be taken for) */
    while (n > a && name[n - 1u] == ' ') n--;
    __builtin_memmove(name, name + a, n - a);
    name[n - a] = 0;
}

void nm_begin(struct nm_table *t)
{
    __builtin_memset(t, 0, sizeof *t);
    for (unsigned i = 0; i < NM_TABLE; i++) t->e[i].ent = NM_NONE;
}

void nm_add(struct nm_table *t, uint64_t hash, uint32_t ent)
{
    __builtin_memmove(&t->e[1], &t->e[0], sizeof t->e - sizeof t->e[0]);
    t->e[0].h[0] = (uint32_t)hash;
    t->e[0].h[1] = (uint32_t)(hash >> 32);
    t->e[0].ent = ent;
}

uint32_t nm_find(struct nm_table *t, uint64_t hash)
{
    uint32_t lo = (uint32_t)hash, hi = (uint32_t)(hash >> 32);
    for (unsigned i = 0; i < NM_TABLE; i++) {
        uint32_t ent = t->e[i].ent;
        if (ent == NM_NONE) break;
        if (t->e[i].h[0] != lo || t->e[i].h[1] != hi) continue;
        __builtin_memmove(&t->e[1], &t->e[0], i * sizeof t->e[0]);
        t->e[0].h[0] = lo;
        t->e[0].h[1] = hi;
        t->e[0].ent = ent;
        return ent;
    }
    return NM_NONE;
}

void nm_key(const char *name, uint64_t hash, uint8_t key[XS_KEY])
{
    col_key(name, key);
    for (unsigned i = NM_LETTERS; i < XS_KEY; i++, hash >>= 8) key[i] = (uint8_t)hash;
}

/* ---- the order. x's buffer: sector 0 xs_at's, sector 1 the pairs (entry, final number) on their way to the scratch area
   that the sort left free, from sector 2 on the different names of a run: their entries, their order, and in a short run their next letters */
#define PAIRS 64u                      /* to a sector */
struct order {
    struct xs *x;
    uint32_t npairs;
};

static int pair(struct order *o, uint32_t ent, uint32_t final)
{
    struct xs *x = o->x;
    uint32_t *b = (uint32_t *)(void *)(x->buf + 512u);
    b[o->npairs % PAIRS * 2u] = ent;
    b[o->npairs++ % PAIRS * 2u + 1u] = final < NM_MAX ? final : NM_LEFT;
    if (o->npairs % PAIRS) return XS_OK;
    return x->io->wr(x->io->ctx, x->area[!x->at] + o->npairs / PAIRS - 1u, 1, b) ? XS_EIO : XS_OK;
}

/* does the run that begins at i have at most `most` entries? */
static int is_short(struct xs *x, uint32_t i, uint32_t most, uint32_t letters, int *err)
{
    uint8_t key[XS_KEY];
    for (uint32_t j = i; j < x->n && j <= i + most; j++) {
        const struct xs_ent *e = xs_at(x, j);
        if (!e) { *err = 1; return 0; }
        if (j == i) __builtin_memcpy(key, e->key, XS_KEY);
        else if (__builtin_memcmp(e->key, key, letters)) return 1;
    }
    return x->n - i <= most;
}

int nm_order(struct xs *x, const struct nm_io *io, unsigned kind, uint32_t *names)
{
    uint32_t letters = kind == NM_TITLES ? XS_KEY : NM_LETTERS, cap = (x->nbuf - 2u) * 84u, few = cap / 3u;
    uint32_t *rep;
    uint16_t *ord;
    struct order o = { x, 0 };
    uint8_t key[XS_KEY], (*next)[NM_MORE] = (uint8_t (*)[NM_MORE])(void *)(x->buf + 1024u);
    int err = 0;
    *names = 0;
    for (uint32_t i = 0, j; i < x->n; i = j) {
        /* the run from i to j: names with the same first letters; k different ones */
        uint32_t k = 0, top = is_short(x, i, few, letters, &err) ? few : cap;
        if (err) return XS_EIO;
        rep = (uint32_t *)(void *)(x->buf + 1024u + (top == few ? few * NM_MORE : 0u));
        ord = (uint16_t *)(void *)(rep + top);
        for (j = i; j < x->n; j++) {
            const struct xs_ent *e = xs_at(x, j);
            if (!e) return XS_EIO;
            if (k && __builtin_memcmp(e->key, key, letters)) break;
            if (k && kind == NM_NAMES && !__builtin_memcmp(e->key, key, XS_KEY)) continue;     /* the same name again */
            if (k == top) break;
            __builtin_memcpy(key, e->key, XS_KEY);
            uint32_t num = e->num;
            if (top == few && k == 1u && io->more(io->ctx, rep[0], letters, next[0])) return XS_EIO;
            if (top == few && k && io->more(io->ctx, num, letters, next[k])) return XS_EIO;
            uint32_t lo = 0, hi = k;             /* its place among those before it, behind equal ones */
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2u;
                int c = top == few ? __builtin_memcmp(next[ord[mid]], next[k], NM_MORE) : 0;
                if (!c) c = io->cmp(io->ctx, rep[ord[mid]], num, &err);
                if (err) return XS_EIO;
                if (c <= 0) lo = mid + 1u;
                else hi = mid;
            }
            __builtin_memmove(ord + lo + 1, ord + lo, (k - lo) * sizeof *ord);
            ord[lo] = (uint16_t)k;
            rep[k++] = num;
        }
        for (uint32_t p = 0; p < k; p++) {
            int e = io->out(io->ctx, *names + p, rep[ord[p]], key);
            if (e) return e;
        }
        if (kind == NM_NAMES) {                  /* once more over the run: every entry's final number */
            uint32_t d = 0, p = 0;
            for (uint32_t m = i; m < j; m++) {
                const struct xs_ent *e = xs_at(x, m);
                if (!e) return XS_EIO;
                if (m == i || __builtin_memcmp(e->key, key, XS_KEY)) {
                    __builtin_memcpy(key, e->key, XS_KEY);
                    for (p = 0; ord[p] != d; p++) { }
                    d++;
                }
                if (pair(&o, e->num, *names + p)) return XS_EIO;
            }
        }
        *names += k;
    }
    if (o.npairs % PAIRS && x->io->wr(x->io->ctx, x->area[!x->at] + o.npairs / PAIRS, 1, x->buf + 512u)) return XS_EIO;
    return XS_OK;
}

int nm_map(struct xs *x, uint32_t first, uint32_t n, uint16_t *to)
{
    const uint32_t *b = (const uint32_t *)(const void *)(x->buf + 512u);
    for (uint32_t i = 0; i < x->n; i++) {
        if (i % PAIRS == 0 && x->io->rd(x->io->ctx, x->area[!x->at] + i / PAIRS, 1, x->buf + 512u)) return XS_EIO;
        uint32_t e = b[i % PAIRS * 2u];
        if (e >= first && e - first < n) to[e - first] = (uint16_t)b[i % PAIRS * 2u + 1u];
    }
    return XS_OK;
}
