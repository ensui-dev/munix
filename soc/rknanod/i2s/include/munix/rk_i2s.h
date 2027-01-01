/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * I2S1 transmitter and I2S0 receiver (Rockchip I2S/PCM controller), master mode: the block drives SCLK and LRCK from its MCLK
 * (clk_i2s1, set up by the clock driver). Source: RKNanoD TRM V1.0 ch13 (registers 13.4, pin routes 13.5).
 * Data is fed by DMA (request 2 on DMAC1) or by the CPU through RK_I2S1_TXDR.
 */
#ifndef MUNIX_RK_I2S_H
#define MUNIX_RK_I2S_H

#include <stdint.h>
#include "rknanod/memmap.h"

#define RK_I2S1_TXDR      (RK_I2S1_BASE + 0x24u)   /* TX FIFO (TRM 13.4; stock DMA target too) */
#define RK_I2S1_DMA_REQ   2u                       /* DMAC1 handshake line (specs audio.md § DMA) */
#define RK_I2S_FIFO_DEPTH 32u

struct rk_i2s_fmt {
    unsigned bits;        /* valid bits per sample word, 16..32 */
    unsigned mclk_div;    /* MCLK / SCLK: 1, or even 2..256 */
    unsigned sclk_per_fs; /* SCLK per frame, 32..256 */
};

/* clocks on, block reset, I2S1A pins (GPIO1_1 LRCK, 1_2 SCLK, 1_3 SDO; no master clock goes out), route A in GRF_IOMUX_CON */
void rk_i2s1_init(void);
/* transmit format: I2S normal, MSB first, master; only while stopped. 0 = OK, -1 = bad arguments */
int rk_i2s1_config(const struct rk_i2s_fmt *f);
/* DMA request when the TX FIFO holds <= level words */
void rk_i2s1_dma(int on, unsigned level);
void rk_i2s1_start(void);
/* stop TX and clear the SCLK-domain TX logic */
void rk_i2s1_stop(void);
/* status: bit 1 TX underrun (sticky until rk_i2s1_clear_underrun), bit 0 TX FIFO empty-level */
uint32_t rk_i2s1_status(void);
void rk_i2s1_clear_underrun(void);
unsigned rk_i2s1_fifo_level(void);
uint32_t rk_i2s1_ckr(void);
uint32_t rk_i2s1_txcr(void);

/* ---- I2S0 receiver, slave, on the internal ACODEC (GRF_IOMUX_CON bit 12 = 1; TRM 13.5) ----
 * The ACODEC drives SCLK / LRCK; I2S0 only samples. clk_i2s0 from the ACODEC PLL / 5 (CLKSEL4, as I2S1).
 * Read by the CPU (polled); the RX data register offset is not settled (stock-style +0x28 or the TRM's 0x800
 * window), so rk_i2s0_rx_find_dr() picks the one whose read takes a word out of the FIFO. */
#define RK_I2S0_RXDR_A    (RK_I2S0_BASE + 0x28u)
#define RK_I2S0_RXDR_B    (RK_I2S0_BASE + 0x800u)
/* clocks, reset, internal ACODEC connection, slave receive, I2S normal, MSB first, right-justified store,
   bits = valid bits 16..32 */
void rk_i2s0_rx_init(unsigned bits);
void rk_i2s0_rx_start(void);
void rk_i2s0_rx_stop(void);
unsigned rk_i2s0_rx_level(void);
/* bit 17 RX overrun (sticky), bit 16 RX full */
uint32_t rk_i2s0_rx_status(void);
void rk_i2s0_rx_clear_overrun(void);
/* returns the RX data register address (A or B), 0 when neither moves the FIFO level or no data arrives in
   timeout_loops polls */
uint32_t rk_i2s0_rx_find_dr(unsigned timeout_loops);

#endif
