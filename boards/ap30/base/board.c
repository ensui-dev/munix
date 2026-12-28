/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include <stdint.h>
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/rk_clk.h"
#include "munix/rk_pwm.h"
#include "munix/board.h"

void board_early_init(void)
{
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    /* GPIO2_A0 and B9 (the wheel), A5 (Power) as GPIO, their pulls off (M5b) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
}

void board_backlight(unsigned percent)
{
    unsigned pct = percent > 100u ? 100u : percent < 5u ? 5u : percent;
    uint32_t off_pm = percent ? 1000u - (100u + (pct - 5u) * 900u / 95u) : 1000u;
    if (percent && off_pm && rk_pwm_start(0, 0, rk_clk_pclk_hz(), 15000u, off_pm, 0)) {
        GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0100u);   /* GPIO2_A4 = pwm0_out (after the start) */
        return;
    }
    gpio_write(BOARD_PIN_BACKLIGHT, percent ? BOARD_BACKLIGHT_ACTIVE_HIGH : !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0000u);       /* the pin as a GPIO again */
    rk_pwm_stop(0, 0);
}

int board_usb_power(void) { return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u; }
void board_power_drop(void) { gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH); }
