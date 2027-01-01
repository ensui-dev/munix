/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * AP30 panel driver. The init sequence is the stock one, copied as opaque data
 * from the MUNIX specs (display_input.md § Panel init sequence): the vendor
 * values are panel tuning whose meaning needs the controller data sheet.
 */
#include <stdint.h>
#include "config.h"
#include "rknanod/gpio.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"

/* Encoding: command, parameter count, parameters...; DELAY_MS(n) = pause. */
#define DELAY 0xFFu
static const uint8_t init_seq[] = {
    0x01, 0, DELAY, 10,                         /* SWRESET */
    0xDF, 2, 0x98, 0x53,                        /* vendor unlock */
    0xDE, 1, 0x00,                              /* page 0 */
    0xB2, 1, 0x25,
    0xB7, 4, 0x00, 0x29, 0x00, 0x51,
    0xBB, 6, 0x4F, 0x1A, 0x55, 0x73, 0x63, 0xF0,
    0xC0, 2, 0x44, 0xA4,
    0xC1, 1, 0x12,
    0xC3, 8, 0x7D, 0x07, 0x14, 0x06, 0xC8, 0x71, 0x6C, 0x77,
    0xC4, 12, 0x00, 0x00, 0x94, 0x79, 0x25, 0x0A, 0x16, 0x79, 0x25, 0x0A, 0x16, 0x82,
    0xC8, 32, 0x3F, 0x32, 0x2A, 0x22, 0x26, 0x25, 0x1E, 0x1E, 0x1C, 0x1C, 0x19, 0x0E, 0x09, 0x02, 0x06, 0x00,
              0x3F, 0x32, 0x2A, 0x22, 0x26, 0x25, 0x1E, 0x1E, 0x1C, 0x1C, 0x19, 0x0E, 0x09, 0x02, 0x06, 0x00,
    0xD0, 5, 0x04, 0x06, 0x6B, 0x0F, 0x00,
    0xD7, 2, 0x00, 0x30,
    0xE6, 1, 0x10,
    0xDE, 1, 0x01,                              /* page 1 */
    0xB7, 5, 0x03, 0x13, 0xEF, 0x35, 0x35,
    0xC1, 3, 0x14, 0x15, 0xC0,
    0xC2, 2, 0x06, 0x3A,
    0xC4, 2, 0x72, 0x12,
    0xBE, 1, 0x00,
    0xDE, 1, 0x00,                              /* back to page 0 */
    0x35, 1, 0x00,                              /* TEON, v-blank */
    0x36, 1, 0xA0,                              /* MADCTL: landscape */
    0x3A, 1, 0x05,                              /* COLMOD: RGB565 */
    0x2A, 4, 0x00, 0x00, 0x00, 0xEF,
    0x2B, 4, 0x00, 0x00, 0x01, 0x27,
    0x11, 0, DELAY, 120,                        /* SLPOUT */
    0x29, 0, DELAY, 1,                          /* DISPON */
};

static void delay_ms(uint32_t ms) { k_sleep(ms * K_TICKS_PER_MS); }

static void lcd_reset(int level)
{
    gpio_write(BOARD_PIN_LCD_RESET, level);
}

void panel_init(void)
{
    gpio_set_output(BOARD_PIN_LCD_RESET, 1);
    delay_ms(10);
    lcd_reset(0);
    delay_ms(10);                               /* at least 10 us (JD9853 10.7) */
    lcd_reset(1);
    delay_ms(120);                              /* no SLPOUT before (note 7), and a panel that was on takes as long to reset (note 6): what
                                                   it was told after 10 ms was lost at a restart (T40) */

    rk_vop_mode(RK_VOP_BYTE);
    const uint8_t *p = init_seq, *end = init_seq + sizeof init_seq;
    while (p < end) {
        if (p[0] == DELAY) {
            delay_ms(p[1]);
            p += 2;
            continue;
        }
        rk_vop_cmd(p[0]);
        unsigned n = p[1];
        p += 2;
        for (unsigned i = 0; i < n; i++)
            rk_vop_data(*p++);
    }
    rk_vop_mode(RK_VOP_PIX16);
}

/* Commands and their parameters go in byte mode: in a split mode a CMD store
 * sends more than one command cycle (TRM 15.4), and the extra 0x00 is a NOP
 * that ends CASET / RAMWR (M4 R6: nothing drawn). rk_vop_mode() drains the
 * FIFO at both switches. */
void panel_window_raw(int c0, int r0, int c1, int r1)
{
    rk_vop_mode(RK_VOP_BYTE);
    rk_vop_cmd(0x2A);                           /* CASET */
    rk_vop_data((uint32_t)c0 >> 8); rk_vop_data((uint32_t)c0 & 0xFFu);
    rk_vop_data((uint32_t)c1 >> 8); rk_vop_data((uint32_t)c1 & 0xFFu);
    rk_vop_cmd(0x2B);                           /* RASET */
    rk_vop_data((uint32_t)r0 >> 8); rk_vop_data((uint32_t)r0 & 0xFFu);
    rk_vop_data((uint32_t)r1 >> 8); rk_vop_data((uint32_t)r1 & 0xFFu);
    rk_vop_cmd(0x2C);                           /* RAMWR */
    rk_vop_mode(RK_VOP_PIX16);
}

void panel_window(int x0, int y0, int x1, int y1)
{
    panel_window_raw(x0 + PANEL_XOFF, y0, x1 + PANEL_XOFF, y1);
}

void panel_fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= PANEL_W) x1 = PANEL_W - 1;
    if (y1 >= PANEL_H) y1 = PANEL_H - 1;
    if (x1 < x0 || y1 < y0)
        return;
    panel_window(x0, y0, x1, y1);
    uint32_t n = (uint32_t)(x1 - x0 + 1) * (uint32_t)(y1 - y0 + 1);
    while (n--)
        rk_vop_data(c);
}

void panel_pixel(int x, int y, uint16_t c)
{
    panel_fill(x, y, x, y, c);
}

/* JD9853 9.2.11-12: 5 ms after SLPIN before the next command, 120 ms before SLPOUT; the picture 120 ms after SLPOUT */
void panel_sleep(int on)
{
    static k_time_t slept;
    rk_vop_mode(RK_VOP_BYTE);
    if (on) {
        rk_vop_cmd(0x28);                       /* DISPOFF */
        rk_vop_cmd(0x10);                       /* SLPIN */
        delay_ms(5);
        slept = port_now();
    } else {
        k_time_t was = slept ? port_now() - slept : 115u * K_TICKS_PER_MS;
        if (was < 115u * K_TICKS_PER_MS) k_sleep(115u * K_TICKS_PER_MS - was);
        rk_vop_cmd(0x11);                       /* SLPOUT */
        delay_ms(120);
        rk_vop_cmd(0x29);                       /* DISPON */
    }
    rk_vop_mode(RK_VOP_PIX16);
}
