/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B control from core A. Order and registers: MUNIX specs dualcore.md
 * § Core B control and § Behaviour 1-2 (RKNanoD TRM V1.0 ch3.7 CRU, ch4 GRF,
 * ch5 PMU; mailbox layout as documented there).
 *
 * PMU_PWRDN_CON has no write mask: core A is its only writer. CRU and GRF
 * writes use the per-bit masks (cru_gate / cru_reset).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "rknanod/mailbox.h"
#include "munix/port.h"
#include "munix/rk_coreb.h"

#define PD_HIGH_BIT  (1u << 1)          /* PMU_PWRDN_CON / PMU_PWRDN_ST */
#define TICKS_PER_US 24u

extern const uint8_t rk_coreb_exec_start[], rk_coreb_exec_end[];

/* PD_HIGH clocks core B needs (not HIFIACC 0x39, not DMAC2 0x4B) */
static const uint8_t ram_clks[] = {
    CLK_HDRAM(0), CLK_HDRAM(1), CLK_HDRAM(2), CLK_HDRAM(3),
    CLK_HDRAM(4), CLK_HDRAM(5), CLK_HDRAM(6), CLK_HDRAM(7),
    CLK_HIRAM(0), CLK_HIRAM(1), CLK_HIRAM(2), CLK_HIRAM(3),
};
/* hclk_cal_core is on whenever PD_HIGH is: the stock power-up enables it with
 * the others and holds core B by its reset only. With it gated, every core-A
 * access to HIGHRAM hung and no mailbox status bit rose (M3 runs 2026-11-25). */
static const uint8_t infra_clks[] = {
    CLK_ASYNC_BRG, CLK_HDRAM_IF, CLK_HIRAM_IF, CLK_HCLK_HIGH, CLK_HIGH_MATRIX,
    CLK_HCLK_CAL_CORE,
};
static const uint8_t infra_rsts[] = {
    RST_ASYNC_BRG, RST_HIGH_MATRIX, RST_HIGHRAM1, RST_HIGHRAM0,
};

static void delay_ticks(uint32_t t)
{
    k_time_t end = port_now() + t;
    while (port_now() < end) {
    }
}

static int wait_reg(uintptr_t reg, uint32_t mask, uint32_t want, uint32_t timeout, uint32_t *took)
{
    k_time_t t0 = port_now(), now = t0;
    while ((REG32(reg) & mask) != want) {
        now = port_now();
        if (now - t0 > timeout) {
            if (took)
                *took = (uint32_t)(now - t0);
            return RK_COREB_ETIMEOUT;
        }
    }
    if (took)
        *took = (uint32_t)(port_now() - t0);
    return 0;
}

/* ---- mailbox ---------------------------------------------------------------- */
void rk_mbox_init(void)
{
    cru_gate(CLK_PCLK_MAILBOX, 0);
    cru_reset(RST_MAILBOX, 1);
    delay_ticks(TICKS_PER_US);
    cru_reset(RST_MAILBOX, 0);
    cpu_dsb();
    MBOX_REG(MBOX_A2B_INTEN) = 0;
    MBOX_REG(MBOX_B2A_INTEN) = 0;
    MBOX_REG(MBOX_A2B_STATUS) = 0xFu;
    MBOX_REG(MBOX_B2A_STATUS) = 0xFu;
    cpu_dsb();
}

void rk_mbox_ring(unsigned ch, uint32_t cmd, uint32_t dat)
{
    cpu_dsb();                                  /* rings and records first */
    MBOX_REG(MBOX_A2B_CMD(ch & 3u)) = cmd;
    MBOX_REG(MBOX_A2B_DAT(ch & 3u)) = dat;
}

void rk_mbox_enable(unsigned ch)
{
    MBOX_REG(MBOX_B2A_INTEN) |= 1u << (ch & 3u);
}

void rk_mbox_ack(unsigned ch)
{
    MBOX_REG(MBOX_B2A_STATUS) = 1u << (ch & 3u);
    cpu_dsb();
}

/* ---- power -------------------------------------------------------------------- */
int rk_coreb_powered(void)
{
    return !(PMU_REG(PMU_PWRDN_ST) & PD_HIGH_BIT);
}

