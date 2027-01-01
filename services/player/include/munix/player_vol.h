/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The wheel's arithmetic for the player's volume (0 .. 100, munix/svc_player.h pl_vol_hdb): detents gathered as they
 * come (player_cmd, any task or an interrupt), applied by the player's task. A detent is a step; turned fast it is two
 * up to PL_VOL_LIMIT_DEF, where the steps are 0.5 dB (from level 41), and one above it, where they are 1 dB and loud.
 * No hardware, no locks: the caller guards struct vol_turn. Host test: tests/host/test_player_vol.c.
 */
#ifndef MUNIX_PLAYER_VOL_H
#define MUNIX_PLAYER_VOL_H

#include <stdint.h>
#include "munix/svc_player.h"

#define VOL_FAST_MS 100u          /* detents closer than this are a fast turn (as in the UI's lists) */

struct vol_turn {
    int steps;                    /* detents not applied yet, + = louder */
    int extra;                    /* of them, how many came fast (0 .. |steps|) */
    int dir;                      /* the last detents' direction, 0 = none yet */
    uint32_t ms;                  /* when they came */
};

/* n detents (+ = louder) at time ms */
static inline void vol_turned(struct vol_turn *t, int n, uint32_t ms)
{
    if (!n) return;
    if (n > 200) n = 200;
    if (n < -200) n = -200;
    int dir = n > 0 ? 1 : -1, k = n * dir;
    if (dir != t->dir) t->extra = 0;             /* turned back: slowly again */
    else if (ms - t->ms < VOL_FAST_MS * (uint32_t)k) t->extra += k;   /* (k detents in one go since the last ones) */
    t->dir = dir;
    t->ms = ms;
    t->steps += n;
    if (t->steps > 200) t->steps = 200;
    if (t->steps < -200) t->steps = -200;
    int most = t->steps < 0 ? -t->steps : t->steps;
    if (t->extra > most) t->extra = most;
}

/* the level after the detents gathered (which are then gone), never above limit; *refused counts the detents up the
   limit refused */
static inline unsigned vol_apply(struct vol_turn *t, unsigned level, unsigned limit, uint8_t *refused)
{
    int n = t->steps, x = t->extra;
    t->steps = t->extra = 0;
    for (; n > 0; n--) {
        if (level >= limit) { ++*refused; continue; }
        level++;
        if (x > 0) { x--; if (level < limit && level < PL_VOL_LIMIT_DEF) level++; }
    }
    for (; n < 0 && level; n++) {
        level--;
        if (x > 0) { x--; if (level && level < PL_VOL_LIMIT_DEF) level--; }
    }
    return level > limit ? limit : level;
}

/* PLAYER_OUTPUT's arg (munix/player.h): the output, or -1 for none there is; the limit kept in 1 .. 100, the level in
   0 .. limit */
static inline int vol_output(int arg, unsigned *level, unsigned *limit)
{
    uint32_t a = (uint32_t)arg;
    unsigned lim = a >> 8 & 0xFFu, v = a & 0xFFu;
    if (a >> 16 > 1u) return -1;
    lim = lim < 1u ? 1u : lim > PL_VOL_MAX ? PL_VOL_MAX : lim;
    *limit = lim;
    *level = v > lim ? lim : v;
    return (int)(a >> 16);
}

#endif /* MUNIX_PLAYER_VOL_H */
