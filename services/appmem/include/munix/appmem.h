/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Memory for the running app beside its own (app ABI 1.4, SYS_MEM_GET and the others): what its arena has left is a pool
 * (munix/mem.h). A firmware without this part answers SYS_ENOSYS, and its apps run without.
 *
 *   appmem_start(&m, img, task)        in apprun's started(): the app exists and hasn't run yet
 *   appmem_end(&m)                     it has ended: what it held is free
 *
 * The base may borrow from the pool too: mem_get(&m.pool, id, ...) with an id from APPMEM_BASE on. The arena is the next app's
 * as a whole, so all of that is given back before the next app is loaded: appmem_clear() says whether it is.
 */
#ifndef MUNIX_APPMEM_H
#define MUNIX_APPMEM_H

#include "munix/app_loader.h"
#include "munix/kernel.h"
#include "munix/mem.h"

enum { APPMEM_APP = 1, APPMEM_BASE = 2 };

struct appmem {
    struct mem_pool pool;
    struct k_task *task;                         /* the app that has it; NULL: none, or one without MAPP_F_POOL */
    volatile uint32_t wanted;                    /* bytes in one piece that somebody waits for */
};

/* own: a byte for each KiB of the arena, own_bytes of them; one appmem in a firmware. base: NULL, or the table of a firmware
   whose base borrows too: [APPMEM_APP] = APPMEM_HOLDER_APP, [APPMEM_BASE] = its own */
void appmem_ask_app(void *ctx, uint32_t bytes);
#define APPMEM_HOLDER_APP { .want = appmem_ask_app }
void appmem_start(struct appmem *m, const struct app_image *img, struct k_task *t, uint8_t *own, uint32_t own_bytes,
                  const struct mem_holder *base);
void appmem_end(struct appmem *m);
/* somebody in the base wants a piece this large (0: no longer): the app is told, if there is none (APP_EV_MEMORY) */
void appmem_want(struct appmem *m, uint32_t bytes);
int appmem_clear(const struct appmem *m);        /* nobody holds anything */

#endif
