/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Battery monitor: include/munix/battery.h. */
#include <stdint.h>
#include "munix/battery.h"

/* Level by voltage at rest, for a cell charged to 4.35 V (3.8 V nominal, as this one): mV, % (descending). The mean of two
 * such cells measured by others, which agree within 20 mV; the top two points as our full cell reads. The table of a 4.2 V
 * cell showed 100 % for the first tenth and 20 % with 7 % left [est: +-5 points until a rundown on the device] */
static const uint16_t curve[][2] = {
    { 4300u, 100u }, { 4255u, 95u }, { 4207u, 90u }, { 4097u, 80u }, { 3998u, 70u }, { 3918u, 60u }, { 3869u, 55u },
    { 3835u, 50u }, { 3812u, 45u }, { 3794u, 40u }, { 3780u, 35u }, { 3768u, 30u }, { 3754u, 25u }, { 3734u, 20u },
    { 3710u, 16u }, { 3686u, 13u }, { 3677u, 10u }, { 3663u, 6u }, { 3642u, 5u }, { 3540u, 3u }, { 3458u, 2u },
    { 3331u, 1u }, { 3200u, 0u },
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

void bat_init(struct bat *b)
{
    *b = (struct bat){ .fresh = 1, .lift_mv = BAT_LIFT_MV };
}

int bat_boot_ok(uint32_t mv, int vbus)
{
    return vbus || mv >= BAT_BOOT_MV;
}

/* how long a condition has held: since = ms + 1 when it began, 0 = not holding */
static uint32_t held(uint32_t *since, int cond, uint32_t now)
{
    if (!cond) { *since = 0; return 0; }
    if (!*since) *since = now + 1u;
    return now + 1u - *since;
}

/* the level the cell should have now, on USB power */
static unsigned target_usb(struct bat *b, uint32_t mv, unsigned supply, uint32_t now)
{
    uint32_t top = held(&b->top, mv >= BAT_TOP_MV, now);
    if (held(&b->done, supply == BAT_IDLE && mv >= BAT_DONE_MV, now) >= BAT_DONE_MS || top >= BAT_TOP_MAX_MS)
        b->full = 1;                            /* until the cable goes: the charger tops up now and then */
    if (b->full) return 100u;
    if (top) {                                  /* the voltage stands still while the last part goes in: by time */
        if (top == 1u) {
            unsigned lv = bat_level_of(mv - b->lift_mv);
            b->top_level = b->fresh ? (uint8_t)lv : b->level;
        }
        if (b->top_level < 99u) return b->top_level + (99u - b->top_level) * (top < BAT_TOP_MS ? top : BAT_TOP_MS) / BAT_TOP_MS;
        return 99u;
    }
    uint32_t lift = supply == BAT_CHARGING ? b->lift_mv : 0u;       /* no current, no lift */
    unsigned lv = bat_level_of(b->mean / 16u - lift);
    return lv > 99u ? 99u : lv;
}

unsigned bat_sample(struct bat *b, uint32_t mv, unsigned supply, uint32_t now_ms)
{
    unsigned ev = 0, usb = supply != BAT_ON_CELL;
    uint32_t before = b->mv;
    if (!mv && usb) mv = before;                 /* the converter is silent: on USB power nothing depends on it */
    b->mv = mv;
    if (usb != b->charging) {
        b->charging = (uint8_t)usb;
        ev |= BAT_EV_CHARGER;
        b->rest_mv = usb && !b->fresh && !b->settling ? (uint16_t)before : 0u;
        b->settling = 1;                        /* charging lifts the reading; without it the cell relaxes */
        b->settle_at = now_ms + BAT_SETTLE_MS;
        b->full = 0;
        b->top = b->done = 0;
        b->moved_at = now_ms;                   /* the level shown stays, and goes on from there */
    }
    if (b->off) return ev;                      /* already decided */
    int settled = 0;
    if (b->settling && (int32_t)(now_ms - b->settle_at) >= 0) {
        b->settling = 0;
        settled = 1;
        if (b->rest_mv) {
            uint32_t up = mv > b->rest_mv ? mv - b->rest_mv : 0u;
            b->lift_mv = up < BAT_LIFT_MIN_MV || up > BAT_LIFT_MAX_MV ? BAT_LIFT_MV : (uint16_t)up;
        }
    }
    if (b->fresh || settled) {
        b->mean = mv * 16u;
        b->mean_at = now_ms;
    }
    while (now_ms - b->mean_at >= 1000u && !b->settling) {          /* over about a minute: songs and the screen pull at it */
        if (now_ms - b->mean_at > 300000u) b->mean_at = now_ms - 300000u;
        b->mean_at += 1000u;
        b->mean = (uint32_t)((int32_t)b->mean + ((int32_t)(mv * 16u) - (int32_t)b->mean) / 60);
    }
    unsigned was = b->level;
    if (b->fresh || !b->settling) {
        unsigned to = usb ? target_usb(b, mv, supply, now_ms) : bat_level_of(b->mean / 16u + BAT_LOAD_MV);
        if (b->fresh || b->full)
            b->level = (uint8_t)to;
        else if (usb ? to > was : to < was) {   /* up on USB power only, down on the cell only, a point at a time */
            uint32_t step = usb ? BAT_UP_MS : was - to > 15u ? BAT_DOWN_FAST_MS : BAT_DOWN_MS;
            if (now_ms - b->moved_at >= step) {
                b->level = (uint8_t)(usb ? was + 1u : was - 1u);
                b->moved_at = now_ms;
            }
        } else
            b->moved_at = now_ms;
    }
    if (usb) {                                  /* nothing to decide on USB power */
        b->below_warn = b->below_off = b->below_floor = b->below_last = 0;
        b->warned = 0;
    } else if (!b->settling) {
        uint32_t last = held(&b->below_last, b->mean / 16u < BAT_LAST_MV + (b->below_last ? 50u : 0u), now_ms);
        if (last >= BAT_LAST_MS || held(&b->below_floor, mv < BAT_FLOOR_MV, now_ms) >= BAT_FLOOR_MS ||
            held(&b->below_off, mv < BAT_OFF_MV, now_ms) >= BAT_OFF_MS) {
            b->off = 1;
            ev |= BAT_EV_OFF;
        }
        if (b->warned && mv >= BAT_WARN_MV + 50u)
            b->warned = 0;
        if (!b->off && !b->warned && held(&b->below_warn, mv < BAT_WARN_MV, now_ms) >= BAT_WARN_MS) {
            b->warned = 1;
            ev |= BAT_EV_WARN;
        }
        if (b->warned && b->level > 5u) b->level = 5u;              /* whatever was shown: it is low */
    }
    if (b->fresh || b->level != was) ev |= BAT_EV_LEVEL;
    b->fresh = 0;
    return ev;
}
