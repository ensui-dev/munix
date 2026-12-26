// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) the MUNIX contributors
/*
 * Power manager (services/power), see munix/pm.h. Order of the steps:
 *  off: display held (no flush can start), backlight off, panel to sleep, input low-wake, clock down;
 *  on:  clock up, input sampling back, panel awake, flushes resume (the held frame goes out), backlight on last,
 *       so the first lit picture is a whole one.
 */
#include <stdint.h>
#include "config.h"
#include "munix/pm.h"

/* R-IN-3: play/pause, prev / next and the wheel work with the screen off; other keys do nothing */
const struct pm_policy pm_policy_default = {
    .pass_keys = PM_KEY(KEY_START) | PM_KEY(KEY_LEFT) | PM_KEY(KEY_RIGHT),
    .wheel = 1, .other_wakes = 0, .panel_sleep = 1, .clock_low = 1, .lowwake = 1, .off_after_ms = 30000u,
};

/* the stock "Screen-Off Button Settings" key sets [AP30 display_input.md]; stock leaves the panel awake */
const struct pm_policy pm_policy_stock[4] = {
    { PM_KEY(KEY_RIGHT) | PM_KEY(KEY_LEFT) | PM_KEY(KEY_A), 0, 0, 0, 0, 0, 30000u },   /* Prev/Next */
    { PM_KEY(KEY_UP) | PM_KEY(KEY_DOWN), 1, 0, 0, 0, 0, 30000u },                     /* Volume keys */
    { 0, 0, 0, 0, 0, 0, 30000u },                                                     /* All disabled */
    { (uint16_t)(0xFFFEu & ~PM_KEY(KEY_B) & ~PM_KEY(PM_KEY_POWER)), 1, 0, 0, 0, 0, 30000u },   /* All but B */
};

#define CALL(f, a) do { if (p->ops && p->ops->f) p->ops->f(a); } while (0)

static void go_off(struct pm *p, uint32_t now)
{
    if (p->off)
        return;
    CALL(display_hold, 1);
    CALL(backlight, 0);
    p->did_sleep = p->pol.panel_sleep;
    p->did_lowwake = p->pol.lowwake;
    p->did_low = p->pol.clock_low;
    if (p->did_sleep) CALL(panel_sleep, 1);
    if (p->did_lowwake) CALL(input_lowwake, 1);
    if (p->did_low) CALL(clock_low, 1);
    p->off = 1;
    p->off_since_ms = now;
    p->st.offs++;
    CALL(changed, 1);
}

static void go_on(struct pm *p, uint32_t now)
{
    if (!p->off)
        return;
    if (p->did_low) CALL(clock_low, 0);
    if (p->did_lowwake) CALL(input_lowwake, 0);
    if (p->did_sleep) CALL(panel_sleep, 0);
    CALL(display_hold, 0);
    CALL(backlight, 1);
    p->off = 0;
    p->st.off_ms_total += now - p->off_since_ms;
    p->st.ons++;
    p->last_activity_ms = now;
    CALL(changed, 0);
}

void pm_init(struct pm *p, const struct pm_ops *ops, const struct pm_policy *pol, uint32_t now_ms)
{
    *p = (struct pm){ 0 };
    p->ops = ops;
    p->pol = pol ? *pol : pm_policy_default;
    p->last_activity_ms = now_ms;
}

void pm_set_policy(struct pm *p, const struct pm_policy *pol)
{
    p->pol = *pol;                               /* new steps apply from the next switch-off; the wake undoes
                                                    the ones taken (did_*) */
}

void pm_screen(struct pm *p, int on, uint32_t now_ms)
{
    p->last_activity_ms = now_ms;
    if (on) go_on(p, now_ms); else go_off(p, now_ms);
}

void pm_activity(struct pm *p, uint32_t now_ms)
{
    if (!p->off)
        p->last_activity_ms = now_ms;
}

int pm_key(struct pm *p, unsigned key, unsigned type, uint32_t now_ms)
{
    if (p->swallow_key == key + 1u) {            /* the rest of the press that woke the screen */
        if (type == PM_EV_SHORT_RELEASE || type == PM_EV_LONG_RELEASE)
            p->swallow_key = 0;
        return PM_DROP;
    }
    if (key == PM_KEY_POWER) {
        if (type == PM_EV_SHORT_RELEASE) {       /* toggle; the event is the manager's */
            if (p->off) go_on(p, now_ms); else go_off(p, now_ms);
            p->last_activity_ms = now_ms;
            return PM_DROP;
        }
        if (type == PM_EV_PRESS)
            return PM_DROP;
        return PM_PASS;                          /* long press, repeats: the app's (power-off), on or off as stock */
    }
    if (!p->off) {
        p->last_activity_ms = now_ms;
        return PM_PASS;
    }
    if (key < 16u && (p->pol.pass_keys & PM_KEY(key))) {
        p->st.passed_off++;
        return PM_PASS;                          /* pocket control: no wake, no screen */
    }
    if (p->pol.other_wakes && type == PM_EV_PRESS) {
        go_on(p, now_ms);
        p->st.wakes_by_other++;
        p->swallow_key = (uint8_t)(key + 1u);
        return PM_DROP;
    }
    p->st.dropped_off++;
    return PM_DROP;
}

int pm_wheel(struct pm *p, int32_t detents, uint32_t now_ms)
{
    if (!detents)
        return PM_DROP;
    if (!p->off) {
        p->last_activity_ms = now_ms;
        return PM_PASS;
    }
    if (p->pol.wheel) {
        p->st.passed_off++;
        return PM_PASS;
    }
    p->st.dropped_off++;
    return PM_DROP;
}

void pm_tick(struct pm *p, uint32_t now_ms)
{
    if (!p->off && p->pol.off_after_ms && now_ms - p->last_activity_ms >= p->pol.off_after_ms) {
        go_off(p, now_ms);
        p->st.timeouts++;
    }
}

int pm_power_hold(struct pm_hold *h, int power_down, int other, uint32_t now_ms)
{
    if (!power_down) {
        *h = (struct pm_hold){ .armed = 1 };     /* seen up: the next press is a new one */
        return 0;
    }
    if (!h->down) {
        h->down = 1;
        h->since_ms = now_ms;
    }
    if (other) h->spoiled = 1;
    if (!h->armed || h->spoiled || now_ms - h->since_ms < PM_HOLD_MS)
        return 0;
    h->armed = 0;                                /* once per press */
    return 1;
}
