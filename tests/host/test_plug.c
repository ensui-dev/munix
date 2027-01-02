// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) the MUNIX contributors
/* services/power/plug.c on the host (tools/tests/test_plug_host.py) */
#include <stdio.h>
#include "munix/plug.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

#define HOLD PLUG_HOLD_MS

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
        if (r == PLUG_RESUME) { resumes++; CHECK(d == HOLD); }
        else CHECK(r == PLUG_NONE);
        unsigned s = plug_resume_in_s(&p, t + d);
        if (s != last) { CHECK(s == last - 1u); last = s; seen++; }
    }
    CHECK(resumes == 1 && seen == 6 && last == 0);
    /* unplugged and in again, paused by the user: nothing starts by itself */
    CHECK(plug_tick(&p, 0, 0, 1, 1, t + 8000) == PLUG_NONE);
    for (uint32_t d = 8100; d < 16000; d += 50) CHECK(plug_tick(&p, 1, 0, 1, 1, t + d) == PLUG_NONE);
    /* Play pressed during the hold: paused again, on again at the same moment, once */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
    (void)plug_tick(&p, 1, 1, 1, 1, t + 100);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 1500) == PLUG_PAUSE && plug_resume_in_s(&p, t + 1500) == 4);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 1550) == PLUG_NONE);         /* asked, not done yet */
    resumes = 0;
    for (uint32_t d = 1600; d < 9000; d += 50) {
        int r = plug_tick(&p, 1, 1, !resumes, 1, t + d);
        CHECK(r == (d == HOLD + 50 ? PLUG_RESUME : PLUG_NONE));
        resumes |= r == PLUG_RESUME;
    }
    /* "stay paused" 2 s in: nothing goes on by itself; Play at 3 s is held for the rest again */
    for (int again = 0; again < 2; again++) {
        t += 20000;
        (void)plug_tick(&p, 0, 1, 0, 1, t);
        CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
        (void)plug_tick(&p, 1, 1, 1, 1, t + 100);
        CHECK(plug_stay(&p, t + 2000) == PLUG_NONE && plug_resume_in_s(&p, t + 2000) == 0);
        for (uint32_t d = 2050; d < 3000; d += 50) CHECK(plug_tick(&p, 1, 1, 1, 1, t + d) == PLUG_NONE);
        if (again) CHECK(plug_tick(&p, 1, 1, 0, 1, t + 3000) == PLUG_PAUSE && plug_resume_in_s(&p, t + 3000) == 2);
        for (uint32_t d = 3050; d < 9000; d += 50)
            CHECK(plug_tick(&p, 1, 1, !again || d <= HOLD + 50, 1, t + d) == (again && d == HOLD + 50 ? PLUG_RESUME : PLUG_NONE));
    }
    /* "stay paused" before the pause shows: still asked for, then left alone; also when it never shows */
    for (int shows = 0; shows < 2; shows++) {
        t += 20000;
        (void)plug_tick(&p, 0, 1, 0, 1, t);
        CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE && plug_stay(&p, t + 60) == PLUG_NONE);
        CHECK(plug_tick(&p, 1, 1, 0, 1, t + 300) == PLUG_PAUSE && plug_resume_in_s(&p, t + 300) == 0);
        for (uint32_t d = 350; d < 9000; d += 50) CHECK(plug_tick(&p, 1, 1, shows, 1, t + d) != PLUG_RESUME);
    }
    /* "stay paused" just as the music goes on: pause it, once; later it is nobody's; without a countdown neither */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    (void)plug_tick(&p, 1, 1, 0, 1, t + 50);
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + HOLD + 50) == PLUG_RESUME);
    struct plug r2 = p;
    CHECK(plug_stay(&p, t + HOLD + 400) == PLUG_PAUSE && plug_stay(&p, t + HOLD + 450) == PLUG_NONE);
    CHECK(plug_stay(&r2, t + HOLD + 600) == PLUG_NONE);
    /* no card: a player that still shows itself as playing is not paused */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 0, t);
    CHECK(plug_tick(&p, 1, 1, 0, 0, t + 50) == PLUG_NONE && plug_resume_in_s(&p, t + 50) == 0);
    /* another song: the output stops in between and it isn't paused; then as Play */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 50) == PLUG_PAUSE);
    (void)plug_tick(&p, 1, 1, 1, 1, t + 100);
    for (uint32_t d = 1000; d < 1400; d += 50) CHECK(plug_tick(&p, 1, 0, 0, 1, t + d) == PLUG_NONE && plug_resume_in_s(&p, t + d));
    CHECK(plug_tick(&p, 1, 1, 0, 1, t + 1400) == PLUG_PAUSE);
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + HOLD + 49) == PLUG_NONE && plug_tick(&p, 1, 1, 1, 1, t + HOLD + 50) == PLUG_RESUME);
    /* nothing played when the power came; a song started 3 s later waits for the rest; one started after the time doesn't */
    for (int late = 0; late < 2; late++) {
        uint32_t st = late ? HOLD + 100u : 3000u;
        t += 20000;
        (void)plug_tick(&p, 0, late, late, 1, t);
        for (uint32_t d = 0; d < st; d += 50) CHECK(plug_tick(&p, 1, late, late, 1, t + d) == PLUG_NONE && !plug_resume_in_s(&p, t + d));
        CHECK(plug_tick(&p, 1, 1, 0, 1, t + st) == (late ? PLUG_NONE : PLUG_PAUSE) && plug_resume_in_s(&p, t + st) == (late ? 0 : 2));
        for (uint32_t d = st + 50; d < 9000; d += 50) CHECK(plug_tick(&p, 1, 1, !late && d <= HOLD, 1, t + d) == (!late && d == HOLD ? PLUG_RESUME : PLUG_NONE));
    }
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
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + 3000 + HOLD) == PLUG_NONE);
    CHECK(plug_tick(&p, 1, 1, 1, 1, t + 3050 + HOLD) == PLUG_RESUME);
    /* Play just after the music went on by itself: dropped with its release, once; later it pauses as always */
    CHECK(plug_late_play(&p, 1, t + 3030 + HOLD) == 1 && plug_late_play(&p, 0, t + 3150 + HOLD) == 1);
    CHECK(plug_late_play(&p, 1, t + 3550 + HOLD) == 1 && plug_late_play(&p, 0, t + 4000 + HOLD) == 1);
    CHECK(plug_late_play(&p, 1, t + 3551 + HOLD) == 0 && plug_late_play(&p, 0, t + 3700 + HOLD) == 0);
    (void)plug_tick(&p, 1, 1, 0, 1, t + 3600 + HOLD);
    CHECK(plug_late_play(&p, 1, t + 3600 + HOLD) == 0);
    /* a player that never pauses: asked now and then, and left alone afterwards */
    t += 20000;
    (void)plug_tick(&p, 0, 1, 0, 1, t);
    unsigned asked = 0;
    for (uint32_t d = 50; d < 9000; d += 50) {
        int r = plug_tick(&p, 1, 1, 0, 1, t + d);
        asked += r == PLUG_PAUSE;
        CHECK(r != PLUG_PAUSE || d < HOLD + 50);
    }
    CHECK(asked == (HOLD + PLUG_AGAIN_MS - 1u) / PLUG_AGAIN_MS);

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

