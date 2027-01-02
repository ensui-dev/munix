/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* T51's log format: where the next sector goes, and what a start does (tests/images/t51/rec.h). */
#include <stdio.h>
#include "../images/t51/rec.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static struct bl_sector with(unsigned part, unsigned what)
{
    struct bl_sector s = { .part = (uint8_t)part, .count = 1 };
    s.r[0].what = (uint8_t)what;
    return s;
}
int main(void)
{
    CHECK(bl_next(-1) == 0 && bl_next(0) == 1 && bl_next(BL_SECTORS - 1) == 0);
    CHECK(2u * BL_RUN_MAX <= BL_SECTORS);        /* the run before always stays */
    struct bl_sector a = { .run = 2, .seq = 0 }, b = { .run = 1, .seq = 99 }, c = { .run = 2, .seq = 1 };
    CHECK(bl_newer(&a, &b) && !bl_newer(&b, &a) && bl_newer(&c, &a) && !bl_newer(&a, &a));
    struct bl_sector s;
    s = with(1, BL_BASE); CHECK(bl_resume(&s) == BD_DISCHARGE);
    s = with(1, BL_LATE | 5u << 4); CHECK(bl_resume(&s) == BD_DISCHARGE);    /* a load's number is no event */
    static const uint8_t over[] = { BE_OFF_LOW, BE_OFF_FLOOR, BE_OFF_TIME, BE_CABLE_IN };
    for (unsigned i = 0; i < sizeof over; i++) { s = with(1, BL_EVENT | (unsigned)over[i] << 4); CHECK(bl_resume(&s) == BD_CHARGE); }
    s = with(1, BL_EVENT | BE_RESTART << 4); CHECK(bl_resume(&s) == BD_DISCHARGE);
    s = with(1, BL_EVENT | BE_STEPS_OFF << 4); CHECK(bl_resume(&s) == BD_DISCHARGE);
    s = with(2, BL_BASE); CHECK(bl_resume(&s) == BD_CHARGE);
    s = with(2, BL_EVENT | BE_DONE << 4); CHECK(bl_resume(&s) == BD_CHARGE);
    s = with(2, BL_EVENT | BE_END << 4); CHECK(bl_resume(&s) == BD_FRESH);
    s = with(1, 0); s.count = 0; CHECK(bl_resume(&s) == BD_DISCHARGE);
    if (!fails) printf("ok\n");
    return fails != 0;
}
