/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library's lists, read from an index (munix/libidx.h) for whoever asks: a UI's page of rows, the player's next
 * song. No state but the sectors read last, so each reader has its own. The rows are those of the app interface
 * (munix/svc_library.h); its lists of favourites and playlists are not in the index and not known here.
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
struct lib_reader {
    const struct ix *x;                 /* with a current copy */
    uint32_t have[LQ_BUFS];             /* 0 to start, and whenever the copy changed */
    uint32_t *buf;                      /* LQ_BUFS sectors */
};
static inline const struct li_meta *lq_meta(const struct lib_reader *q) { return (const struct li_meta *)(const void *)q->x->meta; }

/* the list's length */
int lq_len(struct lib_reader *q, const struct lib_list *l, uint32_t *n);
/* rows first .. first + n - 1 (fewer at the list's end: *n); flags without FAV, PLAYING and MISSING. *len as lq_len */
int lq_rows(struct lib_reader *q, const struct lib_list *l, uint32_t first, uint32_t *n, struct lib_row *r, uint32_t *len);
/* the row of an identity, or LIB_NOROW; right hints cost a row, others up to a pass through the records */
int lq_find(struct lib_reader *q, const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row);
/* the identity of an artist, album or genre by its number (lib_row.num); list: LIB_L_ARTISTS, _ALBUMS, _GENRES */
int lq_id(struct lib_reader *q, unsigned list, uint32_t num, uint32_t id[2]);
/* first[i]: the first row at letter i or after it. 1 = done, 0 = not sorted by name */
int lq_letters(struct lib_reader *q, const struct lib_list *l, uint32_t first[LIB_LETTERS_N]);
/* for the player: the song in a row of a list of songs (EINVAL: another kind of list) */
int lq_song(struct lib_reader *q, const struct lib_list *l, uint32_t row, uint32_t *num, struct lib_rec *rec);
/* a folder, and the name hashes on the way to it from the top, at most max: *depth of them (EINVAL: deeper) */
int lq_folder(struct lib_reader *q, uint32_t num, struct li_folder *f, uint32_t *path, uint32_t max, uint32_t *depth);

#endif
