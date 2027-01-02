/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Search in the music library: the titles, artists and albums that have some letters anywhere in them, compared as the
 * lists are ordered (munix/collate.h) and a little more loosely: signs and spaces don't count, nor do the marks of kana
 * and their size. The index needs nothing for it:
 * its texts lie in the order in which the songs were read, each song's title before the names it brought, so one pass
 * finds everything and a place in it leads back to its song in a few reads. The hits come in that order: folder by folder.
 * Genres and the artist "Various artists" are not found.
 * LS_BEGINS gives only names with a word that begins with the letters, LS_WITHIN only the others: a word begins after a
 * space or a sign, but not after an apostrophe in a word ("It's"). A name and its reading count as one.
 *
 * No state: a search goes on from where the last call stopped, and a new one just begins. Portable C, no kernel calls
 * (host-tested: tools/tests/test_libsearch_host.py).
 */
#ifndef MUNIX_LIBSEARCH_H
#define MUNIX_LIBSEARCH_H

#include "munix/collate.h"
#include "munix/libread.h"

#define LS_MOST 24u                              /* characters that count; what is typed after them doesn't */
struct ls_text {
    uint32_t n, c[LS_MOST];
    int signs;                                   /* they count, there is nothing else */
    const struct ls_more *more;                  /* ls_text: NULL */
};
/* another way a name may have the letters, asked where the name itself doesn't (kanji by their readings: munix/kanjiread.h) */
struct ls_more {
    int (*text)(void *ctx, const struct ls_text *k);     /* first, for the letters; 0: no use asking for these */
    int (*has)(void *ctx, const char *name);             /* 2: a word of it begins with them, 1: further on, 0: no */
    void *ctx;
};
/* what to look for, UTF-8; returns k->n: 0 for nothing but spaces */
uint32_t ls_text(struct ls_text *k, const char *s);
/* a text's next character that counts, 0: the end; *start = 1 if a word begins with it (else left as it is) */
uint32_t ls_char(struct col_walk *w, int signs, int *start);

enum { LS_SONGS = 1, LS_ARTISTS = 2, LS_ALBUMS = 4, LS_BEGINS = 8, LS_WITHIN = 16 };      /* LIB_S_* */
struct ls_hit { uint32_t kind, num; };           /* LIB_R_SONG, _ARTIST or _ALBUM, and its number (lib_row.num) */
/* the next hit from *at on (0: the start), at most *sectors of texts further: 1 = *h, 0 = none so far or no more, and *at
   is LIB_NOROW at the end; LQ_EIO. *sectors: what is left of it */
int ls_next(struct lib_reader *q, const struct ls_text *k, unsigned kinds, uint32_t *at, uint32_t *sectors, struct ls_hit *h);

/* a request of the app interface (LIB_SEARCH): for lib_reader.search. It looks through LS_SLICE sectors of texts at most:
   nobody waits long for the index meanwhile, and the next letter typed isn't held up */
#define LS_SLICE 32u
int ls_rows(struct lib_reader *q, struct lib_search *s, struct lib_row *r, uint32_t *n);
int ls_rows_by(struct lib_reader *q, struct lib_search *s, struct lib_row *r, uint32_t *n, const struct ls_more *more);      /* more: may be NULL */

#endif
