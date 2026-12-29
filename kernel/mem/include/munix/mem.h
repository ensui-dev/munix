/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Memory that changes hands while the system runs. A pool is one stretch of RAM; the kernel knows the holder of each KiB
 * of it. Nothing is promised twice and nothing is moved: a request gets a piece or NULL, at once, and a piece stays where
 * it is until its holder gives it back or is gone (mem_drop()).
 *
 * An area may have a home: a holder with the first right to that place (the screen to its frame buffer). Others borrow it.
 * mem_claim() asks them for it; from then on nobody new gets a part of it, and with the last piece given back it is the
 * claimer's, who is told.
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
    MEM_NEEDED = 0,                              /* never asked for; taken from the pool's low end */
    MEM_SPARE = 1,                               /* asked for when others want room; from the high end */
};

struct mem_holder {
    void (*want)(void *ctx);                     /* somebody wants room: give back what can be spared. NULL: never asked */
    void (*got)(void *ctx);                      /* the area claimed is yours now */
    void *ctx;
};

struct mem_pool {
    uintptr_t base;
    uint32_t steps;
    uint8_t *own;                                /* [steps]: the holder's id, 0 = free */
    struct mem_holder who[MEM_HOLDERS];
    uint32_t claim_at, claim_n;                  /* the area claimed, in steps; claim_n 0: none */
    uint8_t claim_id;
    uint32_t scribbles;                          /* kernel-mem.check: pieces written to after they were given back, */
    uintptr_t scribble_at;                       /* and the last such word */
};

/* own[] has bytes / MEM_STEP entries; base and bytes are multiples of MEM_STEP */
void mem_pool_init(struct mem_pool *p, uintptr_t base, uint32_t bytes, uint8_t *own);
int mem_holder(struct mem_pool *p, unsigned id, const struct mem_holder *h);   /* 0, or -1: no such id */

void *mem_get(struct mem_pool *p, unsigned id, uint32_t bytes, enum mem_kind kind);   /* cleared; NULL: no room */
/* a piece, or any part of one in whole steps. -1: not all of it is the caller's (nothing happened) */
int mem_put(struct mem_pool *p, unsigned id, void *at, uint32_t bytes);
void mem_drop(struct mem_pool *p, unsigned id);  /* all it holds and claims: its task is gone */

/* the area at its place: 1 = yours now (not cleared), 0 = its holders were asked, got() follows, -1 = not in the pool, or
   another claim is open */
int mem_claim(struct mem_pool *p, unsigned id, void *at, uint32_t bytes);
void mem_ask(struct mem_pool *p, unsigned id);   /* tells everybody else with a want() who holds something */

int mem_owns(const struct mem_pool *p, unsigned id, uintptr_t at, uint32_t bytes);    /* all of it: for pointer checks */
void mem_info(const struct mem_pool *p, uint32_t *free_bytes, uint32_t *largest);

#endif
