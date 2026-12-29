/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The display's light, between those who want it changed and the board that makes it: the brightness that is set, one on
 * trial over it, and the screen on or off. In percent, even to the eye; 0 is dark, 1 the least that can be seen. What that
 * means for the hardware is the board's (board_backlight()); apps ask through the system service (munix/svc_system.h).
 *
 * A trial is over by itself: when its time is up, or when the screen goes off. So a brightness that its user can't read
 * is never one they are left with. And 0 from an earlier run isn't taken up at the start: `start` percent then, until
 * somebody chooses 0 again; switching off and on always brings the picture back.
 *
 * light_on() and light_step() are for one task, which alone calls show(); the others are for any task. No kernel calls.
 * Host-tested: tools/tests/test_light_host.py.
 */
#ifndef MUNIX_LIGHT_H
#define MUNIX_LIGHT_H

#include <stdint.h>

struct light {
    void (*show)(unsigned percent);
    uint8_t start, on;
    volatile uint8_t set, chosen;                /* the setting; 0 counts once chosen in this run */
    volatile uint8_t trying, try_pct, news;
    volatile uint32_t try_end;
};

void light_init(struct light *l, void (*show)(unsigned percent), unsigned saved, unsigned start);   /* off, until light_on() */
void light_choose(struct light *l, unsigned percent);   /* its user's choice: ends a trial. (Saving it is the caller's) */
void light_saved(struct light *l, unsigned percent);    /* the setting as it was saved or read again: not a choice */
void light_try(struct light *l, unsigned percent, uint32_t ms, uint32_t now);   /* ms 0: ends the trial */
void light_on(struct light *l, int on);                 /* the screen's light on or off, at once */
void light_step(struct light *l, uint32_t now);         /* now and then: shows what changed, ends a trial */
unsigned light_now(const struct light *l);              /* what shows, 0 when dark or off */

#endif
