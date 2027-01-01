/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T22 parts 6, 6a and 6b (docs/t22.md): the CS43198's PDN_DONE after PDN_HP with and without the serial clocks, its
 * volume ramp by rate and as a stepped fade, and a search for a lock bit of the audio PLL. Silence only (a zero DMA
 * ring); the DAC's output ends muted. Earphones out.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/gpio.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_i2c.h"
#include "munix/rk_i2s.h"
#include "munix/rk_dmac.h"
#include "munix/cs43198.h"
#include "audio.h"

struct audio_res audio_res;
const uint32_t audio_rates[AUD_RATES] = { 44100u, 48000u, 88200u, 96000u, 176400u, 192000u };
static const uint8_t sprates[AUD_RATES] = { 1, 2, 3, 4, 5, 6 };
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define VOL_40 80u                               /* 0.5 dB a code */
#define VOL_20 40u
#define VOL_14 28u
#define RING_WORDS 2048u
#define RING_BLOCKS 8u
static struct cs43198 dac = { DAC_BUS, 0x33u, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static uint32_t ring[RING_WORDS] __attribute__((aligned(8)));
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));
static unsigned ch;
static int tx_on;

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}
static uint32_t now_us(void) { return (uint32_t)(port_now() / K_TICKS_PER_US); }

/* the serial clocks on (the DMA ring of silence feeding I2S1) or off */
static int tx(int on)
{
    if (on && !tx_on) {
        static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 };
        rk_i2s1_dma(1, 16u);
        if (rk_dma_m2p_ring(ch, &p, ring, RING_WORDS, lli, RING_BLOCKS)) return -1;
        busy_us(1000u);
        rk_i2s1_clear_underrun();
        rk_i2s1_start();
        tx_on = 1;
    } else if (!on && tx_on) {
        rk_i2s1_stop();
        rk_i2s1_dma(0, 0);
        rk_dma_abort(ch);
        tx_on = 0;
    }
    return 0;
}
static int clocks(uint32_t fs)
{
    uint32_t mclk = rk_clk_audio_set(fs, 0);
    if (!mclk) return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * fs), 64u };
    return rk_i2s1_config(&f) ? -2 : 0;
}
static void vol(uint8_t code)
{
    (void)cs43198_write(&dac, CS43198_PCM_VOL_A, code);
    (void)cs43198_write(&dac, CS43198_PCM_VOL_B, code);
}
static void int1_clear(void) { uint8_t v; (void)cs43198_read(&dac, CS43198_INT_STATUS1, &v); }
static int pdn_hp_on(void)
{
    uint8_t v;
    if (cs43198_read(&dac, CS43198_PDN, &v)) return -1;
    return cs43198_write(&dac, CS43198_PDN, (uint8_t)(v | CS43198_PDN_HP)) ? -1 : 0;
}

/* PDN_HP, then INT_STATUS1 every 1 ms up to limit_ms for PDN_DONE; with the clocks off and restart_ms set, they
   start again after restart_ms */
static void pdn_time(struct pdn_case *c, uint32_t limit_ms, uint32_t restart_ms)
{
    int1_clear();
    if (pdn_hp_on()) { c->err = -1; c->done = 1; return; }
    uint32_t t0 = now_us();
    c->us = 0xFFFFFFFFu;
    for (;;) {
        uint32_t t = now_us() - t0;
        uint8_t v = 0;
        if (cs43198_read(&dac, CS43198_INT_STATUS1, &v)) { c->err = -2; break; }
        if (v & CS43198_INT_PDN_DONE) { c->us = now_us() - t0; break; }
        if (t >= limit_ms * 1000u) break;
        if (restart_ms && !tx_on && t >= restart_ms * 1000u) { (void)tx(1); c->restarted = 1; c->restart_us = t; }
        busy_us(1000u);
    }
    c->done = 1;
}

/* back to playing silence at -40 dB, unmuted, the ramp soft, after a PDN_HP case */
static int output_back(uint8_t level)
{
    if (tx(1)) return -1;
    if (cs43198_output_on(&dac, busy_us, &tr) < 0) return -2;
    (void)cs43198_ramp(&dac, 1);
    vol(level);
    (void)cs43198_mute(&dac, 0);
    k_sleep(300u * K_TICKS_PER_MS);              /* the volume settles */
    return 0;
}
/* the output down cleanly for a new rate (as the player's re-clock): mute, output off with PDN_DONE, clocks off */
static int rate_to(unsigned i)
{
    (void)cs43198_mute(&dac, 1);
    k_sleep(100u * K_TICKS_PER_MS);
    (void)cs43198_output_off(&dac, busy_us, &tr);
    (void)tx(0);
    if (cs43198_set_rate(&dac, sprates[i])) return -1;
    if (clocks(audio_rates[i])) return -2;
    return output_back(VOL_40);
}

/* 6b: the ACODEC words from 0x200 sampled for 10 ms after the PLL call (the driver's wait set to its 200 us minimum:
   the first 200 us are not seen); a bit set late is a lock-bit candidate */
static void pll_scan(struct pll_scan *s, uint32_t fs)
{
    rk_clk_audio_lock_wait(200u);
    uint32_t t0 = now_us();
    (void)rk_clk_audio_set(fs, 0);
    s->set_us = now_us() - t0;
    for (unsigned w = 0; w < AUD_PLL_WORDS; w++) s->first[w] = s->last[w] = REG32(RK_ACODEC_BASE + 0x200u + 4u * w);
    uint32_t t1 = now_us();
    while (now_us() - t1 < 10000u) {
        for (unsigned w = 0; w < AUD_PLL_WORDS; w++) {
            uint32_t v = REG32(RK_ACODEC_BASE + 0x200u + 4u * w);
            if (v != s->last[w]) { s->last[w] = v; s->changed_us[w] = s->set_us + (now_us() - t1); }
        }
    }
    rk_clk_audio_lock_wait(5000u);               /* the driver's default again */
}

