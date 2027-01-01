/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include "munix/clock.h"
#include "munix/port.h"

static struct k_clock_need *needs;
static unsigned now_at;                          /* the start leaves the fastest */

__attribute__((weak)) void k_clock_changed(uint32_t hz) { (void)hz; }

uint32_t k_clock_max(void) { return clock_points[0]; }

static int set(struct k_clock_need *n, uint32_t hz, uint8_t floor)
{
    uint32_t sum = 0, least = 0, top = clock_points[0];
    int r = hz > top && hz != K_CLOCK_FULL;      /* more than there is: all there is */
    if (hz == K_CLOCK_FULL) floor = 1;
    if (hz > top) hz = top;
    uint32_t c = port_crit_enter();
    if (!n->listed) { n->listed = 1; n->next = needs; needs = n; }
    n->hz = hz;
    n->floor = floor;
    for (const struct k_clock_need *i = needs; i; i = i->next) {
        if (!i->floor) { sum += i->hz; if (sum > top) sum = top; }       /* top is too much already, and no overflow */
        else if (i->hz > least) least = i->hz;
    }
    unsigned p = clock_points_n - 1u;
#define SHORT(k) (sum * 10u > clock_points[k] * K_CLOCK_USE)     /* up to 429 MHz */
    while (p && (clock_points[p] < least || SHORT(p))) p--;
    if (SHORT(0)) r = 1;
    if (p != now_at) { now_at = p; k_clock_changed(clock_point_go(p)); }
    port_crit_exit(c);
    return r;
}
int k_clock_need(struct k_clock_need *n, uint32_t hz) { return set(n, hz, 0); }
int k_clock_floor(struct k_clock_need *n, uint32_t hz) { return set(n, hz, 1); }
