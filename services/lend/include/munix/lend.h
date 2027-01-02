/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A piece of RAM with two users that never need it at once: its owner, who may ask for it back at any time, and one
 * borrower. In the player: the USB class's transfer buffers, and the library while it builds its index.
 *
 * The owner never takes it: it asks (*stop = 1) and waits for lend_back(), as the borrower may be in the middle of a
 * card access into it, which takes as long as the card likes. tell() then wakes the owner. No kernel calls beside the
 * critical section; owner and borrower may be different tasks. Host-tested: tools/tests/test_lend_host.py.
 */
#ifndef MUNIX_LEND_H
#define MUNIX_LEND_H

#include <stdint.h>

struct lend {
    void *p;
    uint32_t bytes;
    void (*tell)(void);                          /* the owner's wake-up, called in the borrower's task; may be NULL */
    volatile uint8_t *stop;                      /* the borrower's stop byte, while it has the piece */
    volatile uint8_t who, asked;                 /* LEND_*; the owner waits for it */
    volatile uint32_t turns;                     /* how often it was handed out, to either. One more than when its last user had it:
                                                    nobody else did, and what was left in it is still there */
};
enum { LEND_FREE = 0, LEND_OWNER, LEND_OUT };

/* the borrower: the piece, or NULL while the owner has it or waits for it. *stop is cleared here and set when the owner
   wants the piece: finish the access under way, then lend_back() */
void *lend_take(struct lend *l, volatile uint8_t *stop);
void lend_back(struct lend *l);                  /* nothing of it is used from here on */
/* somebody else who would like to borrow it: its borrower, if there is one, is asked to give it back. Then lend_take() again after a while */
void lend_ask(struct lend *l);
/* the owner: the piece, or NULL when it is lent: the borrower has been asked, tell() follows, then ask again */
void *lend_own(struct lend *l);
void lend_free(struct lend *l);                  /* the owner needs it no more, or no longer waits for it */

#endif
