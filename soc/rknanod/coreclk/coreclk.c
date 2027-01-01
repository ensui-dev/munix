/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
#include "munix/coreclk.h"
#include "munix/clock.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_dmac.h"

/* of the 200 MHz that the start sets (rk_clk_set): core A's divider and the peripherals' (log2), 25 MHz at both */
#define SLOWEST 50000000u
const uint32_t clock_points[] = { 200000000u, SLOWEST };
const unsigned clock_points_n = sizeof clock_points / sizeof *clock_points;
/* The sound controller needs about 224 cycles of core A for each sample pair: 43 MHz at 192 kHz. With a slower point the sound
   service has to say that it needs them (k_clock_need) before this line may go */
_Static_assert(SLOWEST >= 192000u * 224u, "too slow for 192 kHz, and the sound service doesn't say so yet");
static const uint8_t core_div[] = { 1, 4 }, apb_log2[] = { 3, 1 };

static uint32_t held;
void clock_points_hold(uint32_t dma) { held = dma; }

static void hold(int on)
{
    for (unsigned ch = 0; ch < RK_DMA_CHANNELS; ch++)
        if ((held >> ch) & 1u) rk_dma_pause(ch, on);
}

/* the PLL is untouched. Without it (it didn't lock at the start) the crystal goes on as it is */
uint32_t clock_point_go(unsigned p)
{
    hold(1);
    (void)rk_clk_core_div(core_div[p], apb_log2[p]);
    hold(0);
    return rk_clk_sys_hz();
}
