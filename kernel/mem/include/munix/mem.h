/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Memory that changes hands while the system runs. A pool is one stretch of RAM; the kernel knows the holder of each KiB
 * of it. Nothing is promised twice and nothing is moved: a request gets a piece or NULL, at once, and a piece stays where
 * it is until its holder gives it back or is gone (mem_drop()).
 *
 * An area may have a home: a holder with the first right to that place (the screen to its frame buffer). Others borrow it.
 * mem_claim() asks them for it; from then on nobody new gets a part of it, and with the last piece given back it is the
 * claimer's, who is told. Such a pool lends only to who promised to give back in time (lend_ms), so nobody has to be stopped
 * for it.
 *
 * Three ways to hold: needed (never asked for), spare (asked for, given back within back_ms), and as a cache: what can be made
 * again is taken without asking, the moment somebody needs the room. A cache's holder looks before each use (mem_use()), and
 * what it is using stays until mem_done().
 *
 * A piece is given back when nothing touches it any more: no DMA, no other core, no request under way. There is no MPU to
 * stop a late write; the option kernel-mem.check finds one.
 *
 * Any task, no interrupt handler. The callbacks run in the task that called, outside the critical section: they only set a
 * flag or notify. A pass over the owner table is made with the scheduler shut out: 256 KiB are 256 bytes.
 * Host-tested: tools/tests/test_mem_host.py.
 */
#ifndef MUNIX_MEM_H
#define MUNIX_MEM_H

#include <stdint.h>

#define MEM_STEP 1024u                           /* sizes are rounded up to it */
#define MEM_HOLDERS 16u                          /* ids 1..15; 0 = free */

enum mem_kind {
    MEM_NEEDED = 0,                              /* kept long: from the pool's low end */
    MEM_SPARE = 1,                               /* back soon, or a cache: from the high end */
};

/* who may hold parts of a pool: a constant table, the id is the index (0 stays empty) */
struct mem_holder {
    void (*want)(void *ctx, uint32_t bytes);     /* somebody wants so much: give back what can be spared. NULL: never asked */
    void (*got)(void *ctx);                      /* the area claimed is yours now */
    void *ctx;
    uint16_t back_ms;                            /* asked, it gives back within this. 0: no promise */
    uint8_t cache;                               /* 1: taken without asking while it isn't in use */
};

struct mem_pool {
    uintptr_t base;
    uint32_t steps;
    uint8_t *own;                                /* [steps]: the holder's id, 0 = free */
    const struct mem_holder *who;                /* [holders] */
    uint8_t holders;
    uint8_t used[MEM_HOLDERS];                   /* a cache's: 1 between mem_use() and mem_done() */
    uint16_t lend_ms;                            /* set after init: who needs longer to give back, or has no want(), gets nothing. 0: anybody */
    uint32_t claim_at, claim_n;                  /* the area claimed, in steps; claim_n 0: none */
    uint8_t claim_id;
    uint32_t plain;                              /* kernel-mem.check: steps of the area settled last, all of it given back */
    uint32_t scribbles;                          /* kernel-mem.check: pieces written to after they were given back, */
    uintptr_t scribble_at;                       /* and the last such word */
};

/* own[] has bytes / MEM_STEP entries; base and bytes are multiples of MEM_STEP */
/* one task per id: mem_drop() gives back all that the id holds, whoever asked for it */
void mem_pool_init(struct mem_pool *p, uintptr_t base, uint32_t bytes, uint8_t *own, const struct mem_holder *who, unsigned holders);

/* cleared; NULL: no room, or no promise that this pool accepts. Caches go when there is no room without them; never for a cache */
void *mem_get(struct mem_pool *p, unsigned id, uint32_t bytes, enum mem_kind kind);
/* a piece, or any part of one in whole steps. -1: not all of it is the caller's (nothing happened) */
int mem_put(struct mem_pool *p, unsigned id, void *at, uint32_t bytes);
void mem_drop(struct mem_pool *p, unsigned id);  /* all it holds and claims: its task is gone */

/* the area at its place: 1 = yours now (not cleared), 0 = its holders were asked, got() follows, -1 = not in the pool, or
   another claim is open */
int mem_claim(struct mem_pool *p, unsigned id, void *at, uint32_t bytes);
void mem_ask(struct mem_pool *p, unsigned id, uint32_t bytes);   /* tells everybody else with a want() who holds something */
uint32_t mem_waiting(const struct mem_pool *p);  /* who still keeps the claimed area from its claimer: a bit per id */

/* a cache's piece, before each use: 1 = still there, and it stays until mem_done(); 0 = gone, in part at least: mem_put() what
   is left or mem_drop(), and make it again. One use at a time for a holder, of one piece: 0 too while one is open. And 0 while
   somebody waits for anything it holds. Never held over a wait for a card or for other memory */
int mem_use(struct mem_pool *p, unsigned id, const void *at, uint32_t bytes);
void mem_done(struct mem_pool *p, unsigned id);

int mem_owns(const struct mem_pool *p, unsigned id, uintptr_t at, uint32_t bytes);    /* all of it: for pointer checks */
void mem_info(const struct mem_pool *p, uint32_t *free_bytes, uint32_t *largest);     /* without caches and a claimed area */

#endif
