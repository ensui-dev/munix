/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/power/battery.c on the host (tools/tests/test_battery_host.py): the level table; a whole discharge and a whole
 * charge of a model cell; the warning ~10 s after 3620 mV, power-off 20 s after 3450 mV, not earlier; load dips that must
 * not power off; the floor; cables that come and go; the charger's pin; the boot check.
 */
#include <stdint.h>
#include <stdio.h>
#include "munix/battery.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* samples every 100 ms from t0 for ms at mv; returns the OR of events and the time of the first of `want` */
static unsigned run(struct bat *b, uint32_t *t, uint32_t ms, uint32_t mv, unsigned vbus, unsigned want, uint32_t *at)
{
    unsigned all = 0;
    for (uint32_t end = *t + ms; *t < end; *t += 100u) {
        unsigned e = bat_sample(b, mv, vbus, *t);
        if ((e & want) && at && !*at) *at = *t;
        all |= e;
    }
    return all;
}

/* a model cell: its voltage at rest for a charge in 1/100 %, from the same two cells as the table */
static uint32_t rest(uint32_t c)
{
    uint32_t mv = 3200;
    while (mv < 4336 && bat_level_of(mv < 4300 ? mv : 4300) * 100u < c) mv++;
    return mv;
}

int main(void)
{
    /* the table: monotone, ends, and what the measured cells say (+-2) */
    CHECK(bat_level_of(4400) == 100 && bat_level_of(4300) == 100 && bat_level_of(3199) == 0 && bat_level_of(0) == 0);
    for (uint32_t mv = 3000; mv < 4400; mv++) CHECK(bat_level_of(mv) <= bat_level_of(mv + 1));
    static const uint16_t cell[][2] = { { 4207, 90 }, { 4097, 80 }, { 3998, 70 }, { 3918, 60 }, { 3835, 50 }, { 3794, 40 },
                                        { 3768, 30 }, { 3734, 20 }, { 3677, 10 }, { 3642, 5 }, { 3540, 3 } };
    for (unsigned i = 0; i < sizeof cell / sizeof cell[0]; i++) {
        int d = (int)bat_level_of(cell[i][0]) - cell[i][1];
        CHECK(d >= -2 && d <= 2);
    }

    struct bat b;
    uint32_t t = 1000, at = 0;
    bat_init(&b);
    /* the first sample shows a level; steady: nothing more; songs that pull at the voltage: nothing either */
    CHECK(bat_sample(&b, 3750, 0, t) == BAT_EV_LEVEL && b.level == bat_level_of(3768));
    t += 100;
    CHECK(run(&b, &t, 600000, 3750, 0, 0, 0) == 0);
    unsigned was = b.level;
    for (int i = 0; i < 300; i++) (void)run(&b, &t, 1000, i & 1 ? 3735 : 3765, 0, 0, 0);
    CHECK(was - b.level <= 1u);

    /* below warn: the warning after 10 s, once; never more than 5 % then */
    at = 0;
    uint32_t t_warn = t;
    unsigned e = run(&b, &t, 15000, 3610, 0, BAT_EV_WARN, &at);
    CHECK((e & BAT_EV_WARN) && at - t_warn >= 10000u && at - t_warn < 10200u && b.level == 5);
    CHECK(!(run(&b, &t, 30000, 3610, 0, 0, 0) & BAT_EV_WARN));
    /* below off with dips: 15 s below, 1 s above, 15 s below: no power-off (it must hold 20 s) */
    CHECK(!(run(&b, &t, 15000, 3440, 0, 0, 0) & BAT_EV_OFF));
    CHECK(!(run(&b, &t, 1000, 3460, 0, 0, 0) & BAT_EV_OFF));
    CHECK(!(run(&b, &t, 15000, 3440, 0, 0, 0) & BAT_EV_OFF));
    at = 0;                                      /* held 20 s: off, once, then nothing more */
    uint32_t t_off = t - 15000u;
    e = run(&b, &t, 10000, 3440, 0, BAT_EV_OFF, &at);
    CHECK((e & BAT_EV_OFF) && at - t_off >= 20000u && at - t_off < 20200u && b.off);
    CHECK(run(&b, &t, 5000, 3000, 0, 0, 0) == 0);

    /* the floor: plainly empty, off after 2 s */
    bat_init(&b);
    t = 5000; at = 0;
    (void)bat_sample(&b, 3700, 0, t);
    t += 100;
    uint32_t t_fl = t;
    e = run(&b, &t, 5000, 3300, 0, BAT_EV_OFF, &at);
    CHECK((e & BAT_EV_OFF) && at - t_fl >= 2000u && at - t_fl < 2200u);

    /* a reading that stops at 3460 mV, as it may if the converter's reference sinks with the cell: off after 8 min all the
       same. Songs and pauses that move it by 30 mV don't start the time again */
    bat_init(&b);
    t = 0; at = 0;
    (void)run(&b, &t, 60000, 3600, 0, 0, 0);
    uint32_t t_last = t;
    for (int i = 0; i < 20 && !at; i++) (void)run(&b, &t, 30000, i & 1 ? 3460 : 3490, 0, BAT_EV_OFF, &at);
    CHECK(at && at - t_last >= 480000u && at - t_last < 560000u && b.off);
    /* nor does a long pause that lifts the mean just over the limit */
    bat_init(&b);
    t = 0; at = 0;
    for (int i = 0; i < 5 && !at; i++) (void)run(&b, &t, 120000, i & 1 ? 3580 : 3540, 0, BAT_EV_OFF, &at);
    CHECK(at >= 480000u && at < 560000u);
    /* above that, for hours: no power-off; and USB power starts the time afresh */
    bat_init(&b);
    t = 0;
    CHECK(!(run(&b, &t, 7200000, 3565, 0, 0, 0) & BAT_EV_OFF));
    bat_init(&b);
    t = 0;
    CHECK(!(run(&b, &t, 400000, 3500, 0, 0, 0) & BAT_EV_OFF));
    (void)run(&b, &t, 10000, 3640, BAT_CHARGING, 0, 0);
    CHECK(!(run(&b, &t, 400000, 3500, 0, 0, 0) & BAT_EV_OFF));
    CHECK(run(&b, &t, 90000, 3500, 0, BAT_EV_OFF, 0) & BAT_EV_OFF);

    /* the warning comes again only after the voltage rose 50 mV above it */
    bat_init(&b);
    t = 0;
    CHECK(run(&b, &t, 12000, 3600, 0, BAT_EV_WARN, 0) & BAT_EV_WARN);
    CHECK(!(run(&b, &t, 1000, 3650, 0, 0, 0) & BAT_EV_WARN) && !(run(&b, &t, 12000, 3600, 0, 0, 0) & BAT_EV_WARN));
    (void)run(&b, &t, 1000, 3680, 0, 0, 0);
    CHECK(run(&b, &t, 12000, 3600, 0, 0, 0) & BAT_EV_WARN);

    /* a whole discharge in 10 h: never up, one point at a time, within 2 points of the truth (above 5 %) */
    bat_init(&b);
    t = 0;
    (void)bat_sample(&b, rest(10000) - BAT_LOAD_MV, 0, t);
    was = b.level;
    CHECK(was >= 98);
    for (uint32_t c = 10000; c > 600; c--) {
        uint32_t mv = rest(c) - BAT_LOAD_MV;
        for (int i = 0; i < 4; i++) {            /* 3.6 s for each 1/100 % */
            t += 900;
            (void)bat_sample(&b, mv / 5u * 5u, 0, t);                /* the converter's steps */
            CHECK(b.level == was || b.level + 1u == was);
            was = b.level;
        }
        int d = (int)b.level - (int)(c / 100u);
        if (d < -2 || d > 3) { CHECK(!"discharge"); printf("  true %u.%02u shown %u at %u mV\n", c / 100, c % 100, b.level, mv); break; }
    }

    /* a whole charge from 20 % in 3 h: 125 mV on top while the current flows, 4335 mV at most; the last part by time; 100
       only when the charger stops, and then until the cable goes */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 10000, rest(2000) - BAT_LOAD_MV, 0, 0, 0);
    was = b.level;
    for (uint32_t c = 2000; c < 10000; c++) {
        uint32_t mv = rest(c) + 107u;            /* 125 over the reading with the load */
        if (mv > 4335) mv = 4335;
        for (int i = 0; i < 3; i++) { t += 450; (void)bat_sample(&b, mv, BAT_CHARGING, t); CHECK(b.level == was || b.level == was + 1u); was = b.level; }
    }
    CHECK(b.level >= 85 && b.level <= 99);
    (void)run(&b, &t, 1800000, 4335, BAT_CHARGING, 0, 0);
    CHECK(b.level == 99);
    (void)run(&b, &t, 4000, 4320, BAT_IDLE, 0, 0); CHECK(b.level == 99);
    (void)run(&b, &t, 2000, 4310, BAT_IDLE, 0, 0); CHECK(b.level == 100);
    CHECK(run(&b, &t, 60000, 4230, BAT_CHARGING, 0, 0) == 0 && b.level == 100);   /* it tops up */
    (void)run(&b, &t, 60000, 4290, 0, 0, 0);
    CHECK(b.level >= 99);
    /* a pin that never says so: full after an hour and a half at the top */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 1000, 4330, BAT_CHARGING, 0, 0);
    CHECK(b.level >= 85 && b.level < 99);
    (void)run(&b, &t, BAT_TOP_MAX_MS - 10000u, 4330, BAT_CHARGING, 0, 0); CHECK(b.level == 99);
    (void)run(&b, &t, 20000, 4330, BAT_CHARGING, 0, 0); CHECK(b.level == 100);
    /* started with the cable in and a full cell */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 6000, 4300, BAT_IDLE, 0, 0);
    CHECK(b.level == 100);
    /* the charger stopped by heat or cold in the middle: not full, and no lift taken off */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 3600000, 3918, BAT_IDLE, 0, 0);
    CHECK(b.level == 60);

    /* what was measured: 33 % on the cell, the cable in: 3880 mV. It stays, then rises; it used to show 39 at once */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 10000, 3757, 0, 0, 0);
    was = b.level;
    CHECK(run(&b, &t, 15000, 3880, BAT_CHARGING, 0, 0) == BAT_EV_CHARGER && b.level == was && b.lift_mv == 123);
    /* the cable out again: it stays, while the reading comes down over minutes, and never rises on the cell */
    CHECK(run(&b, &t, 3000, 3790, 0, 0, 0) == BAT_EV_CHARGER && b.level == was);
    for (uint32_t mv = 3790; mv > 3757; mv--) { (void)run(&b, &t, 20000, mv, 0, 0, 0); CHECK(b.level <= was); }
    CHECK(was - b.level <= 2u);
    /* a cable that drops out for a second keeps the lift it knew */
    (void)run(&b, &t, 5000, 3880, BAT_CHARGING, 0, 0);
    uint32_t lift = b.lift_mv;
    (void)run(&b, &t, 1000, 3850, 0, 0, 0);
    (void)run(&b, &t, 9000, 3880, BAT_CHARGING, 0, 0);
    CHECK(b.lift_mv == lift);

    /* how fast it may move: 30 s a point down, 10 s when far off, 20 s up */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 5000, 3900, 0, 0, 0);
    was = b.level;
    (void)run(&b, &t, 240000, 3850, 0, 0, 0);    /* 7 less */
    CHECK(was == 60 && b.level < was && b.level + 8u >= was);
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 5000, 3900, 0, 0, 0);
    (void)run(&b, &t, 90000, 3700, 0, 0, 0);     /* 40 less */
    CHECK(b.level >= 60 - 9 && b.level < 60);
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 5000, 3700, 0, 0, 0);
    was = b.level;
    (void)run(&b, &t, 100000, 4000, BAT_CHARGING, 0, 0);
    CHECK(b.level > was && b.level <= was + 5u);

    /* USB power: low readings decide nothing; unplugged: not for 3 s either */
    bat_init(&b);
    t = 0;
    CHECK(!(run(&b, &t, 60000, 3300, BAT_CHARGING, 0, 0) & (BAT_EV_OFF | BAT_EV_WARN)));
    CHECK(run(&b, &t, 2900, 3300, 0, 0, 0) == BAT_EV_CHARGER && !b.off);

    /* the converter stops answering (0): nothing changes on USB power; on the cell it counts as empty, once it has settled */
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 5000, 3900, BAT_CHARGING, 0, 0);
    was = b.level;
    CHECK(!(run(&b, &t, 600000, 0, BAT_CHARGING, 0, 0) & (BAT_EV_OFF | BAT_EV_WARN)) && b.mv == 3900 && b.level == was);
    CHECK((run(&b, &t, BAT_SETTLE_MS + 3000, 0, 0, 0, 0) & BAT_EV_OFF) && b.mv == 0);
    bat_init(&b);
    t = 0;
    (void)run(&b, &t, 60000, 3900, 0, 0, 0);
    CHECK((run(&b, &t, 3000, 0, 0, 0, 0) & BAT_EV_OFF) && b.off);

    /* boot */
    CHECK(!bat_boot_ok(3299, 0) && bat_boot_ok(3300, 0) && bat_boot_ok(3000, 1));

    printf("%s %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails != 0;
}
