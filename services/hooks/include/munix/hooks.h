/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Hooks into a firmware's main loop. A service adds a struct svc_hook before the loop starts; the loop calls the four
 * hooks_* functions and names no service. A service that isn't in the image leaves nothing behind.
 *
 * Every function is called in the loop's own task and holds up everything else in it: keep them short, no card or flash
 * access; signal a task of your own instead. They are called in the order they were added.
 */
#ifndef MUNIX_HOOKS_H
#define MUNIX_HOOKS_H

#include <stdint.h>

struct svc_hook {
    void (*tick)(void *ctx, uint32_t t_ms);      /* about every every_ms; any of the functions may be NULL */
    void (*status)(void *ctx);                   /* the status pages are about to be written */
    void (*stopping)(void *ctx);                 /* once, before the firmware switches off: start nothing new */
    int (*busy)(void *ctx);                      /* after stopping(): nonzero while a write must still finish */
    void *ctx;
    uint16_t every_ms;                           /* 0: at every round of the loop */
    /* the service leaves these 0 */
    uint8_t on;
    uint32_t last_ms;
    struct svc_hook *next;
};

void hooks_add(struct svc_hook *h);              /* before the loop; a second time does nothing */
void hooks_run(uint32_t t_ms);                   /* the ticks that are due */
void hooks_status(void);
void hooks_stopping(void);                       /* however often it is called, each service hears it once */
int hooks_busy(void);                            /* wait for 0, up to a limit of the firmware's own, then switch off */

#endif
