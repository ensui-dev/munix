/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * From one chunk of a large folder to the next (services/player/player.c). pg_chunk gives a chunk around the position
 * asked for, not one that starts there, and two chunks may overlap: so the track to go on with is found by its
 * position in the folder, never taken as the new chunk's first or last (M-024: that played about 40 tracks again
 * going forward, and going back it went round in a loop). The tracks kept of a chunk can be fewer than its entries
 * (no room for a name), so an index is counted, not subtracted.
 * Host-tested over whole folders in both directions (tests/host/test_pager.c, WALK).
 */
#ifndef MUNIX_CHUNKWALK_H
#define MUNIX_CHUNKWALK_H

#include <stdint.h>

struct chunkwalk {
    uint32_t first, n;                          /* the chunk: its first position in the folder, its entries */
    uint32_t pos;                               /* the position it was loaded for */
    int before, upto;                           /* the tracks kept before pos, and up to pos with it */
};

static inline void chunkwalk_load(struct chunkwalk *w, uint32_t first, uint32_t n, uint32_t pos)
{
    *w = (struct chunkwalk){ first, n, pos, 0, 0 };
}

/* entry i of the chunk (0 .. n - 1, in order) is kept as the next track */
static inline void chunkwalk_keep(struct chunkwalk *w, uint32_t i)
{
    if (w->first + i < w->pos) w->before++;
    if (w->first + i <= w->pos) w->upto++;
}

/* the position after the chunk (dir > 0) or before it, round the folder's ends */
static inline uint32_t chunkwalk_edge(const struct chunkwalk *w, int dir, uint32_t total)
{
    uint32_t end = w->first + w->n;
    if (dir > 0) return end < total ? end : 0u;
    return w->first ? w->first - 1u : total - 1u;
}

/* the track index to step from, so that a step in dir reaches the one at pos (or the nearest kept one past it) */
static inline int chunkwalk_from(const struct chunkwalk *w, int dir) { return dir > 0 ? w->before - 1 : w->upto; }

#endif
