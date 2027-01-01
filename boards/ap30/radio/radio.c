/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The Bluetooth module's supply and line: UART1 at 115200, GPIO2_7. See munix/board_radio.h. */
#include "config.h"
#include "rknanod/gpio.h"
#include "munix/board.h"
#include "munix/board_radio.h"
#include "munix/rk_uart.h"

#define QUIET_US 4000u                           /* as the device tests had it (T20, T27, T36) */

void board_radio_power(int on, struct k_task *t, uint32_t bit)
{
    if (on) {
        (void)rk_uart1_on(115200u, t, bit);
        gpio_set_output(BOARD_PIN_BT_POWER, BOARD_BT_POWER_ACTIVE_HIGH);
        return;
    }
    board_radio_off();                           /* the supply, then both lines low: a high one would feed it */
    rk_uart1_off();
}
void board_radio_send(const uint8_t *b, uint32_t n) { (void)rk_uart1_send(b, n); }
uint32_t board_radio_burst(uint8_t *b, uint32_t max) { return rk_uart1_burst(b, max, QUIET_US); }
int board_radio_pending(void) { return rk_uart1_pending(); }
void board_radio_again(void) { rk_uart1_again(); }