static void audio_lines_on(void)
{
    gpio_set_output(BOARD_PIN_DAC_MUTE, 1);
    gpio_set_output(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    busy_us(2000);
    gpio_set_output(BOARD_PIN_DAC_POWER, 1);
    busy_us(1000);
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 1);
    busy_us(8000);
    k_sleep(10u * K_TICKS_PER_MS);
}
static void audio_lines_off(void)
{
    gpio_write(BOARD_PIN_AMP_ENABLE, 0);
    gpio_write(BOARD_PIN_DAC_MUTE, 1);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    gpio_write(BOARD_PIN_DAC_POWER, 0);
}

void audio_run(unsigned dma_ch)
{
    struct audio_res *r = &audio_res;
    ch = dma_ch;
    r->state = 1;
    pll_scan(&r->cold, 44100u);                  /* 6b first: the PLL's cold start */
    rk_i2c_init(DAC_BUS, DAC_ROUTE, 400000u);
    audio_lines_on();
    int rc = 99;
    for (int i = 0; i < 5 && rc != 1; i++) {
        rc = cs43198_identify(&dac, &id);
        if (rc != 1) k_sleep(20u * K_TICKS_PER_MS);
    }
    if (rc != 1) { r->state = -1; audio_lines_off(); return; }
    struct cs43198_play pc = { 1u, 0x02u, 1u, 0x02u, VOL_40, 0x20u };
    if (cs43198_play_setup(&dac, &pc, busy_us, &tr) < 0) { r->state = -2; audio_lines_off(); return; }
    (void)cs43198_mute(&dac, 1);
    rk_i2s1_init();
    if (clocks(44100u) || output_back(VOL_40)) { r->state = -3; audio_lines_off(); return; }
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);

    /* part 6 */
    (void)cs43198_mute(&dac, 1);                 /* 1: TX stopped right after the mute */
    (void)tx(0);
    pdn_time(&r->c6[0], 1000u, 500u);
    (void)output_back(VOL_40);
    (void)cs43198_mute(&dac, 1);                 /* 2: the ramp over (200 ms), then TX stopped */
    k_sleep(200u * K_TICKS_PER_MS);
    (void)tx(0);
    pdn_time(&r->c6[1], 1000u, 500u);
    (void)output_back(VOL_40);
    (void)cs43198_mute(&dac, 1);                 /* 3: the ramp over, TX off 100 ms, on again, PDN_HP at once */
    k_sleep(200u * K_TICKS_PER_MS);
    (void)tx(0);
    k_sleep(100u * K_TICKS_PER_MS);
    (void)tx(1);
    pdn_time(&r->c6[2], 500u, 0);
    (void)output_back(VOL_40);

    /* 6a: 0xFF on both volumes from -40 dB, PDN_HP right after, TX running, at every rate */
    for (unsigned i = 0; i < AUD_RATES; i++) {
        if (rate_to(i)) { r->rate[i].err = -3; r->rate[i].done = 1; continue; }
        vol(0xFFu);
        pdn_time(&r->rate[i], 500u, 0);
        (void)output_back(VOL_40);
    }
    (void)rate_to(1);                            /* 48 kHz: from -20 dB, and the stepped fade against one write */
    (void)output_back(VOL_20);
    vol(0xFFu);
    pdn_time(&r->from20, 500u, 0);
    for (int k = 0; k < 2; k++) {
        if (k) (void)rate_to(0);                 /* then 44.1 kHz */
        (void)output_back(VOL_14);
        for (unsigned c = VOL_14; c < 0xFFu; c += 6u) { vol((uint8_t)c); busy_us(3000u); }
        vol(0xFFu);
        pdn_time(&r->step[k], 500u, 0);
        (void)output_back(VOL_14);
        vol(0xFFu);
        pdn_time(&r->single[k], 500u, 0);
        (void)output_back(VOL_40);
    }

    /* 6b: a change of family, 44.1 -> 48 kHz, the output down first */
    (void)cs43198_mute(&dac, 1);
    k_sleep(100u * K_TICKS_PER_MS);
    (void)cs43198_output_off(&dac, busy_us, &tr);
    (void)tx(0);
    pll_scan(&r->fam, 48000u);

    /* part 7: one register write and one read over I2C (the volume, the output muted and off), 32 of each */
    r->w_min = r->r_min = 0xFFFFFFFFu;
    uint32_t ws = 0, rs = 0;
    for (int k = 0; k < 32; k++) {
        uint32_t t0 = now_us();
        (void)cs43198_write(&dac, CS43198_PCM_VOL_A, 0xFFu);
        uint32_t t1 = now_us();
        uint8_t v;
        (void)cs43198_read(&dac, CS43198_PCM_VOL_A, &v);
        uint32_t t2 = now_us(), w = t1 - t0, rd = t2 - t1;
        ws += w; rs += rd;
        if (w < r->w_min) r->w_min = w;
        if (w > r->w_max) r->w_max = w;
        if (rd < r->r_min) r->r_min = rd;
        if (rd > r->r_max) r->r_max = rd;
    }
    r->w_mean = ws / 32u;
    r->r_mean = rs / 32u;
    r->i2c_clkdiv = REG32(RK_I2C1_BASE + 0x04u);
    r->pclk_hz = rk_clk_pclk_hz();

    (void)cs43198_power_down_all(&dac);
    audio_lines_off();
    r->state = 2;
}
