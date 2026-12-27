/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/storage/deadspot.c, driven by tools/tests/test_deadspot_host.py: the rules one by one, then
 * readers that start over after each silence, on cards with random bad stretches: each comes to an end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/deadspot.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static struct deadspot d;
static void silent(uint32_t lba, uint32_t n) { dead_silent(&d, lba, n); dead_back(&d); }

static struct { uint32_t a, b; } bad[8];
static unsigned nbad, silences;
static int rd(uint32_t lba, uint32_t n)          /* 0 read, 1 refused, 2 the card went silent (and is back) */
{
    if (dead_check(&d, lba, n)) return 1;
    for (unsigned i = 0; i < nbad; i++)
        if (lba < bad[i].b && bad[i].a < lba + n) {
            silences++;
            dead_silent(&d, lba, n);
            dead_silent(&d, 5, 1);               /* (someone else's read while it is silent) */
            dead_back(&d);
            return 2;
        }
    return 0;
}

int main(void)
{
    uint32_t pl;
    CHECK(!dead_check(&d, 0, 100) && dead_piece(&d, 0, 100, &pl) == 100 && !pl);
    silent(1000, 32);
    CHECK(!dead_check(&d, 1000, 32));            /* once says nothing yet */
    silent(5000, 8);                             /* another place in between doesn't push it out */
    silent(1010, 32);
    CHECK(dead_check(&d, 1010, 1) && dead_check(&d, 1031, 1) && !dead_check(&d, 1032, 8) && !dead_check(&d, 1000, 10));
    CHECK(dead_piece(&d, 1000, 32, &pl) == 10 && !pl);
    CHECK(dead_piece(&d, 1010, 32, &pl) == 22 && pl == 22);
    CHECK(dead_piece(&d, 1012, 4, &pl) == 4 && pl == 22);
    CHECK(dead_piece(&d, 1032, 32, &pl) == 32 && !pl);
    silent(1032, 8);                             /* beside it: joined at once */
    CHECK(dead_check(&d, 1039, 1) && dead_piece(&d, 1010, 64, &pl) == 30 && pl == 30);
    silent(5000, 8);
    CHECK(dead_check(&d, 5000, 1) && dead_check(&d, 1010, 1));     /* two places at a time */
    dead_silent(&d, 9000, 8);                    /* silent, and not back: later reads don't count */
    dead_silent(&d, 9000, 8);
    CHECK(!dead_check(&d, 9000, 8));
    dead_back(&d);
    dead_forget(&d);
    CHECK(dead_piece(&d, 1010, 8, &pl) == 8 && !pl && !dead_check(&d, 1010, 8) && !dead_check(&d, 5000, 8));
    silent(9000, 8);
    CHECK(!dead_check(&d, 9000, 8));             /* the first time was forgotten too */

    srand(3);
    unsigned most = 0;
    for (int r = 0; r < 20000; r++) {
        memset(&d, 0, sizeof d);
        silences = 0;
        nbad = 1u + (unsigned)rand() % 3u;
        for (unsigned i = 0; i < nbad; i++) {
            bad[i].a = 100u + (unsigned)rand() % 20000u;
            bad[i].b = bad[i].a + 1u + (rand() % 4 ? 0u : (unsigned)rand() % 300u);
        }
        uint32_t dir = (unsigned)rand() % 20000u;
        for (uint32_t pos = 0, tries = 0; pos < 21000u;) {      /* a folder's read, then the song from where it was */
            CHECK(++tries < 5000u);
            if (rd(dir, 8) == 2) continue;
            uint32_t want = 1u + (unsigned)rand() % 40u, n = dead_piece(&d, pos, want, &pl);
            CHECK(n && n <= want);
            int e = rd(pos, n);
            CHECK(pl ? e == 1 : e != 1);         /* a piece is all one kind */
            if (e != 2) pos += n;
        }
        if (silences > most) most = silences;
    }
    CHECK(most < 700);
    printf("ok\n");
    fprintf(stderr, "most silences %u, %u bytes\n", most, (unsigned)sizeof d);
    return 0;
}
