/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/player/include/munix/player_vol.h on the host (tools/tests/test_player_vol_host.py). */
#include <stdio.h>
#include <stdlib.h>
#include "munix/player_vol.h"

static int checks;
#define OUT(output, limit, level) ((output) << 16 | (limit) << 8 | (level))      /* PLAYER_OUT_ARG (munix/player.h) */
#define CHECK(c) do { checks++; if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main(void)
{
    /* the levels: each louder than the one below, in 0.5 or 1 dB steps, at the ends and joints as agreed */
    CHECK(pl_vol_hdb(0) == PL_VOL_SILENT && pl_vol_hdb(1) == 160 && pl_vol_hdb(41) == 80 && pl_vol_hdb(81) == 40 &&
          pl_vol_hdb(100) == 2 && pl_vol_hdb(101) == 2);
    for (unsigned l = 1; l < 100; l++) {
        uint32_t d = pl_vol_hdb(l) - pl_vol_hdb(l + 1);
        CHECK(d == (l >= 41 && l < 81 ? 1u : 2u));
    }
    /* slow: a detent is a step, all the way up to the limit and down to silent */
    struct vol_turn t = { 0 };
    uint8_t ref = 0;
    uint32_t ms = 1000;
    unsigned v = 0;
    for (int i = 0; i < 100; i++) {
        vol_turned(&t, 1, ms += VOL_FAST_MS);
        unsigned was = v;
        v = vol_apply(&t, v, 81, &ref);
        CHECK(v == (was < 81 ? was + 1 : 81));
    }
    CHECK(ref == 19);
    for (int i = 0; i < 90; i++) { vol_turned(&t, -1, ms += VOL_FAST_MS); v = vol_apply(&t, v, 81, &ref); }
    CHECK(v == 0 && ref == 19);
    /* the first detent after a rest is slow, the ones close after it are two steps */
    vol_turned(&t, 1, ms += 5000);
    CHECK((v = vol_apply(&t, 50, 100, &ref)) == 51);
    vol_turned(&t, 1, ms += 40);
    CHECK((v = vol_apply(&t, v, 100, &ref)) == 53);
    vol_turned(&t, 1, ms += 40);
    vol_turned(&t, 1, ms += 40);                 /* two gathered before the player's task ran */
    CHECK((v = vol_apply(&t, v, 100, &ref)) == 57);
    vol_turned(&t, -1, ms += 40);                /* turned back: one step, then fast again */
    CHECK((v = vol_apply(&t, v, 100, &ref)) == 56);
    vol_turned(&t, -1, ms += 40);
    CHECK((v = vol_apply(&t, v, 100, &ref)) == 54);
    /* a batch in one call: fast by its average pace */
    vol_turned(&t, -4, ms += 1000);
    CHECK(vol_apply(&t, 60, 100, &ref) == 56);
    vol_turned(&t, -4, ms += 200);
    CHECK(vol_apply(&t, 60, 100, &ref) == 52);
    /* never two steps above 81, nor over it, nor past the limit; extra steps are not counted as refused */
    ref = 0;
    for (unsigned from = 78; from < 100; from++) {
        t = (struct vol_turn){ 0 };
        vol_turned(&t, 1, ms += 1000);
        (void)vol_apply(&t, from, 100, &ref);
        vol_turned(&t, 1, ms += 10);
        CHECK(vol_apply(&t, from, 100, &ref) == (from < 80 ? from + 2 : from + 1));
        vol_turned(&t, -1, ms += 1000);
        (void)vol_apply(&t, from, 100, &ref);
        vol_turned(&t, -1, ms += 10);
        CHECK(vol_apply(&t, from, 100, &ref) == (from < 82 ? from - 2 : from - 1));
    }
    CHECK(ref == 0);
    t = (struct vol_turn){ 0 };
    vol_turned(&t, 2, ms += 1000);
    CHECK(vol_apply(&t, 80, 81, &ref) == 81 && ref == 1);
    vol_turned(&t, 1, ms += 10);
    CHECK(vol_apply(&t, 80, 81, &ref) == 81 && ref == 1);
    /* a lowered limit takes the volume down without a detent */
    CHECK(vol_apply(&t, 100, 60, &ref) == 60 && ref == 1);
    /* a change of output (PLAYER_OUTPUT): the level held to the limit given with it, both in range, no other output */
    unsigned lv = 7, lm = 7;
    CHECK(vol_output(OUT(1, 100, 90), &lv, &lm) == 1 && lv == 90 && lm == 100);
    CHECK(vol_output(OUT(0, 60, 90), &lv, &lm) == 0 && lv == 60 && lm == 60);
    CHECK(vol_output(OUT(0, 0, 5), &lv, &lm) == 0 && lv == 1 && lm == 1);
    CHECK(vol_output(OUT(1, 255, 255), &lv, &lm) == 1 && lv == PL_VOL_MAX && lm == PL_VOL_MAX);
    CHECK(vol_output(0, &lv, &lm) == 0 && lv == 0 && lm == 1);
    lv = lm = 7;
    CHECK(vol_output(OUT(2, 81, 41), &lv, &lm) == -1 && vol_output(-1, &lv, &lm) == -1 && lv == 7 && lm == 7);
    /* anything at all: the level stays in range, a detent moves it at most two steps, nothing is left over */
    srand(7);
    t = (struct vol_turn){ 0 };
    v = 41;
    for (int i = 0; i < 200000; i++) {
        unsigned lim = 1u + (unsigned)rand() % 100u;
        if (v > lim) v = lim;
        int sum = 0, calls = rand() % 4;
        for (int k = 0; k < calls; k++) {
            int n = rand() % 50 ? rand() % 9 - 4 : (rand() - RAND_MAX / 2);
            vol_turned(&t, n, ms += (uint32_t)rand() % 300u);
            sum = n > 200 || n < -200 ? 1000 : sum + (n < 0 ? -n : n);
        }
        unsigned w = vol_apply(&t, v, lim, &ref);
        CHECK(w <= lim && !t.steps && !t.extra);
        unsigned moved = w > v ? w - v : v - w;
        CHECK(sum >= 200 || moved <= 2u * (unsigned)sum);
        v = w;
    }
    printf("ok %d\n", checks);
    return 0;
}
