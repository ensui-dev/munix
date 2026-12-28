/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Host test of services/storage/volwr.c, driven by tools/tests/test_volwr_host.py: every place around the volume's ends
 * against a plain rule in 64 bits, volumes at both ends of the numbers, shut before and during a write, a device's error. */
#include <stdio.h>
#include "munix/volwr.h"

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)

static struct volwr w;
static unsigned calls;
static uint32_t got_lba, got_n;
static const void *got_src;
static int result, saw_busy, shut_inside;
static int raw(void *ctx, uint32_t lba, uint32_t n, const void *src)
{
    calls += ctx == &w;
    got_lba = lba; got_n = n; got_src = src;
    saw_busy = w.busy;
    if (shut_inside) w.shut = 1;
    return result;
}

int main(void)
{
    static const char data[4];
    CHECK(volwr_write(&w, 1, 1, data) == -1 && !w.busy);         /* nothing set */
    w.raw = raw; w.ctx = &w;
    CHECK(volwr_write(&w, 1, 1, data) == -1 && !calls);          /* no volume */
    static const uint32_t starts[] = { 0, 1, 64, 8192, 0x7FFFFFFFu, 0xFFFFFF00u }, lens[] = { 1, 2, 64, 256 };
    static const uint32_t counts[] = { 0, 1, 2, 63, 64, 65, 255, 256, 257, 0x7FFFFFFFu, 0xFFFFFFC0u, 0xFFFFFFFFu };
    for (unsigned s = 0; s < 6; s++)
        for (unsigned l = 0; l < 4; l++)
            for (int64_t p = -70; p < 330; p++)
                for (unsigned c = 0; c < 12; c++) {
                    w.start = starts[s]; w.sectors = lens[l];
                    uint32_t lba = (uint32_t)((int64_t)w.start + p);     /* (wraps on purpose) */
                    uint64_t end = (uint64_t)lba + counts[c], stop = (uint64_t)w.start + w.sectors;
                    int ok = counts[c] && lba > w.start && end <= stop;
                    calls = 0;
                    CHECK(volwr_write(&w, lba, counts[c], data) == (ok ? 0 : -1) && calls == (unsigned)ok && !w.busy);
                    if (ok) CHECK(got_lba == lba && got_n == counts[c] && got_src == data && saw_busy);
                }
    w.start = 100; w.sectors = 50;
    result = -5;
    CHECK(volwr_write(&w, 120, 2, data) == -5 && !w.busy);
    result = 0;
    shut_inside = 1; calls = 0;
    CHECK(volwr_write(&w, 120, 2, data) == 0 && calls == 1 && !w.busy);  /* the write under way ends */
    CHECK(volwr_write(&w, 120, 2, data) == -1 && calls == 1 && !w.busy); /* none after it */
    puts("ok");
    return 0;
}
