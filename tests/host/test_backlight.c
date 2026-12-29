/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The AP30's brightness curve: every percent brighter than the one before, no pulse shorter than the light passes */
#include <stdio.h>
#include "munix/backlight.h"

int main(void)
{
    int bad = 0;
    for (uint32_t p = 1; p <= 100u; p++) {
        uint32_t on = backlight_on_pm(p), hz = backlight_hz(on);
        double pulse_us = on * 1000.0 / hz;
        bad += on == 0 || on > 1000u || on <= backlight_on_pm(p - 1u);
        bad += hz < 3700u || hz > 15000u || pulse_us < 6.6;
    }
    bad += backlight_on_pm(100) != 1000u || backlight_on_pm(101) != 1000u || backlight_on_pm(0) != 0u || backlight_on_pm(1) < 24u || backlight_on_pm(1) > 26u;
    printf("BAD %d\n", bad);
    return bad != 0;
}
