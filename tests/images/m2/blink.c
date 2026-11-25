/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Backlight blink code, same timing as T0 (docs/t0.md, "What you see"), as a
 * kernel task: every segment is a k_sleep(), so it also exercises the timers.
 * Per value: 2 s steady, 1 s dark, per nibble (MSB first) nibble + 1 flashes of
 * 150 ms on / 250 ms off, 1 s dark between nibbles and values, 4 s dark after
 * the list.
 */
#include "config.h"
#include "rknanod/gpio.h"
#include "munix/kernel.h"
#include "m2.h"

static void light(int on)
{
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH ? on : !on);
}

static void seg(int on, uint32_t ms)
{
    light(on);
    k_sleep(ms * K_TICKS_PER_MS);
}

void m2_blink_list(const struct m2_value *v, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        seg(1, 2000);
        seg(0, 1000);
        for (unsigned k = 0; k < v[i].nibbles; k++) {
            unsigned d = (v[i].value >> (4u * (v[i].nibbles - 1u - k))) & 15u;
            for (unsigned f = 0; f <= d; f++) {
                seg(1, 150);
                seg(0, 250);
            }
            seg(0, 1000);
        }
    }
    seg(0, 3000);                               /* + the 1 s above = 4 s after the list */
}
