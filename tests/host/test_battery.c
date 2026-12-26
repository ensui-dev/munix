/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * services/power/battery.c on the host (tools/tests/test_battery_host.py): the level table, a slow discharge (the
 * warning ~10 s after 3550 mV, power-off 20 s after 3450 mV, not earlier), load dips that must not power off, the
 * floor, USB power (no decision, then readings ignored while the cell relaxes), level hysteresis, the boot check.
 */
#include <stdint.h>
#include <stdio.h>
#include "munix/battery.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* samples every 100 ms from t0 for ms at mv; returns the OR of events and the time of the first of `want` */
static unsigned run(struct bat *b, uint32_t *t, uint32_t ms, uint32_t mv, int vbus, unsigned want, uint32_t *at)
{
    unsigned all = 0;
    for (uint32_t end = *t + ms; *t < end; *t += 100u) {
        unsigned e = bat_sample(b, mv, vbus, *t);
        if ((e & want) && at && !*at) *at = *t;
        all |= e;
    }
    return all;
}

int main(void)
{
    /* the table: monotone, ends */
    CHECK(bat_level_of(4300) == 100 && bat_level_of(4180) == 100 && bat_level_of(3299) == 0 && bat_level_of(0) == 0);
    for (uint32_t mv = 3000; mv < 4300; mv++) CHECK(bat_level_of(mv) <= bat_level_of(mv + 1));
    CHECK(bat_level_of(3700) == 30 && bat_level_of(3725) == 36);

    struct bat b;
    uint32_t t = 1000, at = 0;
    bat_init(&b, 0);
    /* first sample: a level event; steady at 3.7 V: nothing more */
    CHECK(bat_sample(&b, 3700, 0, t) == BAT_EV_LEVEL && b.level == 30);
    t += 100;
    CHECK(run(&b, &t, 60000, 3700, 0, 0, 0) == 0);
    /* small wobble (2 %): no level event; a 3 % step: one */
    CHECK(run(&b, &t, 1000, 3690, 0, 0, 0) == 0);
    CHECK(run(&b, &t, 1000, 3680, 0, 0, 0) == BAT_EV_LEVEL && b.level == 26);
    /* below warn: the warning after 10 s, once */
    at = 0;
    uint32_t t_warn = t;
    unsigned e = run(&b, &t, 15000, 3540, 0, BAT_EV_WARN, &at);
    CHECK((e & BAT_EV_WARN) && at - t_warn >= 10000u && at - t_warn < 10200u);
    CHECK(!(run(&b, &t, 30000, 3540, 0, 0, 0) & BAT_EV_WARN));
    /* below off with dips: 15 s below, 1 s above, 15 s below: no power-off (it must hold 20 s) */
    CHECK(!(run(&b, &t, 15000, 3440, 0, 0, 0) & BAT_EV_OFF));
    CHECK(!(run(&b, &t, 1000, 3460, 0, 0, 0) & BAT_EV_OFF));
    CHECK(!(run(&b, &t, 15000, 3440, 0, 0, 0) & BAT_EV_OFF));
    /* held 20 s: off, once, then nothing more */
    at = 0;
    uint32_t t_off = t - 15000u;
    e = run(&b, &t, 10000, 3440, 0, BAT_EV_OFF, &at);
    CHECK((e & BAT_EV_OFF) && at - t_off >= 20000u && at - t_off < 20200u && b.off);
    CHECK(run(&b, &t, 5000, 3000, 0, 0, 0) == 0);

    /* the floor: plainly empty, off after 2 s */
    bat_init(&b, 0);
    t = 5000; at = 0;
    (void)bat_sample(&b, 3600, 0, t);
    t += 100;
    uint32_t t_fl = t;
    e = run(&b, &t, 5000, 3300, 0, BAT_EV_OFF, &at);
    CHECK((e & BAT_EV_OFF) && at - t_fl >= 2000u && at - t_fl < 2200u);

    /* USB power: low readings decide nothing; unplugged: ignored for 3 s, then the relaxed level at once */
    bat_init(&b, 0);
    t = 0;
    CHECK(bat_sample(&b, 3300, 1, t) & BAT_EV_CHARGER);
    t += 100;
    CHECK(!(run(&b, &t, 60000, 3300, 1, 0, 0) & (BAT_EV_OFF | BAT_EV_WARN)));
    CHECK(bat_sample(&b, 3900, 0, t) == BAT_EV_CHARGER);    /* unplugged: no level yet */
    t += 100;
    CHECK(run(&b, &t, 2800, 3300, 0, 0, 0) == 0);           /* a dip while it settles: ignored */
    at = 0;
    e = run(&b, &t, 500, 3800, 0, BAT_EV_LEVEL, &at);
    CHECK((e & BAT_EV_LEVEL) && b.level == 53);
    CHECK(!b.off);

    /* started on USB power (M-033): a level from the first sample, not 0; unplugged: the relaxed one after 3 s */
    bat_init(&b, 0);
    t = 0;
    CHECK(bat_sample(&b, 4000, 1, t) == (BAT_EV_CHARGER | BAT_EV_LEVEL) && b.level == 81);
    t += 100;
    CHECK(run(&b, &t, 10000, 3990, 1, 0, 0) == 0 && b.level == 81);    /* never down while charging */
    CHECK(bat_sample(&b, 3900, 0, t) == BAT_EV_CHARGER && b.level == 81);
    t += 100;
    CHECK((run(&b, &t, 3500, 3900, 0, 0, 0) & BAT_EV_LEVEL) && b.level == 69);

    /* plugged in at 53 %: charging lifts the reading by 120 mV, the level stays, then rises with the cell to 100 % */
    bat_init(&b, 0);
    t = 0;
    (void)run(&b, &t, 1000, 3800, 0, 0, 0);
    CHECK(run(&b, &t, 20000, 3920, 1, 0, 0) == BAT_EV_CHARGER && b.level == 53);
    unsigned last = b.level;
    for (uint32_t mv = 3920; mv <= 4300; mv++) {
        (void)run(&b, &t, 1000, mv, 1, 0, 0);
        CHECK(b.level >= last && b.level <= bat_level_of(mv - 120u) && b.level + 3u > bat_level_of(mv - 120u));
        last = b.level;
    }
    CHECK(b.level == 100);
    /* a cable that drops out for a second keeps the lift it knew */
    bat_init(&b, 0);
    t = 0;
    (void)run(&b, &t, 1000, 3800, 0, 0, 0);
    (void)run(&b, &t, 5000, 3920, 1, 0, 0);
    (void)run(&b, &t, 1000, 3850, 0, 0, 0);
    (void)run(&b, &t, 9000, 3920, 1, 0, 0);
    CHECK(b.level == 53);

    /* the warning comes again only after the voltage rose 50 mV above warn_mv */
    bat_init(&b, 0);
    t = 0;
    CHECK(run(&b, &t, 12000, 3540, 0, BAT_EV_WARN, 0) & BAT_EV_WARN);
    CHECK(!(run(&b, &t, 1000, 3580, 0, 0, 0) & BAT_EV_WARN)); /* +30 mV: still warned */
    CHECK(!(run(&b, &t, 12000, 3540, 0, 0, 0) & BAT_EV_WARN));
    (void)run(&b, &t, 1000, 3610, 0, 0, 0);                  /* +60 mV: re-armed */
    CHECK(run(&b, &t, 12000, 3540, 0, 0, 0) & BAT_EV_WARN);

    /* boot */
    CHECK(!bat_boot_ok(0, 3299, 0) && bat_boot_ok(0, 3300, 0) && bat_boot_ok(0, 3000, 1));

    printf("%s %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails != 0;
}
