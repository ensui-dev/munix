/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library's lists, read from an index (munix/libidx.h) for whoever asks: a UI's page of rows, the player's next
 * song. No state but the sectors read last, so each reader has its own. The rows are those of the app interface
 * (munix/svc_library.h); its list of favourites is not in the index and not known here.
 *
 * A list's a and b are the numbers of the rows it was opened from. Besides the names' own numbers: the number of names
 * stands for "unknown"; above the albums' unknown, the songs without an album of one artist (`albums` + 1 + the place in
 * LI_ART_ALBUMS), so that opening that row of an artist doesn't show everybody's.
 *
 * Whoever may read while the index is written again compares a counter before and after (specs library.md § Playing from
 * the library). Portable C, no kernel calls (host-tested: tools/tests/test_libread_host.py).
 */
#ifndef MUNIX_LIBREAD_H
#define MUNIX_LIBREAD_H

#include <stdint.h>
#include "munix/idxfile.h"
#include "munix/libidx.h"
#include "munix/svc_library.h"

enum { LQ_OK = 0, LQ_EIO = -1, LQ_EINVAL = -2 };         /* EINVAL: no such list, or a, b, row outside it */

#define LQ_BUFS 4u                      /* sectors: orders, records, names, texts */
struct lib_reader;
struct lb;
struct lq_lists {                       /* the playlists, where a firmware has them (munix/playlists.h) */
    int (*build)(struct lb *b);         /* for lb.lists, with a struct lw as the walk */
    int (*songs)(struct lib_reader *q, uint32_t num, uint32_t *first, uint32_t *n);     /* playlist num's in LI_LIST_SONGS */
    int (*row)(struct lib_reader *q, uint32_t num, struct lib_row *r);
    int (*find)(struct lib_reader *q, const uint32_t id[2], uint32_t *row);
};
/* search, where a firmware has it (munix/libsearch.h): at most *n rows into r, s->at moves on */
typedef int (*lq_search_fn)(struct lib_reader *q, struct lib_search *s, struct lib_row *r, uint32_t *n);
struct lib_reader {
    const struct ix *x;                 /* with a current copy */
    uint32_t have[LQ_BUFS];             /* 0 to start, and whenever the copy changed */
    uint32_t *buf;                      /* LQ_BUFS sectors */
    int (*cant)(unsigned format, uint32_t rate, unsigned ch);       /* LIB_N_*: the player can't play such a song now (LW_*;
                                           lr_sound_of), 0: it can. NULL: all */
    const struct lq_lists *lists;       /* NULL: none */
    lq_search_fn search;                /* likewise */
    int (*turn)(void);                  /* after each sector read; not 0: the request ends with LQ_EIO. NULL: none */
};
static inline const struct li_meta *lq_meta(const struct lib_reader *q) { return (const struct li_meta *)(const void *)q->x->meta; }

/* LIB_N_* or 0, for a song's record */
int lq_cant(const struct lib_reader *q, const struct lib_rec *rec);
/* the list's length */
int lq_len(struct lib_reader *q, const struct lib_list *l, uint32_t *n);
/* rows first .. first + n - 1 (fewer at the list's end: *n); flags without FAV, PLAYING and MISSING. *len as lq_len */
int lq_rows(struct lib_reader *q, const struct lib_list *l, uint32_t first, uint32_t *n, struct lib_row *r, uint32_t *len);
/* the row of an identity, or LIB_NOROW; right hints cost a row, others up to a pass through the records */
int lq_find(struct lib_reader *q, const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row);
/* the identity of an artist, album, genre or playlist by its number (lib_row.num); list: LIB_L_ARTISTS, _ALBUMS, _GENRES,
   _PLAYLISTS */
int lq_id(struct lib_reader *q, unsigned list, uint32_t num, uint32_t id[2]);
/* first[i]: the first row at letter i or after it. 1 = done, 0 = not sorted by name */
int lq_letters(struct lib_reader *q, const struct lib_list *l, uint32_t first[LIB_LETTERS_N]);
/* for the player: the song in a row of a list of songs (EINVAL: another kind of list) */
int lq_song(struct lib_reader *q, const struct lib_list *l, uint32_t row, uint32_t *num, struct lib_rec *rec);
/* the songs whose file has this name (pg_name_hash), in any folder, one after the other: *at = LIB_NOROW to start.
   1 = *num, 0 = no more. A few reads, however many songs there are */
int lq_named(struct lib_reader *q, uint32_t name, uint32_t *at, uint32_t *num);
/* the song that a favourite or a playlist means, or LIB_NOROW: the one at that place (munix/libid.h) if its size is the
   same or `vol` is this volume's serial number; else, on this volume, one of that name and size in another folder */
struct lq_file { uint32_t id[2], name, size, vol, more[3]; } __attribute__((aligned(8)));       /* more: the caller's */
int lq_match(struct lib_reader *q, const struct lq_file *f, uint32_t *num);
/* song `num` as a row; what the player asks of it */
int lq_row(struct lib_reader *q, uint32_t num, struct lib_row *r);
/* name `num` of a kind (LIB_R_ARTIST, _ALBUM, _GENRE) as a row */
int lq_name_row(struct lib_reader *q, unsigned kind, uint32_t num, struct lib_row *r);
int lq_rec(struct lib_reader *q, uint32_t num, struct lib_rec *rec);
/* ix_open; a copy whose counts don't fit its parts doesn't count */
int lq_open(struct ix *x, const struct ix_io *io, uint32_t copy_sectors, uint32_t *buf);
/* entry i (size bytes) of a part */
int lq_get(struct lib_reader *q, unsigned part, uint32_t i, void *to, uint32_t size);
/* a sector of the reader's for the caller, until its next call but lq_match, lq_named and lq_rec */
uint32_t *lq_spare(struct lib_reader *q);
/* a folder, and the name hashes on the way to it from the top, at most max: *depth of them (EINVAL: deeper) */
int lq_folder(struct lib_reader *q, uint32_t num, struct li_folder *f, uint32_t *path, uint32_t max, uint32_t *depth);

#endif
