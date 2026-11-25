/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* PWM blocks (PWMB0 0x400F0000, PWMB1 0x40100000), 4 channels each.
 * Source: RKNanoD TRM V1.0 ch21. */
#ifndef MUNIX_RKNANOD_PWM_H
#define MUNIX_RKNANOD_PWM_H

#include "armv7m.h"
#include "rknanod/memmap.h"

#define PWM_CNT(ch)         (0x10u * (ch) + 0x0u)
#define PWM_PERIOD(ch)      (0x10u * (ch) + 0x4u)
#define PWM_DUTY(ch)        (0x10u * (ch) + 0x8u)
#define PWM_CTRL(ch)        (0x10u * (ch) + 0xCu)

#define PWM_CTRL_EN          (1u << 0)
#define PWM_CTRL_CONTINUOUS  (1u << 1)  /* pwm_mode = 01 */
#define PWM_CTRL_DUTY_POS    (1u << 3)  /* duty cycle polarity positive */
#define PWM_CTRL_INACT_POS   (1u << 4)  /* inactive state polarity positive */
#define PWM_CTRL_CENTER      (1u << 5)
#define PWM_CTRL_LP_EN       (1u << 8)
#define PWM_CTRL_CLK_SCALED  (1u << 9)

#endif
