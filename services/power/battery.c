/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Battery monitor: include/munix/battery.h. */
#include <stdint.h>
#include "munix/battery.h"

/* Level by voltage, a typical Li-po open-circuit curve at room temperature [est: generic, not measured on this cell;
 * the rundown experiment in design review P4 replaces it]: mV, % (descending). */
static const uint16_t curve[][2] = {
    { 4180u, 100u }, { 4100u, 92u }, { 4000u, 81u }, { 3900u, 69u }, { 3800u, 53u }, { 3750u, 42u }, { 3700u, 30u },
    { 3650u, 20u }, { 3600u, 13u }, { 3550u, 8u }, { 3500u, 5u }, { 3450u, 3u }, { 3400u, 1u }, { 3300u, 0u },
};
#define NCURVE (sizeof curve / sizeof curve[0])

unsigned bat_level_of(uint32_t mv)
{
    if (mv >= curve[0][0])
        return 100u;
    for (unsigned i = 1; i < NCURVE; i++)
        if (mv >= curve[i][0]) {
            uint32_t hi_mv = curve[i - 1][0], lo_mv = curve[i][0], hi = curve[i - 1][1], lo = curve[i][1];
            return (unsigned)(lo + ((mv - lo_mv) * (hi - lo) + (hi_mv - lo_mv) / 2u) / (hi_mv - lo_mv));
        }
    return 0u;
}

void bat_init(struct bat *b, const struct bat_cfg *c)
{
    static const struct bat_cfg def = BAT_CFG_DEFAULT;
    *b = (struct bat){ .c = c ? *c : def, .fresh = 1 };
}

int bat_boot_ok(const struct bat_cfg *c, uint32_t mv, int vbus)
{
    static const struct bat_cfg def = BAT_CFG_DEFAULT;
    if (!c) c = &def;
    return vbus || mv >= c->boot_mv;
}

/* how long a condition has held: since = ms + 1 when it began, 0 = not holding */
static uint32_t held(uint32_t *since, int cond, uint32_t now)
{
    if (!cond) { *since = 0; return 0; }
    if (!*since) *since = now + 1u;
    return now + 1u - *since;
}

unsigned bat_sample(struct bat *b, uint32_t mv, int vbus, uint32_t now_ms)
{
    unsigned ev = 0;
    uint32_t before = b->mv;
    b->mv = mv;
    vbus = vbus ? 1 : 0;
    if (vbus != b->charging) {
        b->charging = (uint8_t)vbus;
        ev |= BAT_EV_CHARGER;
        b->rest_mv = vbus && !b->fresh && !b->settling ? (uint16_t)before : 0u;
        b->settling = 1;                        /* charging lifts the reading; without it the cell relaxes */
        b->settle_at = now_ms + b->c.settle_ms;
    }
    if (vbus || b->off) {                       /* nothing to decide on USB power, or already decided */
        b->below_warn = b->below_off = b->below_floor = 0;
        if (b->off) return ev;
        if (b->settling && (int32_t)(now_ms - b->settle_at) >= 0) {
            b->settling = 0;
            if (b->rest_mv) b->lift_mv = (uint16_t)(mv > b->rest_mv ? mv - b->rest_mv : 0u);
        }
        unsigned up = bat_level_of(mv > b->lift_mv ? mv - b->lift_mv : 0u);
        if (b->fresh || (!b->settling && (up >= b->level + 3u || (up == 100u && b->level < 100u)))) {
            b->level = (uint8_t)up;
            b->fresh = 0;
            ev |= BAT_EV_LEVEL;
        }
        return ev;
    }
    if (b->settling) {
        if ((int32_t)(now_ms - b->settle_at) < 0)
            return ev;
        b->settling = 0;
        b->fresh = 1;                           /* show the relaxed level at once */
    }
    unsigned lv = bat_level_of(mv);
    if (b->fresh || lv + 3u <= b->level || lv >= b->level + 3u) {
        if (b->fresh || lv != b->level) ev |= BAT_EV_LEVEL;
        b->level = (uint8_t)lv;
        b->fresh = 0;
    }
    if (held(&b->below_floor, mv < b->c.floor_mv, now_ms) >= b->c.floor_ms ||
        held(&b->below_off, mv < b->c.off_mv, now_ms) >= b->c.off_ms) {
        b->off = 1;
        return ev | BAT_EV_OFF;
    }
    if (b->warned && mv >= b->c.warn_mv + 50u)
        b->warned = 0;
    if (!b->warned && held(&b->below_warn, mv < b->c.warn_mv, now_ms) >= b->c.warn_ms) {
        b->warned = 1;
        ev |= BAT_EV_WARN;
    }
    return ev;
}
