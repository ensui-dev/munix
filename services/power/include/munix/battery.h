/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Battery monitor (services/power/battery.c): from the battery voltage the input service measures (SARADC ch0,
 * mV = raw x 5000 / 1024, specs peripherals.md 1.3) and whether USB power is present, it gives the charge level, a
 * low-battery warning and the moment to power off, so the player stops cleanly before the cell's own protection cuts
 * the power in the middle of whatever it was doing. Portable logic, no hardware access, host-tested
 * (tests/host/test_battery.c); the image does the warning and the power-off sequence.
 *
 * Rules (the limits are constants, BAT_* below, so nothing can move them at run time; design review P4: the stock
 * figures as the starting point, the cut-off to be set from a rundown measured on the device):
 *  - power off when the voltage stays below off_mv for off_ms (stock: below 3450 mV for 21 samples), or below
 *    floor_mv for floor_ms (a cell that is plainly empty);
 *  - power off too when the mean has been below last_mv for last_ms, whatever the reading says by then. The converter may
 *    take its reference from the 3.3 V supply, which sinks with the cell once that is nearly empty; the reading would then
 *    stop at about 3450 mV, and the rule above would never see it pass [not known: to be measured on the device];
 *  - warn once when it stays below warn_mv for warn_ms; again only after it has risen 50 mV above warn_mv;
 *  - with USB power present nothing is decided (the charge current inflates the reading, and the supply does not
 *    depend on the cell); for settle_ms after USB goes away nothing is either;
 *  - the level comes from a table of the cell's voltage at rest, from the mean of about a minute. On the cell it only falls,
 *    on USB power it only rises, one point at a time: after a cable change the cell needs up to an hour to come to rest,
 *    and between 45 and 20 % one step of the converter is 1.6 points;
 *  - while it charges, what charging adds to the reading is taken off: measured when USB came, lift_mv when it wasn't.
 *    From top_mv on the voltage says nothing: the last part goes by time, to 99 %;
 *  - 100 % only when the charger has stopped with the cell at done_mv or above (or after top_max_ms at the top), then until
 *    the cable goes. A charger that stopped below that is too hot, too cold or at fault, not done;
 *  - at boot without USB power: refuse below boot_mv (stock 3299 mV);
 */
#ifndef MUNIX_BATTERY_H
#define MUNIX_BATTERY_H

#include <stdint.h>

#define BAT_WARN_MV   3620u                       /* about 5 %, half an hour */
#define BAT_OFF_MV    3450u
#define BAT_FLOOR_MV  3350u
#define BAT_LAST_MV   3560u                       /* under 4 %: from here on by time as well */
#define BAT_BOOT_MV   3300u
#define BAT_WARN_MS   10000u
#define BAT_OFF_MS    20000u
#define BAT_FLOOR_MS  2000u
#define BAT_LAST_MS   480000u                     /* 15 mAh while playing; off_mv would come after about 10 min */
#define BAT_SETTLE_MS 3000u
#define BAT_LOAD_MV   18u                         /* what playing takes off the reading: 115 mA through 0.15 ohm */
#define BAT_LIFT_MV   140u
#define BAT_LIFT_MIN_MV 60u
#define BAT_LIFT_MAX_MV 200u
#define BAT_TOP_MV    4310u
#define BAT_TOP_MS    2400000u
#define BAT_TOP_MAX_MS 5400000u
#define BAT_DONE_MV   4200u
#define BAT_DONE_MS   5000u
#define BAT_UP_MS     20000u
#define BAT_DOWN_MS   30000u
#define BAT_DOWN_FAST_MS 10000u                   /* more than 15 points off */
#define BAT_WRITE_MV  3400u                       /* no write to the flash below this: a load peak could end it halfway */

/* where the power comes from */
enum { BAT_ON_CELL = 0u, BAT_CHARGING = 1u, BAT_IDLE = 2u };        /* BAT_IDLE: USB power, but the charger isn't charging */

enum { BAT_EV_LEVEL = 1u, BAT_EV_WARN = 2u, BAT_EV_OFF = 4u, BAT_EV_CHARGER = 8u };

struct bat {
    uint32_t mv;                    /* the last sample */
    uint8_t level;                  /* shown level, % */
    uint8_t charging;               /* USB power present */
    uint8_t warned, off;            /* the warning was given / power-off was asked for */
    uint8_t settling;               /* USB just came or went: readings ignored until settle_at */
    uint8_t fresh;                  /* no level shown yet */
    uint8_t full, top_level;        /* the charger is done / the level when the voltage reached the top */
    uint16_t rest_mv, lift_mv;      /* the reading before USB came (0 = unknown); how far charging lifts it */
    uint32_t mean, mean_at;         /* mV x 16 */
    uint32_t moved_at, top, done;   /* the level's last step; since when at the top / not charging (ms + 1) */
    uint32_t settle_at;
    uint32_t below_warn, below_off, below_floor, below_last;   /* since when (ms + 1; 0 = not below) */
};

void bat_init(struct bat *b);
/* one sample (mV, BAT_ON_CELL / BAT_CHARGING / BAT_IDLE, a millisecond clock), at least one a second; returns BAT_EV_* bits of what changed */
unsigned bat_sample(struct bat *b, uint32_t mv, unsigned supply, uint32_t now_ms);
/* 0..100 % from a voltage (the table) */
unsigned bat_level_of(uint32_t mv);
/* at boot: 1 = enough to start (or USB power present) */
int bat_boot_ok(uint32_t mv, int vbus);

#endif /* MUNIX_BATTERY_H */
