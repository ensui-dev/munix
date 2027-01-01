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
#include "munix/backlight.h"
#include "munix/board.h"

/* The Bluetooth module without its supply, and its serial lines low: a line left high would feed it through its input. A
   restart keeps the pins, and the boot loader writes its text to that same line */
void board_radio_off(void)
{
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 2)) = RK_MASKED(0x000Fu, 0u);             /* GPIO2_16 / 17 as GPIO */
    gpio_set_output(BOARD_PIN_CONSOLE_TX, 0);
    gpio_set_output(BOARD_PIN_BT_UART_RX, 0);
}

void board_early_init(void)
{
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    /* After a crash the amplifier would still play what the DAC makes of it, and the DAC, never off, would wait half a second
       for a crystal that runs already (it reports the start only). The amplifier first */
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 0);
    gpio_set_output(BOARD_PIN_DAC_POWER, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF3Cu, 0u);            /* GPIO2_A1 (mute), A2 (DAC supply), A4, A6, A7 */
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);            /* GPIO1_A4, the amplifier */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x03C0u, 0u);            /* GPIO0_B3 (card detect), B4 (USB sound switch) */
    board_radio_off();
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    /* GPIO2_A0 and B9 (the wheel), A5 (Power) as GPIO, their pulls off (M5b) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    gpio_set_input(BOARD_PIN_CHARGER_STAT);
}

void board_backlight(unsigned percent)
{
    uint32_t on = backlight_on_pm(percent);
    if (percent && on < 1000u && rk_pwm_start(0, 0, rk_clk_pclk_hz(), backlight_hz(on), 1000u - on, 0)) {
        GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0100u);   /* GPIO2_A4 = pwm0_out (after the start) */
        return;
    }
    gpio_write(BOARD_PIN_BACKLIGHT, percent ? BOARD_BACKLIGHT_ACTIVE_HIGH : !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0000u);       /* the pin as a GPIO again */
    rk_pwm_stop(0, 0);
}

int board_usb_power(void) { return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u; }
int board_charging(void) { return !gpio_read(BOARD_PIN_CHARGER_STAT); }     /* the charger holds it low while it charges */
void board_amp_off(void) { gpio_write(BOARD_PIN_AMP_ENABLE, 0); }
void board_power_drop(void) { gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH); }
