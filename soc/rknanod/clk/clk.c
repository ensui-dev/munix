/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * System clock change. Order: MUNIX specs platform.md § Behaviour 2 (stock
 * order, with the short delays the Echo Mini study found necessary);
 * registers: RKNanoD TRM V1.0 ch3.7 (CRU_APLL_CON0/1, MODE_CON, CLKSEL0/1),
 * ch4 (GRF_INTER_CON0 SRAM response cycles), ch3.10 (lock in APLL_CON1 bit 10,
 * at most 1500 reference cycles).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/port.h"
#include "munix/rk_clk.h"

#define XTAL_HZ        24000000u
#define TICKS_PER_US   24u
#define CON1_RSTMODE   (1u << 15)
#define CON1_PD        (1u << 14)
#define CON1_DSMPD     (1u << 12)
#define CON1_LOCK      (1u << 10)
#define CON2_4PHASE_PD (1u << 27)                /* no write mask on CON2 */
#define MODE_PLL       (1u << 0)
/* GRF_INTER_CON0: one more SRAM response cycle for SYSRAM0 (12), SYSRAM1 (13)
 * and PMU-SRAM (6); stock sets them together at >= 180 MHz system clock */
#define RESP_SYS_BITS  ((1u << 12) | (1u << 13) | (1u << 6))
#define RESP_SYS_HZ    180000000u

static void delay_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * TICKS_PER_US;
    while (port_now() < end) {
    }
}

uint32_t rk_clk_pll_hz(const struct rk_clk_cfg *c)
{
    if (!c->refdiv || c->refdiv > 63u || !c->postdiv1 || c->postdiv1 > 7u || !c->postdiv2 ||
        c->postdiv2 > 7u || !c->fbdiv || c->fbdiv > 4095u)
        return 0;
    uint64_t vco = (uint64_t)XTAL_HZ * c->fbdiv / c->refdiv;
    return (uint32_t)(vco / c->postdiv1 / c->postdiv2);
}

uint32_t rk_clk_pll_now_hz(void)
{
    uint32_t con0 = CRU_REG(CRU_APLL_CON0), con1 = CRU_REG(CRU_APLL_CON1);
    if (!(CRU_REG(CRU_MODE_CON) & MODE_PLL))
        return 0;
    struct rk_clk_cfg c = {
        .refdiv = (uint8_t)(con1 & 0x3Fu), .postdiv1 = (uint8_t)((con0 >> 12) & 7u),
        .postdiv2 = (uint8_t)((con1 >> 6) & 7u), .fbdiv = (uint16_t)(con0 & 0xFFFu),
    };
    return rk_clk_pll_hz(&c);
}

uint32_t rk_clk_sys_hz(void)
{
    uint32_t mode = CRU_REG(CRU_MODE_CON), sel0 = CRU_REG(CRU_CLKSEL_CON(0));
    uint32_t con0 = CRU_REG(CRU_APLL_CON0), con1 = CRU_REG(CRU_APLL_CON1);
    if (!(mode & MODE_PLL))
        return XTAL_HZ / (((mode >> 8) & 0x3Fu) + 1u);
    struct rk_clk_cfg c = {
        .refdiv = (uint8_t)(con1 & 0x3Fu), .postdiv1 = (uint8_t)((con0 >> 12) & 7u),
        .postdiv2 = (uint8_t)((con1 >> 6) & 7u), .fbdiv = (uint16_t)(con0 & 0xFFFu),
    };
    return rk_clk_pll_hz(&c) / ((sel0 & 7u) + 1u);
}

uint32_t rk_clk_pclk_hz(void)
{
    /* pclk_logic = hclk (= the system core clock) / 2^CLKSEL1[9:8] (TRM ch3, CRU_CLKSEL1_CON) */
    return rk_clk_sys_hz() >> ((CRU_REG(CRU_CLKSEL_CON(1)) >> 8) & 3u);
}

int rk_clk_set(const struct rk_clk_cfg *c, uint32_t *lock_ticks)
{
    uint32_t pll = rk_clk_pll_hz(c);
    if (lock_ticks)
        *lock_ticks = 0;
    if (!pll || !c->core_div || c->core_div > 8u || c->apb_log2 > 3u)
        return RK_CLK_EINVAL;
    uint32_t sys = pll / c->core_div;

    /* 1. to the crystal, crystal divider 1; core divider 1, APB /2 */
    CRU_REG(CRU_MODE_CON) = RK_MASKED(0x3F01u, 0u);
    cpu_dsb();
    delay_us(2);
    CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(0x0007u, 0u);
    CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, 1u << 8);
    cpu_dsb();
    delay_us(2);

    /* 2. software-reset select, then power-down; 4-phase output off, frac 0;
     * then the new factors (stock order) */
    CRU_REG(CRU_APLL_CON1) = RK_MASKED(CON1_RSTMODE, CON1_RSTMODE);
    CRU_REG(CRU_APLL_CON1) = RK_MASKED(CON1_PD, CON1_PD);
    CRU_REG(CRU_APLL_CON2) = CON2_4PHASE_PD;
    cpu_dsb();
    delay_us(2);
    CRU_REG(CRU_APLL_CON0) = RK_MASKED(0xFFFFu, ((uint32_t)c->postdiv1 << 12) | c->fbdiv);
    CRU_REG(CRU_APLL_CON1) = RK_MASKED(0x11FFu, CON1_DSMPD | ((uint32_t)c->postdiv2 << 6) | c->refdiv);
    cpu_dsb();

    /* 3. SRAM response cycles for the new frequency, before raising it */
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(RESP_SYS_BITS, sys >= RESP_SYS_HZ ? RESP_SYS_BITS : 0u);
    cpu_dsb();

    /* 4. power up, wait for lock (1500 reference cycles = 0.19 ms at 8 MHz) */
    delay_us(2);
    k_time_t t0 = port_now();
    CRU_REG(CRU_APLL_CON1) = RK_MASKED(CON1_PD, 0u);   /* rstmode stays set, as stock */
    cpu_dsb();
    while (!(CRU_REG(CRU_APLL_CON1) & CON1_LOCK)) {
        if (port_now() - t0 > 5000u * TICKS_PER_US) {
            GRF_REG(GRF_INTER_CON0) = RK_MASKED(RESP_SYS_BITS, 0u);
            return RK_CLK_ENOLOCK;
        }
    }
    if (lock_ticks)
        *lock_ticks = (uint32_t)(port_now() - t0);
    delay_us(10);

    /* 5. dividers, each followed by a short delay, then the PLL */
    CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(0x0007u, (uint32_t)(c->core_div - 1u));
    cpu_dsb();
    delay_us(2);
    CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, (uint32_t)c->apb_log2 << 8);
    cpu_dsb();
    delay_us(2);
    CRU_REG(CRU_MODE_CON) = RK_MASKED(MODE_PLL, MODE_PLL);
    cpu_dsb();
    delay_us(10);
    return RK_CLK_OK;
}
