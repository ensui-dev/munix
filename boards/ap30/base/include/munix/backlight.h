/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A brightness in percent as the backlight's PWM (docs/ap30-player.md, "The backlight"). */
#ifndef MUNIX_BACKLIGHT_H
#define MUNIX_BACKLIGHT_H
#include <stdint.h>

/* 1..100 -> the on-time in 1/1000: 25 at 1, 264 at 50, 1000 at 100; 0 is off. By the eye, not by the light: steps of the same
   size look the same (CIE lightness, L* = 18 at 1 to 100). On the device the light goes out around 21:
   1 is the least that stays on, with a little to spare. */
static inline uint32_t backlight_on_pm(uint32_t percent)
{
    if (!percent) return 0;
    uint32_t t = (33660u + 820u * ((percent < 100u ? percent : 100u) - 1u)) / 99u;
    return t * t * t / 1560896u;                 /* 1000 x (t / 1160)^3; 1160^3 fits 32 bits */
}
/* The PWM's frequency for it. The light passes a pulse of 6.7 us (10 % at 15 kHz) but not one of 3.3 us, so below 10 % the pulse
   stays that long and comes less often: 15 kHz down to 3.75 kHz. Around 3.15 kHz and below such pulses give no light on the device */
static inline uint32_t backlight_hz(uint32_t on_pm) { return on_pm < 100u ? on_pm * 150u : 15000u; }

#endif
