/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* PWM output (TRM ch21). Block 0 = PWMB0, 1 = PWMB1; channel 0..3. The pin
 * mux is the caller's job (board layer). */
#ifndef MUNIX_RK_PWM_H
#define MUNIX_RK_PWM_H

#include <stdint.h>
#include "rknanod/pwm.h"

/* Continuous, left-aligned. duty_permille = length of the duty part of each
 * period (0..1000). pol = PWM_CTRL_DUTY_POS and / or PWM_CTRL_INACT_POS (the
 * levels of the duty part and of the disabled output; TRM duty_pol,
 * inactive_pol). pclk_hz = the block's input clock. Returns the PERIOD count
 * used (0 = invalid arguments). */
uint32_t rk_pwm_start(unsigned block, unsigned ch, uint32_t pclk_hz, uint32_t freq_hz,
                      uint32_t duty_permille, uint32_t pol);
void rk_pwm_duty(unsigned block, unsigned ch, uint32_t period, uint32_t duty_permille);
void rk_pwm_stop(unsigned block, unsigned ch);

#endif
