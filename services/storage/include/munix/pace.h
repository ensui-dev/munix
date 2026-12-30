/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Work on a storage device that can wait, beside a reader that can't. The block server (munix/blk.h) already lets the most
 * urgent caller go first, but a write that has begun can't be interrupted, and a card may take 250 ms for one. So whoever
 * writes, or reads a lot, for something that can wait asks here before each piece: it may begin only while the music has
 * more sound in hand than the piece can take. Not at fixed times: a FLAC empties the buffers slowly, an uncompressed track
 * several times faster.
 *
 *   while (more) {
 *       if (pace_wait(&pace, me, PACE_WRITE, 1000, &tm) != PACE_GO) ...    given up, or not while this plays
 *       t0 = now; blk_write(...); pace_took(&pace, me, PACE_WRITE, now - t0, now_ms);
 *   }
 *
 * One struct pace per device, shared by all who work on it:
 *  - While music plays one piece at a time is on its way, whoever it belongs to: two that both saw enough sound would
 *    together take twice as long. PACE_GO is the turn; pace_took() gives it back and must follow. A turn not given back is
 *    lost for PACE_LOST_MS only.
 *  - Who found the turn taken goes before the one who had it, so a long copy and an index both get on.
 *  - The slowest piece counts for 10 to 20 minutes: one odd pause doesn't stop the work for as long as the card is in.
 * Never wait while holding a lock the player may need: it couldn't fill its buffers, and the wait would never end.
 * What can't wait (saving before the power goes) doesn't ask.
 *
 * For any task, not for an interrupt or the device's own server; no kernel calls. Host-tested: tools/tests/test_pace_host.py.
 */
#ifndef MUNIX_PACE_H
#define MUNIX_PACE_H

#include <stdint.h>

#define PACE_FREE 0xFFFFFFFFu                    /* nothing that can't wait is read from this device */

struct pace_hand {
    uint32_t us;                                 /* how long the reader lasts without the device, or PACE_FREE */
    uint32_t full_us;                            /* ... and how long with full buffers */
};

/* what is asked for, whatever was seen, as far as the buffers can hold that much; for a write 250 ms */
#define PACE_READ_US  100000u
#define PACE_WRITE_US 250000u
#define PACE_LEAST_US 50000u                     /* never less than this, nor than the slowest piece seen and a quarter more */
#define PACE_KEEP_MS  600000u
#define PACE_LOST_MS  5000u                      /* longer than the drivers' limits for one command */

enum { PACE_READ = 0, PACE_WRITE = 1 };
enum { PACE_WAIT = 0, PACE_GO = 1, PACE_NEVER = 2 };    /* NEVER: the buffers are too short for this device, however full */

struct pace {                                    /* zeroed, hand set */
    void (*hand)(void *ctx, struct pace_hand *h);
    void *ctx;
    uint32_t known_us;                           /* a write's longest time, if known: it isn't forgotten */
    volatile uint32_t pieces, waits;             /* for a test page: pieces done, times one had to wait */
    volatile uint32_t slow[2][2];                /* the slowest read and write: since `since`, and in the time before */
    volatile uint32_t since;
    uint32_t turn;                               /* 0: free; else when it was taken, | 1 */
    const void *volatile holder, *volatile next; /* next: who found it taken */
    volatile uint32_t next_ms;
};

/* who: any address of the caller's own. At once; PACE_GO: it has the turn */
int pace_try(struct pace *p, const void *who, unsigned what, uint32_t now_ms);
/* after each piece that had PACE_GO, done or not: how long it took */
void pace_took(struct pace *p, const void *who, unsigned what, uint32_t us, uint32_t now_ms);
/* the slowest that counts now */
uint32_t pace_slowest(const struct pace *p, unsigned what);
/* another card: what was seen is forgotten */
void pace_forget(struct pace *p);

struct pace_time {
    uint32_t (*ms)(void);
    void (*nap)(uint32_t ms);
    int (*stop)(void);                           /* NULL, or not 0: given up */
};
/* until a piece may begin, at most this long. PACE_GO; PACE_NEVER at once; PACE_WAIT: the time is up, or stop */
int pace_wait(struct pace *p, const void *who, unsigned what, uint32_t most_ms, const struct pace_time *t);

#endif
