/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * System clock changes on core A (MUNIX specs platform.md § Behaviour 2,
 * memory_map.md § SRAM response cycles; RKNanoD TRM V1.0 ch3.6, ch3.10).
 *
 * The caller quiesces every PLL-derived user first (DMA, VOP bursts, core B)
 * and re-times them afterwards (VOP bus timing, PWM, WDT expectations). The
 * kernel clock (TIMER ch1) runs from the crystal and is not affected.
 */
#ifndef MUNIX_RK_CLK_H
#define MUNIX_RK_CLK_H

#include <stdint.h>

struct rk_clk_cfg {
    uint8_t refdiv, postdiv1, postdiv2;
    uint16_t fbdiv;
    uint8_t core_div;     /* system core = PLL / core_div (1..8); hclk follows */
    uint8_t apb_log2;     /* pclk_logic = hclk / 2^apb_log2 (0..3) */
};

#define RK_CLK_OK        0
#define RK_CLK_EINVAL   (-1)
#define RK_CLK_ENOLOCK  (-2)   /* PLL did not lock; the system stays on the crystal */

/* PLL output (Hz) for a configuration, 0 if invalid. */
uint32_t rk_clk_pll_hz(const struct rk_clk_cfg *c);
/* Current PLL output (Hz) from the CRU registers, 0 if the PLL is bypassed. */
uint32_t rk_clk_pll_now_hz(void);
/* Current system core clock (Hz) from the CRU registers. */
uint32_t rk_clk_sys_hz(void);
/* Current pclk_logic (Hz): the APB clock of the peripheral blocks (I2C, UART, I2S, ...). */
uint32_t rk_clk_pclk_hz(void);
/* Switch the system core to a new PLL setting. lock_ticks (may be NULL): time
 * from PLL power-up to lock, in TIMER ch1 ticks. */
int rk_clk_set(const struct rk_clk_cfg *c, uint32_t *lock_ticks);

#endif
