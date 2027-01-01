/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Starting the AP30's screen: munix/screen.h. */
#include "munix/screen.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/disp.h"

void board_screen_init(void)
{
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);                      /* as the stock firmware; 1/1/1 drew right too, further from the panel's
                                                    limits (66 ns a byte) */
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
}

void board_screen_sleep(int on)
{
    disp_wait();                                 /* the panel's commands go over the same wires as a picture */
    panel_sleep(on);
}

void screen_start(uint16_t *fb, unsigned dma_ch, uint8_t prio)
{
    board_screen_init();
    rk_dmac1_init();
    disp_init(fb, dma_ch, prio);
}
