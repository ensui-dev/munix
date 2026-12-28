/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include "munix/coreclk.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_dmac.h"

static void hold(uint32_t dma, int on)
{
    for (unsigned ch = 0; ch < RK_DMA_CHANNELS; ch++)
        if ((dma >> ch) & 1u) rk_dma_pause(ch, on);
}

/* the PLL is untouched. The peripherals' clock is core A's / 8 at full speed and / 2 at a quarter: 25 MHz both times. No other task may start a channel between the hold and the change */
uint32_t core_slow(int slow, uint32_t dma)
{
    uint32_t c = port_crit_enter();
    hold(dma, 1);
    (void)rk_clk_core_div(slow ? 4u : 1u, slow ? 1u : 3u);
    hold(dma, 0);
    port_crit_exit(c);
    return rk_clk_sys_hz();
}
