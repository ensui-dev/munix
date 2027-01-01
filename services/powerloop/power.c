/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The battery, Power held and the screen's idle time: munix/power.h. */
#include "munix/power.h"
#include "munix/kernel.h"
#include "munix/board.h"
#include "munix/input.h"

#define FIRST_MS 200u                            /* the input service's battery mean has its first samples */
#define EVERY_MS 500u

static unsigned supply(void) { return !board_usb_power() ? BAT_ON_CELL : board_charging() ? BAT_CHARGING : BAT_IDLE; }

int power_start(struct power *p, const struct pm_ops *ops, const struct pm_policy *policy)
{
    *p = (struct power){ 0 };
    uint32_t t;
    while ((t = (uint32_t)(k_now() / K_TICKS_PER_MS)) < FIRST_MS) k_sleep(5u * K_TICKS_PER_MS);
    pm_init(&p->pm, ops, policy, t);
    bat_init(&p->bat);
    uint32_t mv = input_battery_mv();
    if (!bat_boot_ok(mv, board_usb_power())) { p->bat.mv = mv; return 0; }     /* the caller's switch-off goes by it */
    (void)bat_sample(&p->bat, mv, supply(), t);
    p->bat_ms = t;
    return 1;
}

unsigned power_step(struct power *p, uint32_t t)
{
    unsigned r = 0;
    if (t - p->bat_ms >= EVERY_MS) {
        p->bat_ms = t;
        unsigned e = bat_sample(&p->bat, input_battery_mv(), supply(), t);
        if (e & BAT_EV_OFF) r |= POWER_EMPTY;
        if (e & BAT_EV_WARN) r |= POWER_LOW;
        if (e & (BAT_EV_LEVEL | BAT_EV_CHARGER)) r |= POWER_LEVEL;
    }
    if (pm_power_hold(&p->hold, input_power_down(), input_key_down() != KEY_NONE, t)) r |= POWER_HELD;
    pm_tick(&p->pm, t);
    return r;
}
