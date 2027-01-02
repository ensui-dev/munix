/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A volume marked as not cleanly removed (fsw_open: FSW_EDIRTY), looked at before MUNIX writes to it. Mostly only the
 * mark is left: a computer was unplugged without ejecting. It is safe to write there if
 *   - every cluster of every file and folder is marked used, so that what looks free is free, and
 *   - nothing else has a cluster of the folders and files that will be written to: the root, and those given with
 *     fsw_check_own.
 * Everything else a repair would find (clusters nobody uses, a wrong count of free ones, a second FAT that is behind)
 * does no harm. Nothing is repaired and the mark stays, so a computer still offers its own check.
 *
 *     e = fsw_open(w, v, write, win, nwin);
 *     if (e == FSW_EDIRTY && !(e = fsw_check_start(k, w, v, buf, n))) {
 *         fsw_check_own(k, folder), fsw_check_own(k, file) ...        what exists already and will be written or deleted
 *         while ((e = fsw_check_step(k, 4)) > 0) ;                     anything may be done in between
 *     }
 *     if (!e) w is open
 *
 * The result holds for w until fsw_close or until the volume is mounted anew: fsw_open then succeeds in spite of the
 * mark. It does not hold for a file that was there and was not given to fsw_check_own.
 * No recursion, little stack: the place in the folders is kept in *k.
 */
#ifndef MUNIX_FSWCHECK_H
#define MUNIX_FSWCHECK_H

#include "munix/fsw.h"

#define FSW_CHECK_DEPTH 24u                      /* folders in folders; deeper: FSW_EDIRTY */
#define FSW_CHECK_OWN   8u                       /* pieces of the root and what fsw_check_own was given, together */
#define FSW_CHECK_MIN   3u                       /* sectors of buf at least; 9 or 17 read a card in sensible pieces */

struct fsw_check {
    struct fsw *w;
    struct fs_vol *v;                            /* 0: over */
    uint32_t *dir, *fat, *bits;                  /* the buffer: a sector of a folder, some of the FAT, of the bitmap */
    uint32_t nwin, nbits;                        /* sectors in fat, and in bits; those in use in bits */
    uint32_t dir_at, fat_at, bits_at;            /* what they hold: LBA; sector of the FAT; of the bitmap */
    uint32_t reads;                              /* left in this step */
    uint32_t first, c, need, got;                /* the chain being followed: first cluster; next one; clusters by its size,
                                                    0: to its end; so far */
    uint8_t follow, run, folder, collect, attr;
    uint8_t depth, nown;
    uint32_t seen;                               /* clusters looked at so far */
    uint32_t hits, owned;                        /* clusters of own[] that were met; that there are */
    struct { uint32_t c, n; } own[FSW_CHECK_OWN];
    struct { uint32_t c, left, rec, run; } at[FSW_CHECK_DEPTH];
};

/* right after fsw_open(w, v, ...) said FSW_EDIRTY. buf: n sectors, 8-byte aligned, the caller's until the end. Reads the
   root's chain. FSW_EDIRTY: a disk error is marked, this volume needs a computer */
int fsw_check_start(struct fsw_check *k, struct fsw *w, struct fs_vol *v, uint32_t *buf, uint32_t n);
/* a folder or a file as fs_readdir gave it, before the first step. Reads its chain in one go. FSW_EPIECES: in too many
   pieces, and the check is over */
int fsw_check_own(struct fsw_check *k, const struct fs_entry *e);
/* at most `reads` (1 or more) reads of the device. 1: not at the end yet. 0: safe, and w is open. < 0, and the check is
   over: FSW_EDIRTY: not safe; FS_EIO; FSW_ESTALE */
int fsw_check_step(struct fsw_check *k, uint32_t reads);
/* the three of them, for a firmware that reads this code from the resource store when a volume needs it (munix/piece.h: services/storage/check,
   its entries in this order) */
struct fsw_checker {
    int (*start)(struct fsw_check *k, struct fsw *w, struct fs_vol *v, uint32_t *buf, uint32_t n);
    int (*own)(struct fsw_check *k, const struct fs_entry *e);
    int (*step)(struct fsw_check *k, uint32_t reads);
};
#define FSW_CHECKER { fsw_check_start, fsw_check_own, fsw_check_step }       /* as part of the firmware */
#define FSW_CHECKER_ROOM 2560u                   /* bytes, where the piece fits */

/* the result, for a struct fsw in memory that others use in between: taken after the check, given back to the zeroed w
   before fsw_open. Of a shared volume only: there a new mount makes it worthless (its gen moves). Forget it where
   fsw_close would be called */
struct fsw_sound { struct fs_vol *v; uint32_t gen; };
static inline struct fsw_sound fsw_sound_get(const struct fsw *w) { return (struct fsw_sound){ w->sound, w->sound_gen }; }
static inline void fsw_sound_put(struct fsw *w, struct fsw_sound s)
{
    w->sound = s.v && s.v->share ? s.v : 0;
    w->sound_gen = s.gen;
}

#endif
