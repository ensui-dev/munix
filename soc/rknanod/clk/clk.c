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
 * and PMU-SRAM (6); stock sets them together, from 180 MHz on */
#define RESP_SYS_BITS  ((1u << 12) | (1u << 13) | (1u << 6))
#define RESP_SYS_HZ      150000000u              /* the SRAMs answer in one cycle up to about here (TRM 12.3.1) */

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
            CRU_REG(CRU_APLL_CON1) = RK_MASKED(CON1_PD, CON1_PD);      /* (the chip stays on the crystal) */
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

/* Core A's divider (and the APB divider) only, the PLL left running (core B's clock comes from the PLL through its
 * own divider, so it does not change): design review C8, the stock firmware also lowers the system core at run time
 * (platform.md § Stock clock policy). The order keeps pclk at or below the larger of its old and new values: raising,
 * the APB divider first; lowering, the core first. SRAM response cycles on before a rise past RESP_SYS_HZ, off after
 * a fall below it. The caller pauses its DMA channels around the call (the stock firmware suspends DMAC1 channels
 * 0-4, the I2S channel keeps running: the audio clock is the ACODEC PLL). */
int rk_clk_core_div(unsigned core_div, unsigned apb_log2)
{
    uint32_t pll = rk_clk_pll_now_hz();
    if (!pll || !core_div || core_div > 8u || apb_log2 > 3u)
        return RK_CLK_EINVAL;
    uint32_t old = rk_clk_sys_hz(), sys = pll / core_div;
    uint32_t c = port_crit_enter();
    if (sys >= old) {
        if (sys >= RESP_SYS_HZ)
            GRF_REG(GRF_INTER_CON0) = RK_MASKED(RESP_SYS_BITS, RESP_SYS_BITS);
        cpu_dsb();
        CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, (uint32_t)apb_log2 << 8);
        cpu_dsb();
        delay_us(2);
        CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(0x0007u, (uint32_t)(core_div - 1u));
        cpu_dsb();
        delay_us(2);
    } else {
        CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(0x0007u, (uint32_t)(core_div - 1u));
        cpu_dsb();
        delay_us(2);
        CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, (uint32_t)apb_log2 << 8);
        cpu_dsb();
        delay_us(2);
        if (sys < RESP_SYS_HZ)
            GRF_REG(GRF_INTER_CON0) = RK_MASKED(RESP_SYS_BITS, 0u);
        cpu_dsb();
    }
    port_crit_exit(c);
    return RK_CLK_OK;
}

/* ---- audio clock ------------------------------------------------------------------------------------------------ */
#define ACODEC(off)      REG32(RK_ACODEC_BASE + (off))
#define PLLCFG(n)        (0x200u + 4u * (n))
#define CFG0_CLKIN_SYS   (2u << 3)               /* PLL input = system clock (24 MHz) */
#define CFG0_OUTDIV_EN   (1u << 2)
#define CFG5_RESET       (1u << 2)
#define CFG5_PWD         (1u << 0)

struct audio_pll {
    uint32_t fs;
    uint32_t pll_hz;         /* clk_acodec_pll, nominal: a multiple of 5 * 128 * fs, callers divide it down to 64 fs */
    uint8_t cfg1, cfg2, cfg3; /* POSDIV bits 2:0, POSDIV bits 10:3, PREDIV */
    uint8_t outdiv;          /* PLLCFG4[7:4] divider code: 3 = /5, 9 = /3, 0xA = /6 */
};
/* Per-rate PLL settings as the stock firmware uses them (specs audio.md § Audio clock tree, stock rate table
 * [AP30]): VCO = 24 MHz * POSDIV / PREDIV, PLL out = VCO / (divider of the code); clk_i2s1 = PLL out / 5. */
