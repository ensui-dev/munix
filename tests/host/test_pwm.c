/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The PWM driver (soc/rknanod/pwm) on registers that only note what is written: a running channel is never stopped for a new
   period or duty, and the duty never exceeds the period, not even between the two writes. */
#include <stdio.h>
#include <stdint.h>

#include "armv7m.h"
static uint32_t *reg(uintptr_t a);
#undef REG32
#define REG32(a) (*reg((uintptr_t)(a)))
#include "../../soc/rknanod/pwm/pwm.c"

static uint32_t regs[0x40], other;
static int stops, over, order_checks;

static uint32_t *reg(uintptr_t a)
{
    if (a < RK_PWM0_BASE || a > RK_PWM0_BASE + 0xFFu) return &other;     /* (the clock gate and reset) */
    /* called before each access: look at what the writes before this one left */
    uint32_t c = regs[PWM_CTRL(0) / 4u], p = regs[PWM_PERIOD(0) / 4u], d = regs[PWM_DUTY(0) / 4u];
    if (c & PWM_CTRL_EN) { order_checks++; if (d > p) over++; } else stops++;
    return &regs[(a & 0xFFu) / 4u];
}

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(void)
{
    static const uint32_t hz[] = { 3750, 15000, 7500, 4000, 15000, 15000, 3750 };
    CHECK(rk_pwm_start(0, 0, 25000000u, 15000u, 500u, 0) == 1666u);
    CHECK(regs[PWM_PERIOD(0) / 4u] == 1666u && regs[PWM_DUTY(0) / 4u] == 833u);
    stops = 0;
    for (unsigned i = 0; i < 7u; i++)
        for (unsigned pm = 0; pm <= 1000u; pm += 25u) {
            uint32_t p = rk_pwm_start(0, 0, 25000000u, hz[i], pm, 0);
            CHECK(p == 25000000u / hz[i] && regs[PWM_PERIOD(0) / 4u] == p && regs[PWM_DUTY(0) / 4u] == p * pm / 1000u);
            CHECK(regs[PWM_DUTY(0) / 4u] <= p);
        }
    CHECK(!stops);
    CHECK(!over && order_checks > 500);
    rk_pwm_stop(0, 0);
    CHECK(!(regs[PWM_CTRL(0) / 4u] & PWM_CTRL_EN));
    CHECK(rk_pwm_start(0, 0, 25000000u, 15000u, 100u, 0) == 1666u && (regs[PWM_CTRL(0) / 4u] & PWM_CTRL_EN));
    printf("%s %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails != 0;
}
