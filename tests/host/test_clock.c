/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Speed by need (munix/clock.h): the rules one by one, then random needs against a plain model. */
#include <stdio.h>
#include <stdlib.h>
#include "munix/clock.h"
#include "munix/port.h"

static int crit, checks, bad;
uint32_t port_crit_enter(void) { return (uint32_t)crit++; }
void port_crit_exit(uint32_t old) { crit = (int)old; }
#define CHECK(c) do { checks++; if (!(c)) { if (bad++ < 20) printf("line %d: %s\n", __LINE__, #c); } } while (0)

const uint32_t clock_points[] = { 144000000u, 72000000u, 36000000u };
const unsigned clock_points_n = 3;
static unsigned at, moves, told;
uint32_t clock_point_go(unsigned p) { CHECK(crit && p < 3u && p != at); at = p; moves++; return clock_points[p]; }
void k_clock_changed(uint32_t hz) { CHECK(crit && hz == clock_points[at]); told++; }

#define N 6
int main(void)
{
    static struct k_clock_need n[N];
    CHECK(k_clock_max() == 144000000u && at == 0);
    CHECK(!k_clock_need(&n[0], K_CLOCK_FULL) && at == 0 && !moves);
    CHECK(!k_clock_need(&n[1], 0) && at == 0);               /* one that needs nothing lowers nothing for the others */
    CHECK(!k_clock_need(&n[0], 0) && at == 2 && moves == 1);
    CHECK(!k_clock_need(&n[1], 32400000u) && at == 2);       /* 36 MHz less the spare tenth: exactly enough */
    CHECK(!k_clock_need(&n[1], 32400001u) && at == 1);
    CHECK(!k_clock_need(&n[1], 20000000u) && at == 2);
    CHECK(!k_clock_need(&n[2], 20000000u) && at == 1);       /* each alone would fit, together they don't */
    CHECK(k_clock_need(&n[3], 90000000u) == 1 && at == 0);   /* too much together: as fast as it goes, and it says so */
    CHECK(k_clock_need(&n[5], 1000000u) == 1 && at == 0);    /* to whoever asks while it is so */
    (void)k_clock_need(&n[5], 0);
    CHECK(!k_clock_need(&n[3], 89600000u) && at == 0);       /* one that takes less makes it fit again */
    CHECK(!k_clock_need(&n[3], 0) && at == 1);
    CHECK(!k_clock_need(&n[2], 0) && at == 2);
    CHECK(!k_clock_floor(&n[4], 36000001u) && at == 1);      /* a limit isn't added to the shares, and has no spare */
    CHECK(!k_clock_floor(&n[4], 36000000u) && at == 2);
    CHECK(!k_clock_need(&n[0], K_CLOCK_FULL) && at == 0);    /* somebody waits: no share, so others still fit */
    CHECK(!k_clock_need(&n[2], 100000000u) && at == 0);
    CHECK(k_clock_need(&n[2], 144000001u) == 1 && at == 0);
    for (int i = 0; i < N; i++) (void)k_clock_need(&n[i], 0);
    CHECK(at == 2);
    uint32_t want[N] = { 0 };
    int lim[N] = { 0 };
    srand(1);
    for (int i = 0; i < 20000; i++) {
        unsigned k = (unsigned)rand() % N;
        int l = rand() % 4 == 0;
        uint32_t hz = rand() % 3 ? (uint32_t)(rand() % (l ? 160 : 80)) * 1000000u : 0u;
        uint64_t sum = l ? 0 : hz;
        uint32_t least = l ? hz : 0;
        for (unsigned j = 0; j < N; j++) {
            if (j == k) continue;
            if (!lim[j]) sum += want[j];
            else if (want[j] > least) least = want[j];
        }
        int fits = sum * 10u <= 144000000ull * 9u && hz <= 144000000u;
        if (least > 144000000u) least = 144000000u;
        int r = l ? k_clock_floor(&n[k], hz) : k_clock_need(&n[k], hz);
        CHECK(r == !fits);
        want[k] = hz > 144000000u ? 144000000u : hz; lim[k] = l;
#define OK(p) (clock_points[p] >= least && sum * 10u <= (uint64_t)clock_points[p] * 9u)
        CHECK((OK(at) || (!at && r)) && (at == 2 || !OK(at + 1)));
        CHECK(!crit && moves == told);
    }
    printf("%s %d checks, %d failed\n", bad ? "FAIL" : "PASS", checks, bad);
    return bad != 0;
}
