/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Kanji found by their readings: see munix/kanjiread.h. */
#include "munix/collate.h"
#include "munix/kanjiread.h"

#define KANA(b) (2u << 24 | (0x3040u + ((b) & 0x7Fu)))        /* a table's byte as col_next gives it */
#define REPEAT (3u << 24 | 0x3005u)                                   /* the kanji in front once more */

int kr_open(struct kanjiread *r)
{
    const uint16_t *h = r->top[0].h;
    r->k.n = r->turn = 0;
    for (uint32_t i = 0; i < KR_CACHE; i++) r->used[i] = 0;
    if (r->read(r->ctx, 0, &r->top[0]) || h[0] != 0x4B4Du || h[1] != 0x4452u || h[2] != 1u) return -1;
    r->head = h[3];
    r->sectors = h[4];
    if (!r->head || r->head > KR_HEAD || !r->sectors || 6u + r->sectors > r->head * 256u) return -1;
    for (uint32_t i = 1; i < r->head; i++) if (r->read(r->ctx, i, &r->top[i])) return -1;
    return 0;
}

static const uint8_t *sector(struct kanjiread *r, uint32_t i)
{
    for (uint32_t k = 0; k < KR_CACHE; k++) if (r->used[k] == i + 1u) return r->c[k].b;
    if (r->stop && *r->stop) return 0;
    uint32_t k = r->turn++ % KR_CACHE;
    r->used[k] = 0;
    if (r->read(r->ctx, r->head + i, &r->c[k])) return 0;
    r->used[k] = i + 1u;
    return r->c[k].b;
}

/* where the letters stand after the readings at p, begun at each place in `from`: bit i = i letters are there. Bit k->n: all */
static uint32_t go(const struct ls_text *k, uint32_t from, const uint8_t *p, uint32_t len)
{
    uint32_t to = 0;
    for (uint32_t at = 0, n; at < len; at += n) {
        for (n = 1; at + n < len && !(p[at + n - 1u] & 0x80u); n++) { }
        for (uint32_t f = from; f; f &= f - 1u) {
            uint32_t s = (uint32_t)__builtin_ctz(f), i = 0;
            for (; i < n && s + i < k->n; i++) {
                uint32_t c = KANA(p[at + i]), q = k->c[s + i];
                /* the last ku, ki, chi, tsu of a reading may have become a small tsu */
                if (c != q && !(q == KANA(0x24) && i && i + 1u == n && (c == KANA(0x0F) || c == KANA(0x0D) || c == KANA(0x21)))) break;
            }
            if (i == n || s + i == k->n) to |= 1u << (s + i);
        }
    }
    return to;
}

int kr_text(struct kanjiread *r, const struct ls_text *k)
{
    uint32_t i = 0, kana = 0;
    for (; i < k->n; i++) kana |= k->c[i] >> 24 == 2;
    if (!kana) return 0;
    for (i = 0; i < k->n && i < r->k.n && k->c[i] == r->k.c[i]; i++) { }
    if (i == k->n && i == r->k.n) return 1;
    r->k.n = 0;
    for (i = 0; i < KR_COUNT / 32u; i++) r->may[i] = 0;
    for (i = 0; i < r->sectors; i++) {
        const uint8_t *p = sector(r, i);
        if (!p) return 0;
        uint32_t c = r->top[(6u + i) / 256u].h[(6u + i) % 256u] - 1u;
        for (uint32_t a = 0; a + 2u < 512u && p[a] && a + 2u + p[a + 1u] <= 512u; a += 2u + p[a + 1u]) {
            c += p[a];
            if (c - KR_FIRST < KR_COUNT && go(k, 1, p + a + 2u, p[a + 1u])) r->may[(c - KR_FIRST) / 32u] |= 1u << (c % 32u);
        }
    }
    while (r->k.n < k->n) { r->k.c[r->k.n] = k->c[r->k.n]; r->k.n++; }      /* (no memcpy: nothing of the base is called by name) */
    return 1;
}

/* as go(), for the kanji c */
static uint32_t kanji(struct kanjiread *r, uint32_t from, uint32_t c)
{
    uint32_t lo = 0, hi = r->sectors;
    if (c - KR_FIRST >= KR_COUNT) return 0;
    if (!(r->may[(c - KR_FIRST) / 32u] >> (c % 32u) & 1u)) from &= ~1u;
    if (!from) return 0;
    while (hi - lo > 1u) {
        uint32_t m = (lo + hi) / 2u;
        if (r->top[(6u + m) / 256u].h[(6u + m) % 256u] <= c) lo = m; else hi = m;
    }
    const uint8_t *p = sector(r, lo);
    uint32_t v = r->top[(6u + lo) / 256u].h[(6u + lo) % 256u] - 1u;
    if (p) for (uint32_t a = 0; a + 2u < 512u && p[a] && a + 2u + p[a + 1u] <= 512u; a += 2u + p[a + 1u])
        if ((v += p[a]) == c) return go(&r->k, from, p + a + 2u, p[a + 1u]);
    return 0;
}

int kr_has(struct kanjiread *r, const char *s)
{
    struct col_walk w = { (const uint8_t *)s, 0, 0, 0 };
    uint32_t c, before = 0, word = 0, in = 0, all = 1u << r->k.n;
    int start = 1, got = 0;
    while ((c = r->next(&w, 0, &start)) != 0) {
        /* `word`, `in`: how many letters stand before this place, begun where a word does, and anywhere */
        uint32_t a = word | (uint32_t)start, b = in | 1u, na = 0, nb = 0, k = c == REPEAT ? before : c;
        for (uint32_t i = 0; i < r->k.n; i++) if (r->k.c[i] == c) { na |= (a >> i & 1u) << (i + 1u); nb |= (b >> i & 1u) << (i + 1u); }
        if (k >> 24 == 3) {
            uint32_t v = k & 0xFFFFFFu;
            nb |= kanji(r, b, v);
            if (nb) na |= kanji(r, a, v);
        }
        if (na & all) return 2;
        if (nb & all) got = 1;
        word = na;
        in = nb;
        before = k;
        start = 0;
    }
    return got;
}
