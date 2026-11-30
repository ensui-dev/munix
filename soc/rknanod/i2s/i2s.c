/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * I2S1 transmitter. See munix/rk_i2s.h. Registers: RKNanoD TRM V1.0 ch13.4; clocks and reset ids: specs audio.md
 * § I2S controller; pins: TRM 13.5 (route A = GRF_IOMUX_CON bit 13 clear, GPIO1A mux 1).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/rk_i2s.h"

#define R(off)      REG32(RK_I2S1_BASE + (off))
#define I2S_TXCR    0x00u
#define I2S_CKR     0x08u
#define I2S_FIFOLR  0x0Cu
#define I2S_DMACR   0x10u
#define I2S_INTCR   0x14u
#define I2S_INTSR   0x18u
#define I2S_XFER    0x1Cu
#define I2S_CLR     0x20u

void rk_i2s1_init(void)
{
    cru_gate(CLK_PCLK_I2S1, 0);
    cru_gate(CLK_I2S1_SRC, 0);
    cru_gate(CLK_I2S1, 0);
    cru_gate(CLK_I2S1_OUT, 0);
    cru_reset(RST_I2S1, 1);
    for (volatile int i = 0; i < 100; i++) {
    }
    cru_reset(RST_I2S1, 0);
    GRF_REG(GRF_IOMUX_CON) = RK_MASKED(1u << 13, 0u);            /* I2S1 on route A */
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x00FFu, 0x0055u);       /* GPIO1_0..1_3 mux 1; GPIO1_4 (SDI) untouched */
    R(I2S_XFER) = 0;
    R(I2S_DMACR) = 0;
    /* underrun flag enabled so INTSR reports it (the NVIC line stays off: polled), cleared */
    R(I2S_INTCR) = 1u << 1 | 1u << 2;
    cpu_dsb();
}

int rk_i2s1_config(const struct rk_i2s_fmt *f)
{
    if (f->bits < 16u || f->bits > 32u || f->mclk_div < 1u || f->mclk_div > 256u || (f->mclk_div > 1u && (f->mclk_div & 1u)) ||
        f->sclk_per_fs < 32u || f->sclk_per_fs > 256u)
        return -1;
    R(I2S_XFER) = 0;
    /* I2S normal, MSB first, right-justified store (data in the low bits of the FIFO word), VDW = bits - 1 */
    R(I2S_TXCR) = (f->bits - 1u) & 0x1Fu;
    /* master, sample on posedge / drive on negedge, normal LRCK polarity, MDIV, RX and TX SCLK per frame */
    uint32_t sd = (f->sclk_per_fs - 1u) & 0xFFu;
    R(I2S_CKR) = ((f->mclk_div - 1u) << 16) | (sd << 8) | sd;
    cpu_dsb();
    return 0;
}

void rk_i2s1_dma(int on, unsigned level)
{
    R(I2S_DMACR) = (on ? 1u << 8 : 0u) | (level & 0x1Fu);
    cpu_dsb();
}

void rk_i2s1_start(void)
{
    R(I2S_XFER) = 1u;
    cpu_dsb();
}

void rk_i2s1_stop(void)
{
    R(I2S_XFER) = 0;
    cpu_dsb();
    R(I2S_CLR) = 1u;
    for (unsigned i = 0; i < 10000u && (R(I2S_CLR) & 1u); i++) {
    }
}

uint32_t rk_i2s1_status(void) { return R(I2S_INTSR) & 3u; }
void rk_i2s1_clear_underrun(void) { R(I2S_INTCR) = 1u << 1 | 1u << 2; cpu_dsb(); }
unsigned rk_i2s1_fifo_level(void) { return R(I2S_FIFOLR) & 0x3Fu; }
uint32_t rk_i2s1_ckr(void) { return R(I2S_CKR); }
uint32_t rk_i2s1_txcr(void) { return R(I2S_TXCR); }
