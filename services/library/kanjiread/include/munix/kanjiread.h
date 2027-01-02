/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Kanji found by their readings: a name with kanji has the typed kana if some readings of its kanji, one after the other,
 * give them. Any reading counts (the table has those in use and those of names), so nothing is guessed and little is missed, but a
 * few names are found that are read in another way. The table is a file (tools/kanjiread.py) read by sectors.
 * So that few kanji are looked up, kr_text first goes through the whole table once and marks the kanji that can begin the letters.
 * In the player this code is a piece (munix/piece.h): read from the image for a search, and gone afterwards.
 * Portable C, no kernel calls (host-tested: tools/tests/test_kanjiread_host.py).
 */
#ifndef MUNIX_KANJIREAD_H
#define MUNIX_KANJIREAD_H

#include "munix/libsearch.h"

#define KR_FIRST 0x4E00u
#define KR_COUNT 0x5200u
#define KR_HEAD 2u                               /* sectors of the file's head at most */
#define KR_CACHE 4u
struct kanjiread {
    int (*read)(void *ctx, uint32_t sector, void *dst);      /* one sector of the file, 0: read */
    void *ctx;
    uint32_t (*next)(struct col_walk *w, int signs, int *start);     /* ls_char: this code may lie apart from the search's */
    const volatile uint8_t *stop;                /* not 0: read no more, and find nothing; NULL: never */
    uint32_t head, sectors;
    struct ls_text k;                            /* what `may` is for; n 0: for nothing */
    uint32_t used[KR_CACHE], turn;               /* the sector each holds, + 1 */
    uint32_t may[KR_COUNT / 32u];
    union { uint8_t b[512]; uint16_t h[256]; } top[KR_HEAD], c[KR_CACHE];
};
/* 0: it is a table and can be used (read, ctx, next and stop are set, the rest is filled here) */
int kr_open(struct kanjiread *r);
/* makes it ready for these letters; 0: none of them is a kana, or the table can't be read: nothing to look for in it */
int kr_text(struct kanjiread *r, const struct ls_text *k);
/* as the search's own: 2: a word of s begins with them, 1: they are further on in it, 0 */
int kr_has(struct kanjiread *r, const char *s);

#endif
