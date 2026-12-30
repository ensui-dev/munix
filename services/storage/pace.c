/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* See munix/pace.h. */
#include "munix/pace.h"

#define NEXT_MS 50u                              /* who is next and doesn't ask again for this long has given up */

uint32_t pace_slowest(const struct pace *p, unsigned what)
{
    uint32_t a = p->slow[what][0], b = p->slow[what][1], k = what == PACE_WRITE ? p->known_us : 0u;
    if (b > a) a = b;
    return k > a ? k : a;
}

void pace_forget(struct pace *p)
{
    for (unsigned i = 0; i < 4u; i++) p->slow[i / 2u][i % 2u] = 0;
}

static void age(struct pace *p, uint32_t now)
{
    uint32_t d = now - p->since;
    if (d < PACE_KEEP_MS) return;
    for (unsigned i = 0; i < 2u; i++) {
        p->slow[i][1] = d < 2u * PACE_KEEP_MS ? p->slow[i][0] : 0u;
        p->slow[i][0] = 0;
    }
    p->since = now;
}

static int enough(const struct pace *p, unsigned what, const struct pace_hand *h)
{
    uint32_t slow = pace_slowest(p, what);
    if (slow > 1000000u) slow = 1000000u;
    uint32_t least = slow + slow / 4u + 10000u, need = what == PACE_WRITE ? PACE_WRITE_US : PACE_READ_US;
    uint32_t top = h->full_us - h->full_us / 8u; /* (they are seldom quite full) */
    if (least < PACE_LEAST_US) least = PACE_LEAST_US;
    if (need < least) need = least;
    if (need > top) need = top;
    if (need < least) return PACE_NEVER;
    return h->us >= need ? PACE_GO : PACE_WAIT;
}

int pace_try(struct pace *p, const void *who, unsigned what, uint32_t now)
{
    struct pace_hand h = { PACE_FREE, PACE_FREE };
    if (p->hand) p->hand(p->ctx, &h);
    if (h.us == PACE_FREE) return PACE_GO;       /* (without the turn: nobody is in danger) */
    const void *n = p->next;
    if (n && n != who && now - p->next_ms < NEXT_MS) return PACE_WAIT;
    uint32_t had = 0;
    int r = PACE_WAIT;
    if (__atomic_compare_exchange_n(&p->turn, &had, now | 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED) ||
        (now - had >= PACE_LOST_MS && now - had < 0x80000000u &&
         __atomic_compare_exchange_n(&p->turn, &had, now | 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))) {
        p->holder = who;
        age(p, now);
        p->hand(p->ctx, &h);                     /* (again: the one before may have ended just now) */
        r = enough(p, what, &h);
        if (r == PACE_GO) {
            if (n == who) p->next = 0;
            return r;
        }
        p->holder = 0;
        __atomic_store_n(&p->turn, 0u, __ATOMIC_RELEASE);
    }
    if (r == PACE_NEVER) {
        if (n == who) p->next = 0;
    } else {
        p->next_ms = now;
        p->next = who;
    }
    return r;
}

void pace_took(struct pace *p, const void *who, unsigned what, uint32_t us, uint32_t now)
{
    p->pieces++;
    age(p, now);
    if (us > p->slow[what][0]) p->slow[what][0] = us;
    if (p->holder == who) {
        p->holder = 0;
        __atomic_store_n(&p->turn, 0u, __ATOMIC_RELEASE);
    }
}

int pace_wait(struct pace *p, const void *who, unsigned what, uint32_t most_ms, const struct pace_time *t)
{
    uint32_t t0 = t->ms();
    int r = pace_try(p, who, what, t0);
    if (r != PACE_WAIT) return r;
    p->waits++;
    do {
        if (t->stop && t->stop()) return PACE_WAIT;
        t->nap(p->turn ? 1u : 5u);               /* (somebody's piece: mostly half a millisecond) */
        if ((r = pace_try(p, who, what, t->ms())) != PACE_WAIT) return r;
    } while (t->ms() - t0 < most_ms);
    return PACE_WAIT;
}
