/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The display's light (munix/light.h) */
#include <stdio.h>
#include "munix/light.h"

static int checks, bad, shows;
static unsigned shown = 999;
static void show(unsigned p) { shown = p; shows++; }
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("line %d: %s\n", __LINE__, #c); } } while (0)

int main(void)
{
    struct light l;
    light_init(&l, show, 40, 70);
    CHECK(shows == 0 && light_now(&l) == 0);
    light_choose(&l, 45);                        /* before the first picture: nothing lights up */
    light_step(&l, 0);
    CHECK(shows == 0);
    light_on(&l, 1);
    CHECK(shown == 45 && shows == 1);
    light_step(&l, 1);
    CHECK(shows == 1);                           /* no news, no call */
    /* a trial: over by its time */
    light_try(&l, 5, 15000, 0xFFFFF000u);        /* the clock turns over meanwhile */
    light_step(&l, 0xFFFFF001u);
    CHECK(shown == 5);
    light_step(&l, 0xFFFFF000u + 14999u);
    CHECK(shown == 5 && light_now(&l) == 5);
    light_step(&l, 0xFFFFF000u + 15000u);
    CHECK(shown == 45 && light_now(&l) == 45);
    /* over by hand; a new one instead of the first, with its own time */
    light_try(&l, 5, 15000, 100);
    light_step(&l, 101);
    light_try(&l, 5, 0, 102);
    light_step(&l, 102);
    CHECK(shown == 45);
    light_try(&l, 5, 1000, 200);
    light_try(&l, 3, 1000, 900);
    light_step(&l, 1300);
    CHECK(shown == 3);
    light_step(&l, 1900);
    CHECK(shown == 45);
    /* over by the screen going off */
    light_try(&l, 0, 15000, 2000);
    light_step(&l, 2001);
    CHECK(shown == 0);
    light_on(&l, 0);
    light_on(&l, 1);
    CHECK(shown == 45);
    /* the setting read again (another key was saved) leaves a trial alone */
    light_try(&l, 7, 1000, 3000);
    light_saved(&l, 45);
    light_step(&l, 3001);
    CHECK(shown == 7);
    light_choose(&l, 7);                         /* kept */
    light_step(&l, 9000);
    CHECK(shown == 7 && light_now(&l) == 7);
    /* 0 chosen is dark; the screen off and on again leaves it so */
    light_choose(&l, 0);
    light_step(&l, 9001);
    CHECK(shown == 0);
    light_on(&l, 0);
    light_on(&l, 1);
    CHECK(shown == 0);
    /* 0 from an earlier run: `start`, also when the setting is read again or sent along with another */
    light_init(&l, show, 0, 70);
    light_on(&l, 1);
    CHECK(shown == 70);
    light_saved(&l, 0);
    light_step(&l, 1);
    CHECK(shown == 70);
    light_choose(&l, 0);
    light_step(&l, 2);
    CHECK(shown == 70);
    light_try(&l, 10, 15000, 3);                 /* asked in readable light, then chosen again: dark */
    light_step(&l, 4);
    CHECK(shown == 10);
    light_choose(&l, 0);
    light_step(&l, 5);
    CHECK(shown == 0 && light_now(&l) == 0);
    /* out of range */
    light_choose(&l, 250);
    light_step(&l, 6);
    CHECK(shown == 100);
    printf("%s %d checks\n", bad ? "FAIL" : "PASS", checks);
    return bad != 0;
}
