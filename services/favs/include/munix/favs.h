/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The favourites' store (MUNIX specs library.md § Favourites; feature F-001): up to FAV_MAX songs of all volumes, kept
 * in a piece of the internal flash (munix/area.h) of two halves. A half: a header, the records, and a log of single
 * changes. A change writes one sector; when the log runs full the whole list goes into the other half, a step at a
 * time, when nothing else waits. A power cut loses at most the change being written.
 *
 * A favourite is known by its song's features, not by its place on the card, and is never removed because its file
 * was not found. Two songs are the same when they have
 *   - the same path and size, on any volume (a card formatted again and the files copied back), or
 *   - the same path on the same volume (tags edited), or
 *   - the same name and size on the same volume (moved to another folder; a copy in two folders is one song).
 *
 * fav_set answers from RAM at once; fav_work writes. The records themselves are not kept in RAM: fav_find reads them.
 * No kernel calls and no lock: one caller at a time. Portable C (host-tested: tools/tests/test_favs_host.py).
 */
#ifndef MUNIX_FAVS_H
#define MUNIX_FAVS_H

#include <stdint.h>
#include "munix/area.h"

#define FAV_MAX      2048u
#define FAV_PER_SECT 16u
#define FAV_LOG      15u                         /* changes a half's log takes */
#define FAV_PEND     4u                          /* changes waiting to be written, at most */
#define FAV_HALF     (1u + FAV_MAX / FAV_PER_SECT + FAV_LOG)   /* sectors of a half */
#define FAV_VERSION  1u

struct fav_rec {                                 /* as stored: 32 bytes, little-endian */
    uint64_t id;                                 /* lib_song_id() */
    uint32_t name, size;                         /* pg_name_hash() of the name; the file's bytes */
    uint32_t vol;                                /* the volume's serial number */
    uint32_t order;                              /* counts up as songs are added */
    uint32_t flags, zero;                        /* flags: FAV_F_REMOVE in a change, else 0 */
};
#define FAV_F_REMOVE 1u

enum {
    FAV_OK = 0,
    FAV_EFULL = -1,                              /* FAV_MAX favourites already */
    FAV_EBUSY = -2,                              /* FAV_PEND changes wait already: run fav_work, then again */
    FAV_EIO = -3,                                /* the records can't be read now */
};
/* fav_work's answers */
enum { FAV_IDLE = 0, FAV_MORE = 1, FAV_RETRY = 2, FAV_NEVER = 3, FAV_TIDY = 4 };

struct fav_store {
    const struct area *a;
    uint32_t seq, max_seq;                       /* the current half's sequence; the highest seen anywhere */
    uint32_t count, total;                       /* records in the current half; favourites with the changes */
    uint32_t order;                              /* the next one's */
    int8_t cur;                                  /* the current half; -1: none yet */
    uint8_t rdonly;                              /* nothing is written in this run (no area, a newer format, unreadable) */
    uint8_t force;                               /* the other half may hold a later state that can't be read: replace it */
    uint8_t fails;                               /* moves that failed in a row */
    uint8_t nchg, kept;                          /* changes in chg[]; the first `kept` of them are in the log */
    uint8_t log_next;                            /* the log sector the next change goes to */
    uint16_t log_bad;                            /* log sectors that could not be cleared */
    /* a move to the other half */
    uint8_t mv, mv_try, mv_nchg;
    uint16_t mv_bad;
    uint32_t mv_in, mv_out, mv_n, mv_crc, mv_seq;
    struct fav_rec chg[FAV_LOG + FAV_PEND];
    uint32_t in[128], out[128];
    uint32_t moves, errors;                      /* counters */
};

/* reads the area; without a usable one the store is empty and keeps changes in RAM only (rdonly) */
void fav_open(struct fav_store *f, const struct area *a);
/* for each of n songs (at most 32): bit i of *is set when song[i] is a favourite. buf: one sector of the caller's,
   8-byte aligned (it is read as records). FAV_OK or FAV_EIO */
int fav_find(const struct fav_store *f, const struct fav_rec *song, unsigned n, uint32_t *is, uint32_t *buf);
/* makes a song a favourite (on = 1) or not; order and flags are filled in here. FAV_OK (also when it was so already)
   or an error with nothing changed */
int fav_set(struct fav_store *f, const struct fav_rec *song, int on, uint32_t *buf);
/* one step of writing: at most one sector written and read back, and one read. A change goes into the log before
   anything else. FAV_IDLE nothing to do, FAV_MORE a change waits: call again, FAV_TIDY only the move to the other half
   is left: call again at a quiet moment, FAV_RETRY the flash refused: call again later, FAV_NEVER changes can't be
   kept in this run */
int fav_work(struct fav_store *f);
/* before switching off: writes what waits (a sector a change as a rule; about 18 when no half is there yet, the whole
   list only when the log has no room left) and gives up a move under way. 1 = all kept, 0 = not */
int fav_flush(struct fav_store *f);
/* a change is not kept yet */
static inline int fav_unkept(const struct fav_store *f) { return f->nchg > f->kept; }

/* the favourites by place, in the order they were added: 0 .. fav_places - 1. 1 = *out filled, 0 = none there (taken away),
   FAV_EIO. *have = ~0 to start: what buf holds. A place is good until the next fav_set or fav_work */
static inline uint32_t fav_places(const struct fav_store *f) { return f->count + f->nchg; }
int fav_place(const struct fav_store *f, uint32_t i, struct fav_rec *out, uint32_t *buf, uint32_t *have);
/* the favourites one after the other, oldest first: *pos = 0 to start. 1 = *out filled, 0 = the end, FAV_EIO.
   Any fav_set or fav_work in between: start again */
int fav_next(const struct fav_store *f, uint32_t *pos, struct fav_rec *out, uint32_t *buf);

#endif