static const struct audio_pll audio_plls[] = {
    { 44100u, 56448000u, 0x06u, 0x24u, 0x19u, 0x3u },    /* VCO 282.24 MHz / 5 */
    { 48000u, 61440000u, 0x00u, 0x30u, 0x19u, 0xAu },    /* VCO 368.64 MHz / 6 */
    { 88200u, 56448000u, 0x06u, 0x24u, 0x19u, 0x3u },
    { 96000u, 122880000u, 0x00u, 0x30u, 0x19u, 0x9u },   /* VCO 368.64 MHz / 3 */
    { 176400u, 112896000u, 0x07u, 0x0Fu, 0x09u, 0x9u },  /* VCO 338.67 MHz / 3 = 112,888,889 Hz: 63 ppm slow. The stock row asks for a
                                                            VCO of 564.48 MHz and runs 0.68 % fast (M7b) */
    { 192000u, 122880000u, 0x00u, 0x30u, 0x19u, 0x9u },
};
#define I2S1_CRU_DIV 5u
static const struct audio_pll *audio_cur;

uint32_t rk_clk_audio_regs(void)
{
    return (ACODEC(PLLCFG(1)) & 0xFFu) | (ACODEC(PLLCFG(2)) & 0xFFu) << 8 | (ACODEC(PLLCFG(3)) & 0xFFu) << 16 |
           (ACODEC(PLLCFG(4)) & 0xFFu) << 24;
}

static uint32_t audio_wait_us = 5000u;
void rk_clk_audio_lock_wait(uint32_t us) { audio_wait_us = us < 200u ? 200u : us; }

uint32_t rk_clk_audio_set(uint32_t fs, uint32_t *lock_us)
{
    const struct audio_pll *p = 0;
    for (unsigned i = 0; i < sizeof audio_plls / sizeof audio_plls[0]; i++)
        if (audio_plls[i].fs == fs)
            p = &audio_plls[i];
    if (lock_us)
        *lock_us = 0;
    if (!p)
        return 0;
    cru_gate(CLK_PCLK_ACODEC, 0);
    cru_gate(CLK_ACODEC, 0);
    if (!audio_cur || audio_cur->cfg1 != p->cfg1 || audio_cur->cfg2 != p->cfg2 || audio_cur->cfg3 != p->cfg3 ||
        audio_cur->outdiv != p->outdiv) {
        /* TRM 9.3.1 order: output divider off, reset, input = 24 MHz, dividers, power up and release reset,
           wait, output divider on. The wait: 5 ms as stock by default; the TRM asks for >= 200 us and documents no
           lock bit for this PLL (design_review C2: rk_clk_audio_lock_wait() for the device experiment). */
        ACODEC(PLLCFG(0)) &= ~CFG0_OUTDIV_EN;
        ACODEC(PLLCFG(5)) |= CFG5_RESET;
        ACODEC(PLLCFG(0)) = (ACODEC(PLLCFG(0)) & ~(3u << 3)) | CFG0_CLKIN_SYS;
        ACODEC(PLLCFG(1)) = p->cfg1;
        ACODEC(PLLCFG(2)) = p->cfg2;
        ACODEC(PLLCFG(3)) = p->cfg3;
        ACODEC(PLLCFG(4)) = (ACODEC(PLLCFG(4)) & 0x0Fu) | (uint32_t)p->outdiv << 4;
        cpu_dsb();
        k_time_t t0 = port_now();
        ACODEC(PLLCFG(5)) &= ~CFG5_PWD;
        ACODEC(PLLCFG(5)) &= ~CFG5_RESET;
        delay_us(audio_wait_us);
        ACODEC(PLLCFG(0)) |= CFG0_OUTDIV_EN;
        cpu_dsb();
        if (lock_us)
            *lock_us = (uint32_t)((port_now() - t0) / TICKS_PER_US);
        audio_cur = p;
    }
    CRU_REG(CRU_MODE_CON) = RK_MASKED(CRU_MODE_ACODEC_PLL, CRU_MODE_ACODEC_PLL);
    CRU_REG(CRU_CLKSEL_CON(3)) = RK_MASKED(0x937Fu, CRU_I2S1_PLL_ACODEC | CRU_I2S1_SRC(0) | CRU_I2S1_DIV(I2S1_CRU_DIV));
    cpu_dsb();
    return p->pll_hz / I2S1_CRU_DIV;
}
