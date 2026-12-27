// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) the MUNIX contributors
/* services/power/plug.c on the host (tools/tests/test_plug_host.py) */
#include <stdio.h>
#include "munix/plug.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void run(uint32_t t0)
{
    struct plug p = { 0 };
    /* power there from the start is no arrival */
    CHECK(plug_tick(&p, 1, 1, 0, 1, t0) == PLUG_NONE && plug_resume_in_s(&p, t0) == 0);
    CHECK(plug_tick(&p, 0, 1, 0, 1, t0 + 100) == PLUG_NONE);
    /* playing: one pause, 5 4 3 2 1, one resume */
    uint32_t t = t0 + 1000;
    CHECK(plug_tick(&p, 1, 1, 0, 1, t) == PLUG_PAUSE && plug_resume_in_s(&p, t) == 5);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_NONE);           /* the pause is not there yet */
    unsigned last = 5, seen = 1, resumes = 0;
    for (uint32_t d = 100; d <= 7000; d += 50) {
        int r = plug_tick(&p, 1, 0, resumes ? 0 : 1, 1, t + d);
        if (r == PLUG_RESUME) { resumes++; CHECK(d == 5000); }
        else CHECK(r == PLUG_NONE);
        unsigned s = plug_resume_in_s(&p, t + d);
        if (s != last) { CHECK(s == last - 1u); last = s; seen++; }
    }
    CHECK(resumes == 1 && seen == 6 && last == 0);
    /* unplugged and in again, paused by the user: nothing starts by itself */
    CHECK(plug_tick(&p, 0, 0, 1, 1, t + 8000) == PLUG_NONE);
    for (uint32_t d = 8100; d < 16000; d += 50) CHECK(plug_tick(&p, 1, 0, 1, 1, t + d) == PLUG_NONE);
    /* Play pressed during the hold ends it */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
    (void)plug_tick(&p, 1, 1, 1, 1, t + 100);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 1500) == PLUG_NONE && plug_resume_in_s(&p, t + 1500) == 0);
    for (uint32_t d = 1550; d < 9000; d += 50) CHECK(plug_tick(&p, 1, 1, 0, 1, t + d) == PLUG_NONE);
    /* the card out during the hold: no resume, also with the card back */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
    (void)plug_tick(&p, 1, 1, 1, 1, t + 100);
    CHECK(plug_tick(&p, 1, 1, 1, 0, t + 1000) == PLUG_NONE);
    for (uint32_t d = 1050; d < 9000; d += 50) CHECK(plug_tick(&p, 1, 1, 1, 1, t + d) == PLUG_NONE);
    /* the cable out during the hold: it runs on; in again: it starts over */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
    CHECK(plug_tick(&p, 0, 1, 1, 1, t + 2050) == PLUG_NONE && plug_resume_in_s(&p, t + 2050) == 3);
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + 3050) == PLUG_NONE && plug_resume_in_s(&p, t + 3050) == 5);
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + 8000) == PLUG_NONE);
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + 8050) == PLUG_RESUME);
    /* Play just after the music went on by itself: dropped with its release, once; later it pauses as always */
    CHECK(plug_late_play(&p, 1, t + 8030) == 1 && plug_late_play(&p, 0, t + 8150) == 1);
    CHECK(plug_late_play(&p, 1, t + 8550) == 1 && plug_late_play(&p, 0, t + 9000) == 1);
    CHECK(plug_late_play(&p, 1, t + 8551) == 0 && plug_late_play(&p, 0, t + 8700) == 0);
    (void)plug_tick(&p, 1, 1, 0, 1, t + 8600);
    CHECK(plug_late_play(&p, 1, t + 8600) == 0);
    /* a player that never pauses: given up, never toggled again */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
    for (uint32_t d = 100; d < 9000; d += 50) CHECK(plug_tick(&p, 1, 1, 0, 1, t + d) == PLUG_NONE);

    /* the wheel press nobody made: T24's two pulses, one just before the power is seen, and real presses */
    static const struct { int press, drop; } g[] = { { 4, 1 }, { 178, 1 }, { -40, 1 }, { 1000, 1 }, { 1100, 0 },
                                                     { -1100, 0 }, { 5000, 0 } };
    for (unsigned i = 0; i < sizeof g / sizeof g[0]; i++) {
        t += 20000;
        uint32_t rise = t + 2000, pr = rise + (uint32_t)g[i].press, rel = pr + 197;
        int dropped = -1;
        for (uint32_t n = t; n <= t + 9000; n++) {
            (void)plug_tick(&p, n >= rise, 0, 1, 1, n);
            if (n == pr) CHECK(plug_ghost(&p, 1, n) == 0);
            if (n == rel) dropped = plug_ghost(&p, 0, n);
        }
        CHECK(dropped == g[i].drop);
    }
    struct plug q = { 0 };                       /* no power ever: every press counts */
    CHECK(plug_late_play(&q, 1, t0) == 0 && plug_late_play(&q, 0, t0 + 100) == 0);
    (void)plug_tick(&q, 0, 0, 0, 1, t0);
    (void)plug_ghost(&q, 1, t0 + 10);
    CHECK(plug_ghost(&q, 0, t0 + 200) == 0);
}

int main(void)
{
    run(0);
    run(0xFFFFFFFFu - 30000u);                   /* over the clock's wrap */
    if (fails) return 1;
    printf("ok %d checks\n", checks);
    return 0;
}