/* against a player whose pause is a toggle and that takes some time over everything, with somebody pressing keys: not one
   frame plays into the silence but what the reaction takes, and whoever was playing or started something hears it after */
static uint32_t rs = 7;
static uint32_t rnd(uint32_t n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs % n; }
static void toggles(void)
{
    for (int run_ = 0; run_ < 3000; run_++) {
        struct plug p = { 0 };
        uint32_t t0 = rnd(2) ? 0xFFFFF000u : 500u, lag = 1 + rnd(60), cmd_at = 0, open_at = 0, runs = 0, next = 0;
        int paused = (int)rnd(2), out = 1, cmd = 0, opening = 0, wants = !paused, presses = (int)rnd(4);
        (void)plug_tick(&p, 0, out, paused, 1, t0);
        for (uint32_t d = 0; d < 6500; d++) {
            uint32_t t = t0 + 10 + d;
            if (cmd && t == cmd_at) { cmd = 0; if (out) paused = !paused; }
            if (opening && t == open_at) { opening = 0; out = 1; }
            if (presses && d > 200 && d < HOLD - 600u && d >= next && !rnd(1500)) {
                presses--;
                next = d + 100u;                 /* (a finger; twice within one look of the base is no press at all) */
                if (rnd(2)) { paused = 0; out = 0; opening = 1; open_at = t + 5 + rnd(150); wants = 1;
                    next = d + 300u; }           /* another song (Play while it opens, or just after, does pause it) */
                else if (!cmd) { cmd = 1; cmd_at = t + lag; wants = 1; }                                     /* Play */
            }
            if (d % 10 == 0) {
                int r = plug_tick(&p, 1, out, paused, 1, t);
                if ((r == PLUG_PAUSE && !paused) || (r == PLUG_RESUME && paused)) if (!cmd) { cmd = 1; cmd_at = t + lag; }
            }
            if (d < HOLD && out && !paused) runs++;
        }
        CHECK(paused == !wants);
        CHECK(runs <= 4u * (lag + 220u));
        if (fails) { printf("run %d lag %u runs %u\n", run_, lag, runs); return; }
    }
}

int main(void)
{
    toggles();
    run(0);
    run(0xFFFFFFFFu - 30000u);                   /* over the clock's wrap */
    if (fails) return 1;
    printf("ok %d checks\n", checks);
    return 0;
}
