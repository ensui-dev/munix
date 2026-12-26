/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Battery monitor (services/power/battery.c): from the battery voltage the input service measures (SARADC ch0,
 * mV = raw x 5000 / 1024, specs peripherals.md 1.3) and whether USB power is present, it gives the charge level, a
 * low-battery warning and the moment to power off, so the player stops cleanly before the cell's own protection cuts
 * the power in the middle of whatever it was doing. Portable logic, no hardware access, host-tested
 * (tests/host/test_battery.c); the image does the warning and the power-off sequence.
 *
 * Rules (defaults in BAT_CFG_DEFAULT; design review P4: the stock figures as the starting point, the cut-off to be
 * set from a rundown measured on the device):
 *  - power off when the voltage stays below off_mv for off_ms (stock: below 3450 mV for 21 samples), or below
 *    floor_mv for floor_ms (a cell that is plainly empty);
 *  - warn once when it stays below warn_mv for warn_ms; again only after it has risen 50 mV above warn_mv;
 *  - with USB power present nothing is decided (the charge current inflates the reading, and the supply does not
 *    depend on the cell); for settle_ms after USB goes away the readings are ignored while the cell relaxes;
 *  - on USB power the level is shown from the first sample and only rises: the reading, less what charging added to it
 *    when USB came (not known if the player started on USB: then the level may read high until USB goes away);
 *  - at boot without USB power: refuse below boot_mv (stock 3299 mV);
 *  - the level (0-100 %) from a Li-po open-circuit table [est], moved only by steps of 3 % or more (no flicker).
 */
#ifndef MUNIX_BATTERY_H
#define MUNIX_BATTERY_H

#include <stdint.h>

struct bat_cfg {
    uint16_t warn_mv, off_mv, floor_mv, boot_mv;
    uint32_t warn_ms, off_ms, floor_ms, settle_ms;
};
#define BAT_CFG_DEFAULT { 3550u, 3450u, 3350u, 3300u, 10000u, 20000u, 2000u, 3000u }

enum { BAT_EV_LEVEL = 1u, BAT_EV_WARN = 2u, BAT_EV_OFF = 4u, BAT_EV_CHARGER = 8u };

struct bat {
    struct bat_cfg c;
    uint32_t mv;                    /* the last sample */
    uint8_t level;                  /* shown level, % */
    uint8_t charging;               /* USB power present */
    uint8_t warned, off;            /* the warning was given / power-off was asked for */
    uint8_t settling;               /* USB just came or went: readings ignored until settle_at */
    uint8_t fresh;                  /* no level shown yet */
    uint16_t rest_mv, lift_mv;      /* the reading before USB came (0 = unknown); how far charging lifts it */
    uint32_t settle_at;
    uint32_t below_warn, below_off, below_floor;   /* since when (ms + 1; 0 = not below) */
};

void bat_init(struct bat *b, const struct bat_cfg *c);
/* one sample (mV, USB power present, a millisecond clock); returns BAT_EV_* bits of what changed */
unsigned bat_sample(struct bat *b, uint32_t mv, int vbus, uint32_t now_ms);
/* 0..100 % from a voltage (the table) */
unsigned bat_level_of(uint32_t mv);
/* at boot: 1 = enough to start (or USB power present) */
int bat_boot_ok(const struct bat_cfg *c, uint32_t mv, int vbus);

#endif /* MUNIX_BATTERY_H */
