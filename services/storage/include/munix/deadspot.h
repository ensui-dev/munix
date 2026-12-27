/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Places of a card not to read again (M-064). Some cards go silent at a place they can't read, and only answer again
 * after a new identification; who then reads the same place starts that over, for ever. The second time the card goes
 * silent at a place, the place is remembered, and reads of it are refused before they reach the card. A few places are
 * kept, so that one in a folder and one in a song don't push each other out.
 *
 * dead_check, dead_silent and dead_back belong to the one task that reads the device. dead_forget and dead_piece may be
 * called from any task, without a lock: a place just being entered may be missed for that one call. No kernel calls.
 * Portable C (host-tested: tools/tests/test_deadspot_host.py).
 */
#ifndef MUNIX_DEADSPOT_H
#define MUNIX_DEADSPOT_H

#include <stdint.h>

#define DEAD_PLACES 4u
#define DEAD_NEAR   1024u                        /* sectors: a new such place this close to a remembered one joins it */

struct dead_span { volatile uint32_t lba, n; };  /* n = 0: none */
struct deadspot {                                /* all zero: nothing remembered */
    struct dead_span at[DEAD_PLACES];            /* the places not to read */
    struct dead_span once[DEAD_PLACES];          /* where it went silent one time */
    uint8_t next_at, next_once;                  /* the oldest of each: replaced next */
    uint8_t silent;                              /* it went silent and is not back yet */
    volatile uint8_t forget;
};

/* before a read: 1 = refuse it (BLK_ENODATA), it touches such a place */
int dead_check(struct deadspot *d, uint32_t lba, uint32_t n);
/* this read found the card silent. Until dead_back only the first one counts: the others say nothing about their place */
void dead_silent(struct deadspot *d, uint32_t lba, uint32_t n);
/* the card answers again */
void dead_back(struct deadspot *d);
/* another card, or the user asks again: every place gets its chance */
void dead_forget(struct deadspot *d);
/* how many of the n sectors from lba are of one kind, so that a long read can end at a place's edge: *place = 0 they may
   be read, else the size of the place they lie in */
uint32_t dead_piece(const struct deadspot *d, uint32_t lba, uint32_t n, uint32_t *place);

#endif
