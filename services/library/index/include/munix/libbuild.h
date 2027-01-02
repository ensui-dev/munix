/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Builds the music library's index (munix/libidx.h) from the folders of a volume. One folder is open at a time and
 * none is remembered in RAM: the folders found wait in a list on the card, so their depth and number cost nothing.
 *
 *   lb_same: has anything changed since the current copy was written? Reads folders only, writes nothing.
 *   lb_build: counts, reads the tags of new files (the rest comes from the current copy), sorts, writes the other copy.
 *
 * Both run to their end in the caller's task. To let others work: in the functions given to them. To stop: lb.stop, set
 * by anyone, is looked at before each access to the index, and the walk can end the build too.
 *
 * Reading the tags takes most of the time, so what is done is kept: every LB_SAVE_EVERY songs, and between the later
 * steps, the builder's state goes to the end of the scratch space. The next lb_build goes on from there if the folders
 * are still the same, also after a power cut. (A small scratch space has no room for that.) Portable C, no kernel calls (host-tested:
 * tools/tests/test_libbuild_host.py).
 */
#ifndef MUNIX_LIBBUILD_H
#define MUNIX_LIBBUILD_H

#include <stdint.h>
#include "munix/collate.h"
#include "munix/extsort.h"
#include "munix/idxfile.h"
#include "munix/libidx.h"
#include "munix/names.h"
#include "munix/tags.h"

struct lb_ent {                         /* a folder, or a music file */
    const char *name;                   /* whole, until the next call */
    uint32_t size, time, cluster;       /* size: at most 4 GB - 1 */
    uint32_t run;                       /* a folder in one piece without a chain: its sectors, else 0 */
    uint8_t dir, contiguous, format;    /* format: 0-15, the walk's own numbers */
    uint8_t list;                       /* a playlist: no song */
};
struct lb_tags { struct tags_lib text; uint16_t track, year, len_s; uint8_t sound, ext; };        /* lr_sound; ext: a title made of the file's name keeps its extension */

enum { LB_WALK_END = 0, LB_WALK_BAD = -1, LB_WALK_STOP = -2 };
struct lb_walk {                        /* the volume */
    int (*open)(void *ctx, const struct li_folder *f);           /* 0; BAD: can't be read, the others can; STOP */
    int (*next)(void *ctx, struct lb_ent *e);                    /* 1, END, BAD, STOP; the same order every time */
    /* the tags of the file next() gave last, into t (cleared before): 0 (also without tags), or STOP */
    int (*tags)(void *ctx, const struct lb_ent *e, struct lb_tags *t);
    void *ctx;
};

#ifndef LB_SAVE_EVERY
#define LB_SAVE_EVERY 256u
#endif
enum {
    LB_OK = 0,
    LB_SAME = 1,        /* lb_same: nothing changed */
    LB_EIO = -1,        /* the index can't be read or written */
    LB_EROOM = -2,      /* not even the folders fit */
    LB_ESTOP = -3,      /* lb.stop, or one of the walk's functions said STOP */
    LB_EMOVED = -4,     /* the folders changed while they were read: begin again */
    LB_ESMALL = -5,     /* more songs than lb.most (lb.total: how many): nothing was read but the folders */
};

#define LB_BUF_MIN 9u
struct lb {
    /* given by the caller */
    struct ix *x;                       /* opened; its io reaches the scratch space too */
    const struct lb_walk *walk;
    uint32_t scratch, scratch_n;        /* sectors, in the io's numbering */
    uint32_t *buf;                      /* nbuf sectors, LB_BUF_MIN at least; more: fewer passes */
    uint32_t nbuf;
    uint32_t nbuf_late;                 /* sectors from buf on once the songs are read and the walk isn't asked any more: its
                                           memory may lie there. 0: as before */
    int (*lists)(struct lb *b);         /* the playlists' parts (munix/playlists.h), after all others: LB_*. buf is nbuf
                                           sectors long again, and the walk is asked again. NULL: none */
    uint32_t serial, sectors;           /* the volume's, for the header */
    uint32_t most;                      /* songs the file was made for. 0: take what fits, the others are counted (left_out) */
    volatile uint8_t stop;              /* not 0: end soon. The caller's to clear */
    volatile uint32_t read, to_read;    /* songs, for a display; to_read 0: `read` were found so far, none is read yet */
    /* the builder's */
    const struct ix_io *io;             /* the caller's */
    struct ix_io guard;
    uint32_t save_at, saves;            /* 0: no room to save */
    /* from here on: what is saved */
    struct ix_w w;
    struct xs s;
    struct li_meta m;
    uint32_t total, cap, sort_area, letters_at, refs_at, ents_at, fin_at, ents, ents_cap, kinds[3];
    uint32_t letter[4][COL_LETTERS];
    uint32_t have[4];
    int err;
    struct nm_table names[3];
    uint32_t sample[32];                /* of the names' hashes: how many different ones there are */
    uint8_t nsample, thin, careful, readings;           /* readings: some name's entry has one */
    struct lb_tags tag;
};

int lb_same(struct lb *b);
int lb_build(struct lb *b, int all);    /* all: read every file's tags again */

#endif
