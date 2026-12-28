/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What every firmware with a battery does in its main loop: the cell's level, a warning and the moment to switch off
 * (munix/battery.h), Power held to switch off, the screen's idle time (munix/pm.h). The firmware gets told; what it
 * shows and how it ends is its own: save, then system_power_off().
 */
#ifndef MUNIX_POWER_H
#define MUNIX_POWER_H

#include <stdint.h>
#include "munix/pm.h"
#include "munix/battery.h"

struct power {
    struct pm pm;                                /* the keys and the wheel go through pm_key(&p->pm, ...) first */
    struct bat bat;                              /* bat.level: percent */
    struct pm_hold hold;
    uint32_t bat_ms;
};

enum { POWER_HELD = 1u,                          /* Power was held 2 s: switch off */
       POWER_EMPTY = 2u,                         /* the cell is empty: switch off now */
       POWER_LOW = 4u,                           /* the cell is low: said once */
       POWER_LEVEL = 8u };                       /* another level or a charger: show it */

/* from the main task, after input_init(): waits for the battery's first readings (until 200 ms after the start).
   0: the cell is too low to run on, switch off. The screen counts as on */
int power_start(struct power *p, const struct pm_ops *ops, const struct pm_policy *policy);
/* once in every round of the loop, after the keys, at least every 100 ms: POWER_* bits */
unsigned power_step(struct power *p, uint32_t now_ms);

#endif
