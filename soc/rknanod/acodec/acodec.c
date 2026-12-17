/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ACODEC input side. See munix/rk_acodec.h. Registers and flow: RKNanoD TRM V1.0 ch9; LICFG4 (power-down bits the
 * TRM misprints as a copy of LICFG3) and the bias settle time from the MUNIX specs audio.md § Internal ACODEC [SDK].
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "munix/rk_acodec.h"

#define A(off)        REG32(RK_ACODEC_BASE + (off))
#define VCTL          0x040u
#define DIGEN         0x058u
#define CLKE          0x060u
#define RTCFG2        0x088u
#define ADCCFG0       0x0C0u
#define ADCCFG1       0x0C4u
#define ADCSR         0x0D0u
#define ALC0          0x0D4u
#define ADCNG         0x0E0u
#define ADCHPF        0x0E8u
#define LICFG0        0x180u
#define LICFG1        0x184u
#define LICFG2        0x188u
#define LICFG4        0x190u
#define I2SCKM        0x240u
#define I2STXCR0      0x260u
#define I2STXCR1      0x264u
#define I2STXCR2      0x268u
#define I2STXCMD      0x270u

#define RT_IBIAS_PWD    (1u << 2)
#define RT_VAG_BUF_PWD  (1u << 1)
#define RT_REF_PWD      (1u << 0)
#define ADC_PWD_LR      (3u << 6)        /* ADCCFG0 */
#define ADC_MUTE_LR     (3u << 6)        /* ADCCFG1 */
#define VCTL_ADC_MASK   (1u << 7 | 1u << 5 | 1u << 1)   /* ADCBYPS, ADCFADE, ADCCZDT */
#define VCTL_ADC_FADE   (1u << 5 | 1u << 1)
#define DIG_ADC_EN      (1u << 5)
#define DIG_I2STX_EN    (1u << 4)
#define CK_ADC          (1u << 5)
#define CK_I2STX        (1u << 4)
#define LI4_MIC_PD      (3u << 4)        /* LICFG4: mic amp L / R power-down (1 = off) [SDK] */
#define LI4_MUX_PD      (3u << 0)        /* LICFG4: input mux L / R power-down (1 = off) [SDK] */

uint32_t rk_acodec_reg(uint32_t off) { return A(off); }

uint32_t rk_acodec_ref_on(rk_acodec_sleep_fn sleep_us)
{
    uint32_t was = A(RTCFG2);
    if (was & RT_REF_PWD) {
        A(RTCFG2) = was & ~RT_REF_PWD;
        sleep_us(200000u);
    }
    A(RTCFG2) = A(RTCFG2) & ~(RT_VAG_BUF_PWD | RT_IBIAS_PWD);
    cpu_dsb();
    return was;
}

void rk_acodec_ref_off(void)
{
    A(RTCFG2) = A(RTCFG2) | RT_IBIAS_PWD | RT_VAG_BUF_PWD | RT_REF_PWD;
    cpu_dsb();
}

/* bias voltage, then (mic) 50 ms for the bias to settle, then source, gain and the input power switches [SDK order] */
static void set_inputs(const struct rk_adc_cfg *c, rk_acodec_sleep_fn sleep_us)
{
    uint32_t b = c->boost & 3u;
    uint32_t s = c->src & 3u;
    A(LICFG0) = (uint32_t)(c->micbias_sel & 7u) << 4 | b << 2 | b;
    cpu_dsb();
    if (c->in_power && s == RK_ADC_SRC_MIC)
        sleep_us(50000u);
    A(LICFG1) = (c->mic_diff ? 3u << 4 : 0u) | s << 2 | s;
    uint32_t g = c->mux_gain & 15u;
    A(LICFG2) = g << 4 | g;
    if (c->in_power)
        A(LICFG4) = s == RK_ADC_SRC_MIC ? 0u : LI4_MIC_PD;   /* mux on; mic amps only for the mic source */
    cpu_dsb();
}

void rk_acodec_adc_on(const struct rk_adc_cfg *c, rk_acodec_sleep_fn sleep_us)
{
    A(ADCCFG1) = A(ADCCFG1) | ADC_MUTE_LR;
    set_inputs(c, sleep_us);
    A(VCTL) = (A(VCTL) & ~VCTL_ADC_MASK) | VCTL_ADC_FADE;
    A(ALC0) = 0;
    A(ADCNG) = 0;
    A(ADCHPF) = 0;
    A(ADCSR) = c->fs_shift & 7u;
    A(ADCCFG0) = A(ADCCFG0) & ~ADC_PWD_LR;
    /* ACODEC I2S transmitter: master, SCLK on, 64 SCLK per frame, I2S normal, MSB first (flow text), 24 bits */
    A(I2SCKM) = (uint32_t)(c->mck_div & 15u) << 4 | 1u << 2 | 1u;
    A(I2STXCR0) = 0;
    A(I2STXCR1) = 0;
    A(I2STXCR2) = 0x17u;
    A(CLKE) = A(CLKE) | CK_ADC | CK_I2STX;
    A(DIGEN) = A(DIGEN) | DIG_I2STX_EN;
    A(I2STXCMD) = 1u << 1;
    cpu_dsb();
    sleep_us(1000u);
    A(DIGEN) = A(DIGEN) | DIG_ADC_EN;
    cpu_dsb();
    sleep_us(1000u);
    A(ADCCFG1) = A(ADCCFG1) & ~ADC_MUTE_LR;
    cpu_dsb();
}

void rk_acodec_adc_input(const struct rk_adc_cfg *c, rk_acodec_sleep_fn sleep_us)
{
    A(ADCCFG1) = A(ADCCFG1) | ADC_MUTE_LR;
    sleep_us(2000u);
    set_inputs(c, sleep_us);
    sleep_us(2000u);
    A(ADCCFG1) = A(ADCCFG1) & ~ADC_MUTE_LR;
    cpu_dsb();
}

void rk_acodec_inputs_off(void)
{
    A(LICFG4) = LI4_MIC_PD | LI4_MUX_PD;
    cpu_dsb();
}

void rk_acodec_adc_off(void)
{
    A(ADCCFG1) = A(ADCCFG1) | ADC_MUTE_LR;
    A(DIGEN) = A(DIGEN) & ~(DIG_ADC_EN | DIG_I2STX_EN);
    A(I2STXCMD) = 0;
    A(CLKE) = A(CLKE) & ~(CK_ADC | CK_I2STX);
    A(ADCCFG0) = A(ADCCFG0) | ADC_PWD_LR;
    A(I2SCKM) = 0;
    cpu_dsb();
}
