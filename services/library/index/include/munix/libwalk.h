/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The folders of a FAT32 / exFAT volume and the tags of their songs, for the library's builder (munix/libbuild.h): the
 * files of music, whether the player can play them or not, without hidden names and what other systems keep at the top of a volume. No kernel calls
 * (host-tested on made-up volumes: tools/tests/test_libwalk_host.py).
 */
#ifndef MUNIX_LIBWALK_H
#define MUNIX_LIBWALK_H

#include <stdint.h>
#include "munix/fs.h"
#include "munix/libbuild.h"

enum { LW_WAV = 1, LW_FLAC, LW_MP3, LW_DSF, LW_DFF, LW_OPUS,     /* lb_ent.format; stored in the index */
       LW_M4A, LW_AAC, LW_OGG, LW_WMA, LW_APE, LW_AIFF,         /* listed, not played; only M4A's tags are read */
       LW_LIST };                                                /* a playlist: never in a song's record */

#define LW_EXTENTS 32u                  /* a file in more pieces: tags at its end may be missed */
struct lw {
    /* given by the caller */
    struct fs_vol *v;
    uint32_t *buf;                      /* nbuf sectors for tags: 16 is a good number, 1 enough */
    uint32_t nbuf;
    int (*turn)(void);                  /* before each read of folders or files: let others work; not 0, and from then
                                           on: stop */
    uint8_t lists;                      /* give out playlists too */
    /* the walk's */
    uint8_t top, lost;                  /* lost: reading a file failed */
    uint32_t gen;                       /* the volume's when the walk began */
    uint32_t at, n;                     /* the file's sectors in buf */
    uint32_t nx;
    struct fs_extent x[LW_EXTENTS];
    struct fs_dir dir;
    struct tags tag;
    struct fs_entry ent, arg;           /* (8-byte aligned: in this order nothing is lost between them) */
    uint8_t text[TAGS_WORK];            /* (here, not on the task's stack) */
};

/* w's functions into *o; w is the caller's to keep. After a volume was swapped: again */
void lw_init(struct lw *w, struct lb_walk *o);
/* another file than a song, w->next gave it last: made ready to be read, and n bytes of it from off on. 0 = ok; c: w */
int lw_file(void *c, const struct lb_ent *e);
int lw_read(void *c, uint32_t off, void *dst, uint32_t n);

#endif
