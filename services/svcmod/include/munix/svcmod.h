/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Services loaded on demand (D-041; specs architecture.md § 6.7). A service is an app container of type
 * MAPP_TYPE_SERVICE in the firmware slot's resource store. svcmod_start() reads it into its RAM slot, checks it
 * against the store's CRC-32, lays it out (services/apps) and starts it as an unprivileged task. It reaches the
 * system through the system calls only; its capability slot 0 is the endpoint of its host, the part of the service
 * that stays in the base: the host keeps the requests of the apps, the hardware's pins and the state to show, so all
 * of these are right with the service not loaded, ended or crashed. The service asks its host for work.
 *
 * All calls come from one task (the owner), which looks with svcmod_tick(). Nothing here waits for the service.
 * There is no MPU: a fault ends only the service, but a wild write can still reach anything; the guard zones around
 * the slot catch the near ones.
 */
#ifndef MUNIX_SVCMOD_H
#define MUNIX_SVCMOD_H

#include <stdint.h>
#include "munix/kernel.h"
#include "munix/res.h"

struct svcmod;
/* RAM for one service at a time; several services may name the same slot. base: 8-byte aligned and DMA-capable if the
   store's reader needs it; guard bytes at each end stay the slot's (a multiple of 8, at most 256; 0: none) */
struct svcmod_slot {
    uint8_t *base;
    uint32_t size, guard;
    struct svcmod *user;                         /* the service in it, NULL = free */
};
struct svcmod_def {
    const char *res;                             /* its name in the resource store */
    struct svcmod_slot *slot;
    struct k_endpoint *host;                     /* capability slot 0 */
    struct k_task *owner;                        /* signalled with owner_bits when the service ends */
    uint32_t owner_bits;
    uint8_t prio;                                /* below the starting task's: it is granted its host before it runs */
};
struct svcmod {
    const struct svcmod_def *def;                /* set by svcmod_start */
    struct k_task task;
    uint8_t running, stopping, killed;
    uint8_t end;                                 /* how the last run ended: enum k_death */
    uint32_t stop_at, stop_ms;
};

enum {
    SVCMOD_OK = 0,
    SVCMOD_EBUSY = -1,                           /* it runs already, or its slot is taken */
    SVCMOD_ENOENT = -2,                          /* not in the store (a build without it) */
    SVCMOD_EIO = -3,                             /* read error, or the bytes are not the store's */
    SVCMOD_EREFUSED = -4,                        /* not a service, another ABI, a bad layout */
    SVCMOD_ENOMEM = -5,                          /* too big for the slot, or no task left */
    SVCMOD_EPARAM = -6,
};
enum { SVCMOD_OFF = 0, SVCMOD_RUNS, SVCMOD_STOPS, SVCMOD_ENDED };

/* sect: a sector buffer, used during the call. The slot's bytes are overwritten as soon as the read begins */
int svcmod_start(struct svcmod *m, const struct svcmod_def *d, const struct res_store *st, void *sect);
/* ask it to end (MAPP_SVC_EV_STOP); svcmod_tick() ends it by force once limit_ms have passed */
void svcmod_stop(struct svcmod *m, uint32_t now_ms, uint32_t limit_ms);
/* SVCMOD_ENDED once after it ended, by itself or by force (m->end, m->killed): its slot is free again */
int svcmod_tick(struct svcmod *m, uint32_t now_ms);

#endif
