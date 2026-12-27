/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Places of a card not to read again: munix/deadspot.h. */
#include "munix/deadspot.h"

struct part { uint32_t a, b; };                  /* sectors a .. b - 1; a == b: none */

/* a slot as a whole although its writer may be at work: n goes to 0 before lba changes, and comes last */
static struct part get(const struct dead_span *s)
{
    uint32_t n = s->n, lba = s->lba;
    if (n != s->n) n = 0;
    return (struct part){ lba, lba + n };
}
static void put(struct dead_span *s, uint32_t a, uint32_t b)
{
    s->n = 0;
    s->lba = a;
    s->n = b - a;
}
static int meets(struct part p, uint32_t a, uint32_t b) { return p.a != p.b && a < p.b && p.a < b; }

static void settle(struct deadspot *d)           /* a dead_forget since the last call */
{
    if (!d->forget) return;
    d->forget = 0;
    for (unsigned i = 0; i < DEAD_PLACES; i++) d->at[i].n = d->once[i].n = 0;
}

int dead_check(struct deadspot *d, uint32_t lba, uint32_t n)
{
    settle(d);
    for (unsigned i = 0; i < DEAD_PLACES; i++)
        if (meets(get(&d->at[i]), lba, lba + n)) return 1;
    return 0;
}

void dead_silent(struct deadspot *d, uint32_t lba, uint32_t n)
{
    settle(d);
    if (d->silent || !n) return;
    d->silent = 1;
    uint32_t a = lba, b = lba + n;
    for (unsigned i = 0; i < DEAD_PLACES; i++) {
        struct part p = get(&d->at[i]);          /* near a known place: part of it, at once */
        if (p.a == p.b || a >= p.b + DEAD_NEAR || p.a >= b + DEAD_NEAR) continue;
        put(&d->at[i], a < p.a ? a : p.a, b > p.b ? b : p.b);
        return;
    }
    for (unsigned i = 0; i < DEAD_PLACES; i++) {
        struct part p = get(&d->once[i]);
        if (!meets(p, a, b)) continue;           /* the second time: what both reads asked for */
        d->once[i].n = 0;
        put(&d->at[d->next_at], a > p.a ? a : p.a, b < p.b ? b : p.b);
        d->next_at = (uint8_t)((d->next_at + 1u) % DEAD_PLACES);
        return;
    }
    put(&d->once[d->next_once], a, b);
    d->next_once = (uint8_t)((d->next_once + 1u) % DEAD_PLACES);
}

void dead_back(struct deadspot *d) { d->silent = 0; }
void dead_forget(struct deadspot *d) { d->forget = 1; }

uint32_t dead_piece(const struct deadspot *d, uint32_t lba, uint32_t n, uint32_t *place)
{
    uint32_t end = lba + n;
    *place = 0;
    if (d->forget) return n;
    for (unsigned i = 0; i < DEAD_PLACES; i++) {
        struct part p = get(&d->at[i]);
        if (!meets(p, lba, end)) continue;
        if (p.a <= lba) {
            *place = p.b - p.a;
            return (p.b < end ? p.b : end) - lba;
        }
        end = p.a;                               /* (another one may begin before it) */
    }
    return end - lba;
}
