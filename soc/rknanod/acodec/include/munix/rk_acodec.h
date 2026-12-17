/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * RKNanoD internal ACODEC, input side: reference block, stereo ADC, input mux (line 1, line 2, mic), mic boost,
 * and the ACODEC's own I2S transmitter, which feeds I2S0 when GRF_IOMUX_CON bit 12 is set. Source: RKNanoD TRM
 * V1.0 ch9 (9.3.1 ADC configuration flow, 9.4 registers). The ACODEC PLL must already run (rk_clk_audio_set);
 * the ADC runs in the PLL's rate family. The block's DAC / headphone side is never touched (the AP30 plays
 * through the CS43198).
 *
 * TRM gaps: no MICBIAS power bit is described (only the voltage, LICFG0[6:4]); LICFG4 is printed as a copy of
 * LICFG3; I2STXCMD shows TXS at bit 1 and TXC (clear, high active) at bit 0, which this driver follows.
 * LICFG4 per the Rockchip SDK facts in the MUNIX specs audio.md [SDK, not AP30-confirmed]: bits 5 / 4 = mic amp L / R
 * power-down, bits 1 / 0 = input mux L / R power-down, 1 = off. Written only when in_power is set (project decision
 * 2026-12-06: the one exception to "no undocumented bits").
 */
#ifndef MUNIX_RK_ACODEC_H
#define MUNIX_RK_ACODEC_H

#include <stdint.h>

#define RK_ADC_SRC_LINE1 0u
#define RK_ADC_SRC_LINE2 1u
#define RK_ADC_SRC_MIC   2u

struct rk_adc_cfg {
    uint8_t src;        /* RK_ADC_SRC_*, both channels (left = input 1 / MIC1, right = input 2 / MIC2) */
    uint8_t mic_diff;   /* differential mic mode, both channels */
    uint8_t boost;      /* mic analogue gain 0..3 = 0 / 10 / 20 / 30 dB */
    uint8_t mux_gain;   /* MUX gain 0..15 = -18 .. +27 dB in 3 dB steps (6 = 0 dB) */
    uint8_t micbias_sel;/* mic bias voltage code 0..7 = 1.5 .. 3.3 V (whether bias is on is not documented) */
    uint8_t fs_shift;   /* ADC rate = family base (8 / 11.025 / 12 kHz) << fs_shift, 0..4 */
    uint8_t mck_div;    /* I2S SCLK divider: pll_clk_div / SCLK - 1 (64 SCLK per frame) */
    uint8_t in_power;   /* drive the LICFG4 input power switches [SDK] (and wait 50 ms after a mic bias change) */
};

typedef void (*rk_acodec_sleep_fn)(uint32_t us);

/* reference block on (REF, wait 200 ms, VAG buffer and bias). Returns RTCFG2 as found before. */
uint32_t rk_acodec_ref_on(rk_acodec_sleep_fn sleep_us);
/* ADC path on as TRM 9.3.1: mute, source, volume control, rate, analogue on, clocks, I2S TX (master, 64 SCLK,
   24-bit, I2S normal), ADC on, unmute. ALC, noise gate and the high-pass filter stay off. */
void rk_acodec_adc_on(const struct rk_adc_cfg *c, rk_acodec_sleep_fn sleep_us);
/* change source / boost / gain / bias voltage while running (muted around the change) */
void rk_acodec_adc_input(const struct rk_adc_cfg *c, rk_acodec_sleep_fn sleep_us);
/* ADC path off (mute, ADC and I2S TX off, clocks off, analogue power down); the reference stays on */
void rk_acodec_adc_off(void);
/* mic amps and input muxes powered down (LICFG4 = 0x33, as the SDK's exit) [SDK]; for in_power users */
void rk_acodec_inputs_off(void);
void rk_acodec_ref_off(void);
/* register read for the screen (offset from the block base) */
uint32_t rk_acodec_reg(uint32_t off);

#endif
