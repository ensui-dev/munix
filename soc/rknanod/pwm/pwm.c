/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* PWM output channels. Registers: RKNanoD TRM V1.0 ch21. */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/cru.h"
#include "rknanod/pwm.h"
#include "munix/rk_pwm.h"

static uintptr_t base(unsigned block) { return block ? RK_PWM1_BASE : RK_PWM0_BASE; }

uint32_t rk_pwm_start(unsigned block, unsigned ch, uint32_t pclk_hz, uint32_t freq_hz,
                      uint32_t duty_permille, uint32_t pol)
{
    if (block > 1u || ch > 3u || !freq_hz || freq_hz > pclk_hz / 2u || duty_permille > 1000u)
        return 0;
    if (block == 0u) {
        cru_gate(CLK_PCLK_PWM0, 0);
        cru_reset(RST_PWM0, 0);
    }
    uintptr_t b = base(block);
    uint32_t period = pclk_hz / freq_hz, duty = (uint32_t)((uint64_t)period * duty_permille / 1000u);
    /* prescale 1, non-scaled clock */
    uint32_t ctrl = PWM_CTRL_EN | PWM_CTRL_CONTINUOUS | (pol & (PWM_CTRL_DUTY_POS | PWM_CTRL_INACT_POS));
    if (REG32(b + PWM_CTRL(ch)) == ctrl) {
        /* it runs: both take effect at the end of a period (TRM 21.6.4). One may end between the two writes, so the order
           keeps the duty within the period */
        if (period < REG32(b + PWM_PERIOD(ch))) {
            REG32(b + PWM_DUTY(ch)) = duty;
            REG32(b + PWM_PERIOD(ch)) = period;
        } else {
            REG32(b + PWM_PERIOD(ch)) = period;
            REG32(b + PWM_DUTY(ch)) = duty;
        }
        return period;
    }
    REG32(b + PWM_CTRL(ch)) = 0;
    REG32(b + PWM_CNT(ch)) = 0;
    REG32(b + PWM_PERIOD(ch)) = period;
    REG32(b + PWM_DUTY(ch)) = duty;
    REG32(b + PWM_CTRL(ch)) = ctrl;
    return period;
}

void rk_pwm_duty(unsigned block, unsigned ch, uint32_t period, uint32_t duty_permille)
{
    if (block > 1u || ch > 3u || duty_permille > 1000u)
        return;
    REG32(base(block) + PWM_DUTY(ch)) = (uint32_t)((uint64_t)period * duty_permille / 1000u);
}

void rk_pwm_stop(unsigned block, unsigned ch)
{
    if (block > 1u || ch > 3u)
        return;
    REG32(base(block) + PWM_CTRL(ch)) = 0;
}
