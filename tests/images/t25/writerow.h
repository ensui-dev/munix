/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#ifndef T25_WRITEROW_H
#define T25_WRITEROW_H

#include "writespeed.h"

/* A long row of writes as the library's index has them, three single sectors to one piece of eight: how often does a card
   pause, and for how long. Music can go on beside such writes only while the sound in hand outlasts the longest one */
#define WROW_WRITES 100000u
#define WROW_REST 2000u                          /* then a rest: a card may tidy up in it, or after it */
#define WROW_TOP 6u
struct wrow { uint32_t done, most, over[5]; uint64_t sum; };
struct wrow_top { uint32_t us, at; };            /* the longest first; at: which write, from 0 */
static const uint32_t wrow_limit[5] = { 10000u, 20000u, 50000u, 100000u, 200000u };
/* the i-th write in a file of `sectors` (32 or more): *n sectors at the sector returned; 8 end at a sector divisible by 8 */
static uint32_t wrow_place(uint32_t i, uint32_t sectors, uint32_t *n)
{
    uint32_t part = sectors / 32u * 8u, k = i & 3u, row = i >> 2;
    *n = k == 3u ? 8u : 1u;
    return k * part + row * *n % part;
}
static void wrow_add(struct wrow *r, struct wrow_top top[WROW_TOP], uint32_t i, uint32_t us)
{
    r->done++;
    r->sum += us;
    if (us > r->most) r->most = us;
    for (int k = 0; k < 5; k++) r->over[k] += us > wrow_limit[k];
    for (uint32_t k = 0; k < WROW_TOP; k++) {
        if (us <= top[k].us) continue;
        for (uint32_t j = WROW_TOP - 1u; j > k; j--) top[j] = top[j - 1u];
        top[k] = (struct wrow_top){ us, i };
        break;
    }
}
#define WROW_HEAD " S      N AVG US  MAX US  >10  >20 >50>100>200"
/* o: 46 characters, a row of the screen, and the end (counts that are too wide make it longer, up to 90) */
static void wrow_text(const struct wrow *r, uint32_t sectors, char *o)
{
    static const uint8_t width[5] = { 5, 5, 4, 4, 4 };
    o = wspeed_num(o, sectors, 2);
    o = wspeed_num(o, r->done, 7);
    o = wspeed_num(o, r->done ? (uint32_t)(r->sum / r->done) : 0u, 7);
    o = wspeed_num(o, r->most, 8);
    for (int k = 0; k < 5; k++) o = wspeed_num(o, r->over[k], width[k]);
}

#endif
