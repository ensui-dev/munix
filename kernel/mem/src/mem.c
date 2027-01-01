/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Memory that changes hands: munix/mem.h. */
#include "munix/mem.h"
#include "munix/port.h"
#ifndef MEM_CHECK
#include "config.h"
#define MEM_CHECK CFG_KERNEL_MEM_CHECK
#endif

#define PATTERN 0xDEC0ADDEu

static void fill(uintptr_t at, uint32_t bytes, uint32_t v)
{
    for (uint32_t *w = (uint32_t *)at, *e = w + bytes / 4u; w < e; w += 4) { w[0] = v; w[1] = v; w[2] = v; w[3] = v; }
}

/* before it is handed on: was it written to since? (pieces never given back yet hold the pattern too: mem_pool_init) */
static void check(struct mem_pool *p, uintptr_t at, uint32_t bytes)
{
    for (const uint32_t *w = (const uint32_t *)at, *e = w + bytes / 4u; w < e; w++)
        if (*w != PATTERN) {
            p->scribbles++;
            p->scribble_at = (uintptr_t)w;
            return;
        }
}

void mem_pool_init(struct mem_pool *p, uintptr_t base, uint32_t bytes, uint8_t *own, const struct mem_holder *who, unsigned holders)
{
    *p = (struct mem_pool){ .base = base, .steps = bytes / MEM_STEP, .own = own, .who = who,
                            .holders = (uint8_t)(holders < MEM_HOLDERS ? holders : MEM_HOLDERS) };
    for (uint32_t i = 0; i < p->steps; i++) own[i] = 0;
    if (MEM_CHECK) fill(base, p->steps * MEM_STEP, PATTERN);
}

static int known(const struct mem_pool *p, unsigned id) { return id && id < p->holders; }

/* at..at+bytes as steps: 0, or -1 when it isn't whole steps of this pool */
static int range(const struct mem_pool *p, uintptr_t at, uint32_t bytes, uint32_t *first, uint32_t *n)
{
    uint32_t off = (uint32_t)(at - p->base);
    if (at < p->base || off % MEM_STEP || !bytes || off / MEM_STEP >= p->steps) return -1;
    *first = off / MEM_STEP;
    *n = bytes / MEM_STEP + (bytes % MEM_STEP != 0);
    return *n <= p->steps - *first ? 0 : -1;
}

/* step i is outside of what somebody else has claimed */
static int unclaimed(const struct mem_pool *p, uint32_t i, unsigned id) { return p->claim_id == id || i - p->claim_at >= p->claim_n; }

/* a cache's step that nobody uses now */
static int loose(const struct mem_pool *p, uint32_t i) { return p->who[p->own[i]].cache && !p->used[p->own[i]]; }

/* with the scheduler shut out: the claimed area is free now? Then it is the claimer's, who is returned */
static unsigned settle(struct mem_pool *p)
{
    if (!p->claim_n) return 0;
    p->plain = p->claim_n;
    for (uint32_t i = p->claim_at; i < p->claim_at + p->claim_n; i++) {
        if (p->own[i] && p->own[i] != p->claim_id && !loose(p, i)) return 0;
        if (p->own[i]) p->plain = 0;
    }
    for (uint32_t i = p->claim_at; i < p->claim_at + p->claim_n; i++) p->own[i] = p->claim_id;
    p->claim_n = 0;
    return p->claim_id;
}

static void late_writes(struct mem_pool *p) { if (MEM_CHECK && p->plain) check(p, p->base + p->claim_at * MEM_STEP, p->plain * MEM_STEP); }

static void tell_got(struct mem_pool *p, unsigned id)
{
    if (!id) return;
    late_writes(p);
    const struct mem_holder *h = &p->who[id];
    if (h->got) h->got(h->ctx);
}

void *mem_get(struct mem_pool *p, unsigned id, uint32_t bytes, enum mem_kind kind)
{
    uint32_t n = bytes / MEM_STEP + (bytes % MEM_STEP != 0), run = 0, at = 0, take = 0;
    if (!known(p, id) || !n || n > p->steps) return 0;
    const struct mem_holder *h = &p->who[id];
    if (p->lend_ms && !h->cache && (!h->want || h->back_ms - 1u >= p->lend_ms)) return 0;     /* (0, no promise, is the longest) */
    uint32_t k = port_crit_enter();
    for (; take < 2u - h->cache; take++) {       /* what is free; then with the caches */
        run = 0;
        for (uint32_t s = 0; s < p->steps && run < n; s++) {
            at = kind == MEM_NEEDED ? s : p->steps - 1u - s;
            run = (!p->own[at] || (take && p->own[at] != id && loose(p, at))) && unclaimed(p, at, id) ? run + 1u : 0;
        }
        if (run == n) break;
    }
    if (run == n) {
        if (kind == MEM_NEEDED) at -= n - 1u;
        for (uint32_t i = at; i < at + n; i++) p->own[i] = (uint8_t)id;
    }
    port_crit_exit(k);
    if (run != n) return 0;
    uintptr_t a = p->base + at * MEM_STEP;
    if (MEM_CHECK && !take) check(p, a, n * MEM_STEP);
    fill(a, n * MEM_STEP, 0);
    return (void *)a;
}

