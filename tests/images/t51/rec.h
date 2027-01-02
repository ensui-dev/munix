/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* T51's log: what one sector on the internal flash holds (docs/t51.md; tools/batlog.py reads it). No hardware, host-tested. */
#ifndef T51_REC_H
#define T51_REC_H
#include <stdint.h>

#define BL_MAGIC   0x474F4C42u                   /* "BLOG" */
#define BL_RECORDS 41u
#define BL_SECTORS 512u                          /* the log's place, a ring */
#define BL_RUN_MAX 250u                          /* a run stops writing here, so the run before it stays */

/* kind: 0 a reading at the base load, 1 before a load step, 2 a second after its start, 3 at its end, 4 an unused converter channel,
   5 an event (step = which, below) */
enum { BL_BASE, BL_BEFORE, BL_EARLY, BL_LATE, BL_CHANNEL, BL_EVENT };
enum { BE_START = 1, BE_RESTART, BE_OFF_LOW, BE_OFF_FLOOR, BE_OFF_TIME, BE_CABLE_IN, BE_CABLE_OUT, BE_DONE, BE_END, BE_STEPS_OFF };
struct bl_rec {
    uint32_t ds;                                 /* tenths of a second since the part began */
    uint16_t sum;                                /* 64 readings added, / 4: the mean x 16 */
    uint16_t lo, hi;                             /* the lowest and the highest; bit 15 of lo: USB power, of hi: the charger's pin (1 = charging) */
    uint8_t what;                                /* kind | step << 4 */
    uint8_t level;                               /* what the player's rule would show, in percent */
};
struct bl_sector {
    uint32_t magic;
    uint16_t run, seq;
    uint8_t part, count, version, speed;         /* speed: 1, or how many times faster all waits are */
    uint32_t boot;
    struct bl_rec r[BL_RECORDS];
    uint32_t crc;                                /* of everything before it */
};
_Static_assert(sizeof(struct bl_rec) == 12u && sizeof(struct bl_sector) == 512u, "tools/batlog.py says so");

/* where the next sector goes: behind the newest one. newest < 0: an empty place */
static inline uint32_t bl_next(int newest) { return newest < 0 ? 0u : ((uint32_t)newest + 1u) % BL_SECTORS; }
static inline int bl_newer(const struct bl_sector *a, const struct bl_sector *b)
{
    return a->run != b->run ? a->run > b->run : a->seq > b->seq;
}
/* what a start does, from the newest sector's last event */
enum { BD_FRESH, BD_DISCHARGE, BD_CHARGE };
static inline int bl_resume(const struct bl_sector *s)
{
    unsigned last = s->count ? s->r[s->count - 1u].what : 0;
    unsigned ev = (last & 15u) == BL_EVENT ? last >> 4 : 0;
    if (ev == BE_END) return BD_FRESH;
    if (s->part == 2u || ev == BE_OFF_LOW || ev == BE_OFF_FLOOR || ev == BE_OFF_TIME || ev == BE_CABLE_IN) return BD_CHARGE;
    return BD_DISCHARGE;
}
#endif
