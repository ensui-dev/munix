/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Report channel 2: backlight blink code on GPIO2_4 as a plain GPIO (high = lit
 * assumed; specs test_images.md § Report channels). Per value: a 2 s steady
 * start flash, 1 s dark, then per nibble (MSB first) nibble+1 short flashes
 * (150 ms on, 250 ms off), 1 s dark between nibbles. 4 s dark after the list,
 * then it repeats. Non-blocking: blink_poll() runs from the main loop.
 */
#include "t0.h"

#define START_MS   2000u
#define GAP_MS     1000u
#define ON_MS      150u
#define OFF_MS     250u
#define LIST_GAP_MS 4000u

static const struct blink_value *vals;
static unsigned nvals;
static unsigned vi, ni, fi;     /* value, nibble, flash index */
static int phase;               /* 0 start, 1 gap after start, 2 flash on, 3 flash off, 4 list gap */
static uint32_t seg_start, seg_len;

void backlight(int on)
{
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH ? on : !on);
}

static void seg(int level, uint32_t ms)
{
    backlight(level);
    seg_start = tb_now();
    seg_len = ms * TICKS_PER_MS;
}

static unsigned nibble(void)
{
    const struct blink_value *v = &vals[vi];
    return (v->value >> (4u * (v->nibbles - 1u - ni))) & 15u;
}

void blink_init(const struct blink_value *list, unsigned n)
{
    vals = list;
    nvals = n;
    vi = ni = fi = 0;
    phase = 0;
    seg(1, START_MS);
}

void blink_poll(void)
{
    if (!nvals || tb_now() - seg_start < seg_len)
        return;
    switch (phase) {
    case 0:                                     /* start flash done */
        phase = 1;
        seg(0, GAP_MS);
        break;
    case 1:                                     /* begin a nibble */
        fi = 0;
        phase = 2;
        seg(1, ON_MS);
        break;
    case 2:
        phase = 3;
        seg(0, OFF_MS);
        break;
    case 3:
        if (++fi <= nibble()) {                 /* nibble+1 flashes in total */
            phase = 2;
            seg(1, ON_MS);
        } else if (++ni < vals[vi].nibbles) {
            phase = 1;
            seg(0, GAP_MS);
        } else {
            ni = 0;
            if (++vi < nvals) {
                phase = 5;
                seg(0, GAP_MS);                 /* dark, then the next start flash */
            } else {
                vi = 0;
                phase = 4;
                seg(0, LIST_GAP_MS);
            }
        }
        break;
    case 4:
    case 5:
        phase = 0;
        seg(1, START_MS);
        break;
    }
}