int mem_owns(const struct mem_pool *p, unsigned id, uintptr_t at, uint32_t bytes)
{
    uint32_t off = (uint32_t)(at - p->base), size = p->steps * MEM_STEP;
    if (!id || at < p->base || off >= size || bytes > size - off) return 0;
    for (uint32_t i = off / MEM_STEP; i <= (off + (bytes ? bytes - 1u : 0)) / MEM_STEP; i++)
        if (p->own[i] != id) return 0;
    return 1;
}

int mem_put(struct mem_pool *p, unsigned id, void *at, uint32_t bytes)
{
    uint32_t first, n;
    if (range(p, (uintptr_t)at, bytes, &first, &n)) return -1;
    if (MEM_CHECK && mem_owns(p, id, (uintptr_t)at, n * MEM_STEP)) fill((uintptr_t)at, n * MEM_STEP, PATTERN);   /* still the caller's */
    uint32_t k = port_crit_enter();
    if (!mem_owns(p, id, (uintptr_t)at, n * MEM_STEP)) { port_crit_exit(k); return -1; }   /* in here: it may just have changed hands */
    for (uint32_t i = first; i < first + n; i++) p->own[i] = 0;
    unsigned g = settle(p);
    port_crit_exit(k);
    tell_got(p, g);
    return 0;
}

void mem_drop(struct mem_pool *p, unsigned id)
{
    if (!known(p, id)) return;
    if (MEM_CHECK)
        for (uint32_t i = 0; i < p->steps; i++)
            if (p->own[i] == id) fill(p->base + i * MEM_STEP, MEM_STEP, PATTERN);
    uint32_t k = port_crit_enter();
    for (uint32_t i = 0; i < p->steps; i++)
        if (p->own[i] == id) p->own[i] = 0;
    p->used[id] = 0;
    if (p->claim_id == id) p->claim_n = 0;
    unsigned g = settle(p);
    port_crit_exit(k);
    tell_got(p, g);
}

void mem_ask(struct mem_pool *p, unsigned id, uint32_t bytes)
{
    for (unsigned h = 1; h < p->holders; h++) {
        if (h == id || !p->who[h].want) continue;
        for (uint32_t i = 0; i < p->steps; i++)
            if (p->own[i] == h) { p->who[h].want(p->who[h].ctx, bytes); break; }
    }
}

int mem_claim(struct mem_pool *p, unsigned id, void *at, uint32_t bytes)
{
    uint32_t first, n;
    if (!known(p, id) || range(p, (uintptr_t)at, bytes, &first, &n)) return -1;
    uint32_t k = port_crit_enter();
    int busy = p->claim_n != 0;
    unsigned g = 0;
    if (!busy) {
        p->claim_at = first;
        p->claim_n = n;
        p->claim_id = (uint8_t)id;
        g = settle(p);
    }
    port_crit_exit(k);
    if (busy) return -1;
    if (g) { late_writes(p); return 1; }
    uint32_t ask = mem_waiting(p);               /* those in the area only */
    for (unsigned h = 1; h < p->holders; h++)
        if (ask >> h & 1u && p->who[h].want) p->who[h].want(p->who[h].ctx, bytes);
    return 0;
}

uint32_t mem_waiting(const struct mem_pool *p)
{
    uint32_t m = 0;
    for (uint32_t i = p->claim_at, e = i + p->claim_n; i < e; i++) m |= 1u << p->own[i];
    return m & ~(1u | 1u << p->claim_id);
}

int mem_use(struct mem_pool *p, unsigned id, const void *at, uint32_t bytes)
{
    uint32_t k = port_crit_enter();
    /* a claimer waits for something it holds: nothing of it once more, or the wait could go on for ever */
    int ok = bytes && !p->used[id] && mem_owns(p, id, (uintptr_t)at, bytes) && !(mem_waiting(p) >> id & 1u);
    if (ok) p->used[id] = 1;
    port_crit_exit(k);
    return ok;
}

void mem_done(struct mem_pool *p, unsigned id)
{
    if (!known(p, id)) return;
    uint32_t k = port_crit_enter();
    p->used[id] = 0;
    unsigned g = settle(p);
    port_crit_exit(k);
    tell_got(p, g);
}

void mem_info(const struct mem_pool *p, uint32_t *free_bytes, uint32_t *largest)
{
    uint32_t f = 0, run = 0, big = 0;
    for (uint32_t i = 0; i < p->steps; i++) {
        int is = !p->own[i] && unclaimed(p, i, 0);
        run = is ? run + 1u : 0;
        f += (uint32_t)is;
        if (run > big) big = run;
    }
    *free_bytes = f * MEM_STEP;
    *largest = big * MEM_STEP;
}
