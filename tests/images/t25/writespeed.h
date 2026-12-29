/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * How long reads and writes take by their size, and which writes pause: T25 (microSD) and T30 (internal). The time of a
 * command and the time of a sector can be told apart from the averages; an emulator can be set by them.
 */
#ifndef T25_WRITESPEED_H
#define T25_WRITESPEED_H

#include <stdint.h>

#define WSPEED_LATE 10000u                       /* us: a write that took longer is a pause */
struct wspeed { const char *what; uint32_t n, count, step, write; uint32_t done, sum, least, most, late, at[8]; int rc; };
/* sectors a command, commands, sectors from one to the next */
#define WSPEED_ROWS { \
    { .what = "W   1 ", .n = 1, .count = 1024, .step = 1, .write = 1 }, { .what = "W   8 ", .n = 8, .count = 1024, .step = 8, .write = 1 }, \
    { .what = "W  32 ", .n = 32, .count = 256, .step = 32, .write = 1 }, { .what = "W 128 ", .n = 128, .count = 128, .step = 128, .write = 1 }, \
    { .what = "R   1 ", .n = 1, .count = 512, .step = 1 }, { .what = "R   8 ", .n = 8, .count = 512, .step = 8 }, \
    { .what = "R 128 ", .n = 128, .count = 128, .step = 128 }, { .what = "R 1 SCATTERED ", .n = 1, .count = 512, .step = 4099 } }
#define WSPEED_N 8

/* io(write, s, n): n sectors at sector s of a file of `sectors`; us(): a clock */
static void wspeed_run(struct wspeed *r, uint32_t sectors, int (*io)(int write, uint32_t s, uint32_t n), uint32_t (*us)(void))
{
    r->done = r->sum = r->most = r->late = 0;
    r->least = 0xFFFFFFFFu;
    r->rc = 0;
    for (uint32_t i = 0; i < r->count; i++) {
        uint32_t t0 = us();
        if ((r->rc = io((int)r->write, i * r->step % (sectors - r->n + 1u), r->n)) != 0) return;
        uint32_t t = us() - t0;
        r->done++;
        r->sum += t;
        if (t < r->least) r->least = t;
        if (t > r->most) r->most = t;
        if (t > WSPEED_LATE) { if (r->late < 8u) r->at[r->late] = i; r->late++; }
    }
}

#define WSPEED_HEAD "              N  AVG US    MIN    MAX >10MS"
static char *wspeed_num(char *o, uint32_t v, int width)
{
    char b[10];
    int n = 0;
    do { b[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    for (; width > n; width--) *o++ = ' ';
    while (n) *o++ = b[--n];
    *o = 0;
    return o;
}
/* o: 48 characters and the end */
static void wspeed_text(const struct wspeed *r, char *o)
{
    const char *s = r->what;
    int n = 0;
    for (; *s; n++) *o++ = *s++;
    for (; n < 13; n++) *o++ = ' ';
    o = wspeed_num(o, r->done, 4);
    o = wspeed_num(o, r->done ? r->sum / r->done : 0u, 6);
    o = wspeed_num(o, r->least, 7);
    o = wspeed_num(o, r->most, 7);
    (void)wspeed_num(o, r->late, 5);
}

#endif