void rk_coreb_hold(void)
{
    cru_reset(RST_CAL_CORE, 1);
    cpu_dsb();
}

int rk_coreb_held(void)
{
    return cru_in_reset(RST_CAL_CORE);
}

void rk_coreb_gate_ram(int off)
{
    for (unsigned i = 0; i < sizeof ram_clks; i++)
        cru_gate(ram_clks[i], off);
    cpu_dsb();
}

int rk_coreb_power_on(uint32_t timeout, uint32_t *took)
{
    int r = 0;
    if (took)
        *took = 0;
    rk_coreb_hold();
    cru_reset(RST_HIFI, 1);
    cru_reset(RST_DMA2, 1);
    for (unsigned i = 0; i < sizeof infra_rsts; i++)
        cru_reset(infra_rsts[i], 1);
    if (!rk_coreb_powered()) {
        PMU_REG(PMU_PWRDN_CON) &= ~PD_HIGH_BIT;
        r = wait_reg(RK_PMU_BASE + PMU_PWRDN_ST, PD_HIGH_BIT, 0, timeout, took);
        if (r)
            return r;
    }
    for (unsigned i = 0; i < sizeof infra_clks; i++)
        cru_gate(infra_clks[i], 0);
    rk_coreb_gate_ram(0);
    cpu_dsb();
    delay_ticks(TICKS_PER_US);
    for (unsigned i = 0; i < sizeof infra_rsts; i++)
        cru_reset(infra_rsts[i], 0);
    cpu_dsb();
    return 0;
}

int rk_coreb_power_off(uint32_t timeout, uint32_t *took)
{
    rk_coreb_hold();
    cru_reset(RST_HIFI, 1);
    cru_reset(RST_DMA2, 1);
    for (unsigned i = 0; i < sizeof infra_rsts; i++)
        cru_reset(infra_rsts[i], 1);
    cpu_dsb();
    rk_coreb_gate_ram(1);
    for (unsigned i = 0; i < sizeof infra_clks; i++)
        cru_gate(infra_clks[i], 1);
    cpu_dsb();
    PMU_REG(PMU_PWRDN_CON) |= PD_HIGH_BIT;
    return wait_reg(RK_PMU_BASE + PMU_PWRDN_ST, PD_HIGH_BIT, PD_HIGH_BIT, timeout, took);
}

/* ---- clock -------------------------------------------------------------------- */
/* Output of the clock source both cores divide (TRM ch3: APLL in normal mode,
 * else the 24 MHz crystal through the slow-mode divider). */
static uint32_t pll_out_hz(void)
{
    uint32_t con0 = CRU_REG(CRU_APLL_CON0), con1 = CRU_REG(CRU_APLL_CON1);
    uint32_t con2 = CRU_REG(CRU_APLL_CON2), mode = CRU_REG(CRU_MODE_CON);
    uint32_t refdiv = con1 & 0x3Fu, pd2 = (con1 >> 6) & 7u, pd1 = (con0 >> 12) & 7u;
    uint32_t fbdiv = con0 & 0xFFFu;
    if (!(mode & 1u))
        return 24000000u / (((mode >> 8) & 0x3Fu) + 1u);
    if (con0 & (1u << 15))
        return 24000000u;                       /* bypass */
    if (!refdiv || !pd1 || !pd2)
        return 0;
    uint64_t vco = (uint64_t)24000000u * fbdiv / refdiv;
    if (!(con1 & (1u << 12)))                   /* fractional mode */
        vco += ((uint64_t)24000000u * (con2 & 0xFFFFFFu) / refdiv) >> 24;
    return (uint32_t)(vco / pd1 / pd2);
}

static uint8_t resp_on;                         /* HIGHRAM response cycles set by rk_coreb_set_clock */
/* HIFIACC and DMAC2 for the codec modules (executive service hifi_lpc), only when a mode uses them (specs
   architecture.md: core A releases core-B accelerators when a module needs them; dualcore.md: reset at every start) */
