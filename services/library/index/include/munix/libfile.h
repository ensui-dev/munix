/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The file with a volume's index: xxxxxxxx.IDX in FS_HOME, in one piece, made once and then only overwritten (MUNIX specs
 * library.md § Storage). It lies on its home, the player's internal volume, whichever volume it is about: a microSD
 * card is only read. The name is the indexed volume's serial number and size, so several cards have their files side by
 * side. Looked up again after every mount: a computer may have moved it. No kernel calls (host-tested with power cuts:
 * tools/tests/test_libfile_host.py).
 *
 * lf_open finds what is there, for reading: also on a home that can't be written to or was not ejected. lf_make gets it
 * ready to be written, new if need be.
 */
#ifndef MUNIX_LIBFILE_H
#define MUNIX_LIBFILE_H

#include <stdint.h>
#include "munix/fswcheck.h"
#include "munix/idxfile.h"

/* A file of n sectors: two copies, the scratch space, and a last sector that says that the rest was made ready. Every
   size is divided like the smallest, which holds 12,000 songs, also when each has an artist and an album of its own */
#define LF_MIN       16384u
#define LF_MAX       (LF_MIN * 40u)     /* (the sums below stay in 32 bits) */
#define LF_COPY(n)   ((n) / 1024u * 403u)
#define LF_SONGS(n)  ((n) / 1024u * 750u)

struct lf {
    /* given by the caller */
    struct fs_vol *v;                   /* the home */
    uint32_t serial, vsectors;          /* the volume it is about, set before lf_open */
    struct fsw *w;                      /* zeroed once */
    fsw_write_fn write;                 /* to the home */
    /* the file's */
    struct ix_io io;                    /* for ix_open and struct lb; io.wr only after lf_make */
    uint32_t lba, gen;                  /* lba 0: none; gen: the home's */
    uint32_t sectors, copy;             /* its size, and a copy's */
    uint32_t asked;                     /* the size that was wanted when it was made: more than `sectors`, there was no room */
    struct fsw_file f;                  /* f.sectors 0: not to be written to */
    uint8_t bare;                       /* after lf_make: lf_clear has to come before anything else */
    uint32_t clean, clean_lba, clean_gen;       /* its sectors cleared so far, and of which file */
};

enum { LF_OK = 0, LF_NONE = 1 };        /* else FS_E*, FSW_E* */
/* the size for that many songs, some to come included */
uint32_t lf_size(uint32_t songs);
/* LF_OK: io.rd works, and what is in the file is the library's. dir, ent: the caller's, for this call */
int lf_open(struct lf *l, struct fs_dir *dir, struct fs_entry *ent);
/* before lf_make and lf_remove, with l->w zeroed (munix/fswcheck.h: and a result given back): a volume marked as not
   cleanly removed is looked at. LF_OK: it can be written to, as far as that goes; FSW_EDIRTY: not before a computer has
   repaired it. turn: between a few reads each, not 0 = stop (FSW_ESTALE); buf: n sectors, 9 or more, for this call.
   c->start 0: no checker, a volume marked so stays as it is */
int lf_check(struct lf *l, const struct fsw_checker *c, struct fsw_check *k, struct fs_dir *dir, struct fs_entry *ent, uint32_t *buf, uint32_t n, int (*turn)(void));
/* after lf_open, whatever it said. want: a size from lf_size; a smaller file is deleted and made anew, as large as there is
   room for. 0: whatever is there will do, or the smallest. LF_OK: io.wr works too; *fresh: the file is new or was emptied,
   so ix_open again, once it is cleared: l->bare. win: nwin sectors, 8-byte aligned, for this call (one at least) */
int lf_make(struct lf *l, struct fs_dir *dir, struct fs_entry *ent, uint32_t *win, uint32_t nwin, uint32_t want, int *fresh);
/* a new file's sectors hold what was there before: pieces of the user's deleted files, in a file that can be copied from the
   card (M-111). So all of them are cleared, nwin at a time through io, which may wait or refuse, and the mark that makes
   the file count is written last. 1: go on; 0: done; else an error, or io's: what is done stays done, also over the next
   lf_make of the same mount */
int lf_clear(struct lf *l, const struct ix_io *io, uint32_t *win, uint32_t nwin);
/* the file of l's volume goes (l->v, serial, vsectors, w, write given), if lf_open finds a good one. 0 = it is gone or
   there was none */
int lf_remove(struct lf *l, struct fs_dir *dir, struct fs_entry *ent, uint32_t *win, uint32_t nwin);

#endif
