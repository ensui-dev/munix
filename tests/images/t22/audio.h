/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* T22 parts 6, 6a and 6b: the CS43198's PDN_DONE and volume ramp, the audio PLL's lock (docs/t22.md). Earphones out. */
#ifndef T22_AUDIO_H
#define T22_AUDIO_H
#include <stdint.h>

/* one PDN_HP: microseconds from PDN_HP to PDN_DONE (0xFFFFFFFF: not within the limit); restarted: the TX restart
   came first (after restart_us) */
struct pdn_case { uint32_t us, restart_us; uint8_t done, restarted; int8_t err; };
#define AUD_CASES 3                              /* part 6: TX stopped at the mute / after the ramp / 100 ms off */
#define AUD_RATES 6
#define AUD_PLL_WORDS 16                         /* ACODEC 0x200.. sampled */
struct pll_scan { uint32_t first[AUD_PLL_WORDS], last[AUD_PLL_WORDS], changed_us[AUD_PLL_WORDS]; uint32_t set_us; };
struct audio_res {
    int state;                                   /* 0 not run, 1 running, 2 done, < 0 failed at that step */
    struct pdn_case c6[AUD_CASES];
    struct pdn_case rate[AUD_RATES];             /* 6a: 0xFF from -40 dB at 44.1 .. 192 kHz */
    struct pdn_case from20;                      /* 6a: from -20 dB at 48 kHz */
    struct pdn_case step[2], single[2];          /* 6a: [0] 48 kHz, [1] 44.1 kHz from -14 dB */
    struct pll_scan cold, fam;                   /* 6b: the first start (44.1) and 44.1 -> 48 */
    uint32_t w_min, w_mean, w_max, r_min, r_mean, r_max;   /* part 7: one register write / read, START to STOP, us */
    uint32_t i2c_clkdiv, pclk_hz;                /* I2C1's CLKDIV and the APB clock it divides */
};
extern struct audio_res audio_res;
extern const uint32_t audio_rates[AUD_RATES];
void audio_run(unsigned dma_ch);

#endif