void rk_coreb_hifi(int on)
{
    if (on) {
        cru_reset(RST_HIFI, 1);
        cru_reset(RST_DMA2, 1);
        cru_gate(CLK_HIFI, 0);
        cru_gate(CLK_HCLK_HIGH_DMA, 0);
        delay_ticks(TICKS_PER_US);
        cru_reset(RST_HIFI, 0);
        cru_reset(RST_DMA2, 0);
    } else {
        cru_reset(RST_HIFI, 1);
        cru_reset(RST_DMA2, 1);
        cru_gate(CLK_HIFI, 1);
        cru_gate(CLK_HCLK_HIGH_DMA, 1);
    }
    cpu_dsb();
}

uint32_t rk_coreb_set_clock(uint32_t max_hz)
{
    uint32_t src = pll_out_hz();
    if (!src || !max_hz)
        return 0;
    uint32_t n = (src + max_hz - 1u) / max_hz;  /* divide by n, n = 1..8 */
    if (n < 1u)
        n = 1u;
    if (n > 8u)
        n = 8u;
    /* HIGHRAM0 / 1 are single-cycle only below ~150 MHz (TRM ch12.3): from there on one more response cycle
       (GRF_INTER_CON0 bits 14 caliram / 15 caldram, TRM ch4), set before the clock rises, cleared after it falls */
    uint32_t hz = src / n;
    if (hz >= 150000000u) {
        GRF_REG(GRF_INTER_CON0) = RK_MASKED(3u << 14, 3u << 14);
        resp_on = 1;
    }
    cpu_dsb();
    /* bit 15 = 0: PLL source; bits 14:12 = n - 1 */
    CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(0xF000u, (n - 1u) << 12);
    cpu_dsb();
    if (hz < 150000000u && resp_on) {          /* only undo what we set: no extra write otherwise */
        GRF_REG(GRF_INTER_CON0) = RK_MASKED(3u << 14, 0u);
        resp_on = 0;
    }
    return hz;
}

/* ---- load and start --------------------------------------------------------------- */
uint32_t rk_coreb_exec_size(void)
{
    return (uint32_t)(rk_coreb_exec_end - rk_coreb_exec_start);
}

int rk_coreb_load(void)
{
    uint32_t n = rk_coreb_exec_size();
    if (!rk_coreb_held())
        return RK_COREB_ESTATE;
    if (n == 0 || n > COREB_EXEC_MAX || (n & 3u))
        return RK_COREB_ESIZE;
    const uint32_t *src = (const uint32_t *)(const void *)rk_coreb_exec_start;
    volatile uint32_t *dst = (volatile uint32_t *)COREB_EXEC_ADDR;
    for (uint32_t i = 0; i < n / 4u; i++)
        dst[i] = src[i];
    cpu_dsb();
    for (uint32_t i = 0; i < n / 4u; i++)
        if (dst[i] != src[i])
            return RK_COREB_EVERIFY;
    return 0;
}

struct coreb_ctrl *rk_coreb_ctrl_init(uint32_t core_b_hz)
{
    struct coreb_ctrl *c = rk_coreb_ctrl();
    volatile uint32_t *w = (volatile uint32_t *)c;
    for (unsigned i = 0; i < sizeof *c / 4u; i++)
        w[i] = 0;
    c->magic = COREB_MAGIC;
    c->abi = COREB_ABI;
    c->core_b_hz = core_b_hz;
    c->timer_hz = 24000000u;
    coreb_ring_init(&c->cmd);
    coreb_ring_init(&c->evt);
    cpu_dsb();
    return c;
}

volatile uint32_t rk_coreb_t_release;

void rk_coreb_release(void)
{
    MBOX_REG(MBOX_A2B_STATUS) = 0xFu;
    MBOX_REG(MBOX_B2A_STATUS) = 0xFu;
    cpu_dsb();
    delay_ticks(5u * TICKS_PER_US);
    rk_coreb_t_release = REG32(COREB_TIME_TIMER);   /* the start-up split (T10): core B's clock starts here */
    cru_reset(RST_CAL_CORE, 0);
    cpu_dsb();
}

uint32_t rk_coreb_hw_status(void)
{
    return GRF_REG(GRF_SOC_STATUS1) & 0xFu;
}
