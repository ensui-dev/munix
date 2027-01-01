/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* services/powerloop on a clock, a cell and keys made here. */
#include <stdio.h>
#include "munix/power.h"
#include "munix/kernel.h"
#include "munix/board.h"
#include "munix/input.h"

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)
static uint32_t now, mv = 3900, slept;
static int usb, power_key, other = KEY_NONE, lit = 1;
uint64_t k_now(void) { return (uint64_t)now * K_TICKS_PER_MS; }
void k_sleep(uint32_t t) { now += t / K_TICKS_PER_MS; slept++; }
uint32_t input_battery_mv(void) { return now < 200u ? 0u : mv; }      /* no reading yet before that */
int input_power_down(void) { return power_key; }
int input_key_down(void) { return other; }
int board_usb_power(void) { return usb; }
int board_charging(void) { return usb; }
static void light(int on) { lit = on; }
static const struct pm_ops ops = { .backlight = light };
static const struct pm_policy pol = { .other_wakes = 1, .off_after_ms = 3000u };
static struct power p;

/* rounds of 50 ms; the bits seen, and in at[] when each was first seen */
static unsigned run(uint32_t ms, uint32_t at[4])
{
    unsigned all = 0;
    for (uint32_t e = now + ms; now < e; ) {
        now += 50;
        unsigned r = power_step(&p, now);
        for (int i = 0; i < 4; i++) if (((r & ~all) >> i) & 1u) at[i] = now;
        all |= r;
    }
    return all;
}

int main(void)
{
    uint32_t at[4], t0;
    now = 60; p.hold = (struct pm_hold){ 0, 1, 0, 1 };                 /* (whatever was in it is gone:) */
    power_key = 1;                                                     /* the press that started the device never counts */
    CHECK(power_start(&p, &ops, &pol) == 1 && now >= 200u && now < 210u && slept && p.bat.level > 50 && !pm_is_off(&p.pm));
    CHECK(run(2900, at) == 0 && lit);
    power_key = 0;
    CHECK(run(300, at) == 0 && !lit && pm_is_off(&p.pm));              /* the idle time counts from the start */
    /* Power held: once a press, after 2 s; with another key: never */
    power_key = 1; t0 = now;
    CHECK(run(5000, at) == POWER_HELD && at[0] - t0 >= PM_HOLD_MS && at[0] - t0 <= PM_HOLD_MS + 100u);
    power_key = 0; run(100, at); power_key = 1; other = 1;
    CHECK(run(3000, at) == 0);
    power_key = 0; other = KEY_NONE; run(100, at);
    /* the cell: a level, the warning once, then empty */
    mv = 3500; t0 = now;
    CHECK(run(15000, at) == (POWER_LOW | POWER_LEVEL) && at[2] - t0 >= 10000u && at[2] - t0 <= 11100u);
    CHECK(!(run(5000, at) & POWER_LOW));
    mv = 3300; t0 = now;
    CHECK((run(4000, at) & POWER_EMPTY) && at[1] - t0 >= 2000u && at[1] - t0 <= 3100u);
    /* a charger is told; with one the cell is never too low to start */
    usb = 1;
    CHECK(run(600, at) & POWER_LEVEL);
    CHECK(power_start(&p, &ops, &pol) == 1);
    usb = 0; mv = 3200;
    CHECK(power_start(&p, &ops, &pol) == 0);
    CHECK(p.bat.mv == 3200u);                   /* the switch-off decides by it whether the flash may be written (M-206) */
    printf(fails ? "POWER FAIL %d\n" : "POWER OK\n", fails);
    return fails != 0;
}
