/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M7b: first sound (specs test_images.md § T5 steps 2-5, 8, 9, 13; audio.md § Audio clock tree, § CS43198 DAC,
 * § Mute and pop avoidance). A quiet sine through I2S1 and the CS43198, fed by a DMAC1 LLP ring that loops on
 * itself; the image measures the real sample rate from the DMA read position against the crystal timer.
 *
 *  1. Audio lines as stock's first music start (GPIO2_1 = 1 muted, GPIO2_14 = 1, 2 ms, GPIO2_2 = 1, 1 ms,
 *     GPIO1_4 = 1, 8 + 10 ms); CS43198 ID.
 *  2. DAC set-up as DS1156F2 5.12.1 with the ASP as slave (output still powered down), volume -40 dB, gain low.
 *  3. ACODEC PLL -> clk_i2s1 -> I2S1 master, 64 SCLK per frame, 32-bit words; DMA ring of 1920 frames; I2S on.
 *  4. DAC output on (DS 5.6.1, pop-free), then the stock unmute order: GPIO0_12 = 0, 10 ms, GPIO2_1 = 0,
 *     GPIO2_14 = 0.
 *  5. Live: measured rate, underruns, DAC ASP error bits. Keys: Up / Down = next / previous rate (timed reclock),
 *     wheel = volume (-80 .. -20 dB), B = DAC soft mute on / off, A = line test (next of GPIO1_4, GPIO2_14,
 *     GPIO2_1, GPIO0_12 flipped for 2 s), Play long (KEY_START) = orderly power-down (DS 5.5.1, stock exit lines),
 *     Left / Right = page.
 *
 * Listening: headphones on the plug, NOT on the head; the level starts at -40 dB and cannot go above -20 dB.
 * Never touched: GPIO0_14 (USB switch), GPIO1_0 as GPIO (it becomes the I2S1 MCLK pin, as stock), any flash.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/rk_i2s.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 100000u
#define DMA_CH 5u                                /* the channel stock uses for I2S1 TX */

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D374231u                /* "M7B1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M7B_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

/* ---- colours, lines, log ---------------------------------------------------------- */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_err(struct line *l, int e)
{
    l_str(l, e == 0 ? "OK" : e == RK_I2C_ENAK ? "NAK" : e == RK_I2C_ETIMEOUT ? "TIMEOUT" : "ERR");
}
/* value in 1/100 units as "x.yy" */
static void l_c(struct line *l, uint32_t v100) { l_dec(l, v100 / 100u, 1); l_str(l, "."); l_dec(l, v100 % 100u, 2); }

#define LOG_N 14u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static void log_line(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}
/* waits inside the DAC driver: sleep when it is long enough to matter */
static void dac_sleep(uint32_t us)
{
    if (us >= 2000u)
        k_sleep((us / 1000u) * MS);
    else
        busy_us(us);
}

/* ---- sine ---------------------------------------------------------------------------------- */
/* sin(2 pi p / 2^32) in Q31, Taylor series on the folded quarter wave (error < 1e-6) */
static int32_t sin_q31(uint32_t p)
{
    int neg = p >= 0x80000000u;
    p &= 0x7FFFFFFFu;
    if (p > 0x40000000u)
        p = 0x80000000u - p;                     /* 0 .. pi/2 as 0 .. 2^30 */
    /* x = p * pi / 2^31 in Q30 */
    int64_t x = (int64_t)(((uint64_t)p * 3373259426u) >> 31);       /* pi * 2^30 = 3373259426 */
    int64_t x2 = (x * x) >> 30, t = x, s = x;
    /* 2^30 / ((2k)(2k+1)) for k = 1..6: no signed 64-bit division in this runtime */
    static const int32_t inv[6] = { 178956971, 53687091, 25565282, 14913081, 9761289, 6882960 };
    for (int k = 0; k < 6; k++) {
        t = -((((t * x2) >> 30) * inv[k]) >> 30);
        s += t;
    }
    if (s > 0x40000000) s = 0x40000000;
    int32_t r = (int32_t)(s > 0x3FFFFFFF ? 0x7FFFFFFF : s << 1);
    return neg ? -r : r;
}

/* ---- rates, ring ---------------------------------------------------------------------------- */
#define RING_FRAMES 1920u                        /* a whole number of tone periods at every rate below */
#define RING_BLOCKS 4u
static uint32_t ring[RING_FRAMES * 2u] __attribute__((aligned(32)));
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));

struct rate { uint32_t fs; uint8_t sprate; uint16_t period; };   /* period = frames per tone period */
static const struct rate rates[] = {
    { 44100u, 1, 40 },                           /* 1102.5 Hz */
    { 48000u, 2, 48 },                           /* 1000 Hz */
    { 88200u, 3, 80 },                           /* 1102.5 Hz */
    { 96000u, 4, 96 },                           /* 1000 Hz */
    { 176400u, 5, 160 },                         /* 1102.5 Hz */
    { 192000u, 6, 192 },                         /* 1000 Hz */
};
#define NRATES (sizeof rates / sizeof rates[0])
#define TONE_DBFS_GAIN 0x40000000                /* -6 dBFS in Q31 */

static void fill_ring(unsigned period)
{
    uint32_t step = 0xFFFFFFFFu / period + 1u;
    for (uint32_t i = 0; i < RING_FRAMES; i++) {
        int32_t s = (int32_t)(((int64_t)sin_q31(step * (i % period)) * TONE_DBFS_GAIN) >> 31);
        uint32_t w = (uint32_t)s & 0xFFFFFF00u;  /* 24-bit audio, MSB-aligned in the 32-bit word */
        ring[2u * i] = w;
        ring[2u * i + 1u] = w;
    }
    cpu_dsb();
}

/* ---- state shown on the pages ------------------------------------------------------------- */
static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static int id_rc = 99, setup_rc = 99, on_rc = 99, off_rc = 99;
static volatile unsigned cur = 1;                /* index into rates[] */
static volatile int playing, muted_dac, vol_db = 40, powered_down;
static volatile uint32_t mclk_hz, lock_us;
static volatile uint32_t meas_fs_x100;           /* measured frame rate, 1/100 Hz */
static volatile uint32_t frames_total, underruns, int2_acc, dac_errs, ring_restarts;
static volatile uint8_t fifo_now;
static volatile int dma_rc = 99;
struct rate_result { uint32_t fs_x100; uint16_t ms_stop, ms_pll, ms_start, ms_on, ms_total; uint8_t done; };
static struct rate_result rr[NRATES];

/* line test */
struct ltline { const char *name; unsigned pin; };
static const struct ltline ltl[4] = {
    { "GPIO1_4 ", BOARD_PIN_AMP_ENABLE }, { "GPIO2_14", BOARD_PIN_GPIO2_14_UNKNOWN },
    { "GPIO2_1 ", BOARD_PIN_DAC_MUTE }, { "GPIO0_12", BOARD_PIN_USB_AUDIO_SEL },
};
static volatile int lt_next, lt_active = -1;
static int lt_ack[4] = { 99, 99, 99, 99 };
static uint8_t lt_level[4];

/* commands from the UI task */
static volatile int cmd_rate = -1, cmd_mute = -1, cmd_line = -1, cmd_off;

/* ---- the sequence ---------------------------------------------------------------------- */
static void audio_lines_stock_on(void)
{
    gpio_set_output(BOARD_PIN_DAC_MUTE, 1);
    gpio_set_output(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    busy_us(2000);
    gpio_set_output(BOARD_PIN_DAC_POWER, 1);
    busy_us(1000);
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 1);
    busy_us(8000);
    k_sleep(10u * MS);
}

/* stock unmute order, about 0.5 s after the start */
static void unmute_lines(void)
{
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    k_sleep(10u * MS);
    gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
}

static uint8_t vol_code(void) { return (uint8_t)(2 * vol_db); }   /* 0.5 dB per code, 0 = 0 dB */

/* I2S stream on at rates[cur]: clock, format, ring, DMA, start. Returns 0 or a negative step number. */
static int stream_start(void)
{
    const struct rate *r = &rates[cur];
    uint32_t lu = 0;
    uint32_t mclk = rk_clk_audio_set(r->fs, &lu);
    mclk_hz = mclk;
    lock_us = lu;
    if (!mclk)
        return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * r->fs), 64u };
    if (rk_i2s1_config(&f))
        return -2;
    fill_ring(r->period);
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 }   /* burst 8, I2S on master 2: as stock */;
    rk_i2s1_dma(1, 16u);                         /* request line on first: the ring fills the FIFO, then waits */
    dma_rc = rk_dma_m2p_ring(DMA_CH, &p, ring, RING_FRAMES * 2u, lli, RING_BLOCKS);
    if (dma_rc)
        return -3;
    k_sleep(20u * MS);                           /* FIFO filled before the clocks start */
    rk_i2s1_clear_underrun();
    rk_i2s1_start();
    return 0;
}

static void stream_stop(void)
{
    rk_i2s1_stop();
    rk_i2s1_dma(0, 0);
    rk_dma_abort(DMA_CH);
}

/* measure: DMA read position against the crystal timer */
static uint32_t pos_last;
static k_time_t meas_t0;
static uint32_t meas_f0;
static int meas_windows;                         /* the first 2 s window after a (re)start is not reported */
static void meas_reset(void)
{
    meas_windows = 0;
    pos_last = (rk_dma_src_now(DMA_CH) - (uint32_t)(uintptr_t)ring) / 8u;
    meas_t0 = port_now();
    meas_f0 = frames_total;
}
static void meas_poll(void)
{
    uint32_t a = rk_dma_src_now(DMA_CH) - (uint32_t)(uintptr_t)ring;
    if (a >= sizeof ring)
        return;                                  /* between LLIs: skip this sample */
    uint32_t pos = a / 8u;
    frames_total += (pos + RING_FRAMES - pos_last) % RING_FRAMES;
    pos_last = pos;
    k_time_t dt = port_now() - meas_t0;
    if (dt >= 2000u * MS) {
        uint64_t fr = frames_total - meas_f0;
        if (meas_windows++)
            meas_fs_x100 = (uint32_t)(fr * 100u * (1000u * MS) / dt);
        meas_t0 = port_now();
        meas_f0 = frames_total;
    }
}

static void log_rate(const char *what)
{
    struct line l;
    l_init(&l); l_str(&l, what); l_dec(&l, rates[cur].fs, 1); l_str(&l, " HZ MCLK "); l_dec(&l, mclk_hz / 1000u, 1);
    l_str(&l, "K LOCK "); l_dec(&l, lock_us, 1); l_str(&l, "US"); log_line(&l);
}

static void do_reclock(unsigned to)
{
    struct rate_result *res = &rr[to];
    k_time_t t0 = port_now();
    (void)cs43198_mute(&dac, 1);
    k_sleep(30u * MS);                           /* soft ramp */
    off_rc = cs43198_output_off(&dac, dac_sleep, &tr);
    stream_stop();
    k_time_t t1 = port_now();
    cur = to;
    (void)cs43198_set_rate(&dac, rates[to].sprate);
    int e = stream_start();
    k_time_t t2 = port_now();
    if (e) {
        struct line l; l_init(&l); l_str(&l, "STREAM START FAILED STEP "); l_dec(&l, (uint32_t)-e, 1); log_line(&l);
        playing = 0;
        return;
    }
    on_rc = cs43198_output_on(&dac, dac_sleep, &tr);
    k_time_t t3 = port_now();
    (void)cs43198_mute(&dac, muted_dac);
    k_time_t t4 = port_now();
    res->ms_stop = (uint16_t)((t1 - t0) / MS);
    res->ms_pll = (uint16_t)(lock_us / 1000u);
    res->ms_start = (uint16_t)((t2 - t1) / MS);
    res->ms_on = (uint16_t)((t3 - t2) / MS);
    res->ms_total = (uint16_t)((t4 - t0) / MS);
    meas_reset();
    meas_fs_x100 = 0;
    log_rate("RATE ");
}

static void line_flip(int k)
{
    const struct ltline *t = &ltl[k];
    uint8_t v;
    lt_active = k;
    int lvl = gpio_read(t->pin);
    lt_level[k] = (uint8_t)lvl;
    gpio_write(t->pin, !lvl);
    k_sleep(1000u * MS);
    lt_ack[k] = cs43198_read(&dac, CS43198_DEVID_AB, &v);
    k_sleep(1000u * MS);
    gpio_write(t->pin, lvl);
    lt_active = -1;
    struct line l;
    l_init(&l); l_str(&l, t->name); l_str(&l, lvl ? " 1->0->1" : " 0->1->0"); l_str(&l, " 2S, DAC ACK ");
    l_err(&l, lt_ack[k]); log_line(&l);
}

static void power_down(void)
{
    (void)cs43198_mute(&dac, 1);
    k_sleep(150u * MS);
    off_rc = cs43198_output_off(&dac, dac_sleep, &tr);
    stream_stop();
    (void)cs43198_power_down_all(&dac);
    /* stock player exit order (audio.md § Mute and pop avoidance) */
    gpio_write(BOARD_PIN_AMP_ENABLE, 0);
    gpio_write(BOARD_PIN_DAC_MUTE, 1);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    gpio_write(BOARD_PIN_DAC_POWER, 0);
    k_sleep(20u * MS);
    uint8_t v;
    int e = cs43198_read(&dac, CS43198_DEVID_AB, &v);
    struct line l;
    l_init(&l); l_str(&l, "POWERED DOWN. PDN_DONE "); l_str(&l, tr.pdn_done ? "YES " : "NO ");
    l_dec(&l, tr.pdn_done_ms, 1); l_str(&l, "MS, DAC NOW "); l_err(&l, e); log_line(&l);
    playing = 0;
    powered_down = 1;
}

static void audio_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    struct line l;

    phase(0x10);
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    audio_lines_stock_on();
    for (int i = 0; i < 5 && id_rc != 1; i++) {
        id_rc = cs43198_identify(&dac, &id);
        if (id_rc != 1) k_sleep(20u * MS);
    }
    l_init(&l); l_str(&l, "DAC ID "); if (id_rc < 0) l_err(&l, id_rc); else { l_hex(&l, id.ab, 2); l_hex(&l, id.cd, 2);
    l_hex(&l, id.e, 2); l_str(&l, " REV "); l_hex(&l, id.rev, 2); } log_line(&l);
    if (id_rc != 1) { log_msg("NO CS43198: STOP"); for (;;) k_sleep(1000u * MS); }

    phase(0x11);
    struct cs43198_play pc = { rates[cur].sprate, 0x02u, 1u, 0x02u, vol_code(), 0x20u };
    setup_rc = cs43198_play_setup(&dac, &pc, dac_sleep, &tr);
    l_init(&l); l_str(&l, "DAC SETUP "); l_str(&l, setup_rc == 0 ? "OK" : setup_rc == 1 ? "NO XTAL READY" : "I2C ERR");
    l_str(&l, " XTAL "); l_dec(&l, tr.xtal_ms, 1); l_str(&l, "MS INT1 "); l_hex(&l, tr.int1_xtal, 2); log_line(&l);
    if (setup_rc < 0) { for (;;) k_sleep(1000u * MS); }

    phase(0x12);
    rk_dmac1_init();
    rk_i2s1_init();
    int e = stream_start();
    if (e) {
        l_init(&l); l_str(&l, "STREAM START FAILED STEP "); l_dec(&l, (uint32_t)-e, 1); log_line(&l);
        for (;;) k_sleep(1000u * MS);
    }
    log_rate("I2S ON ");

    phase(0x13);
    on_rc = cs43198_output_on(&dac, dac_sleep, &tr);
    l_init(&l); l_str(&l, "DAC OUTPUT ON "); if (on_rc) l_err(&l, on_rc); else { l_str(&l, "PDN "); l_hex(&l, tr.pdn_after, 2); }
    log_line(&l);
    k_sleep(500u * MS);
    unmute_lines();
    log_msg("UNMUTED (GPIO0_12 0, GPIO2_1 0, GPIO2_14 0)");
    playing = 1;
    meas_reset();

    phase(0x20);
    uint32_t t_int = now_ms();
    for (;;) {
        if (playing) {
            meas_poll();
            if (rk_i2s1_status() & 2u) { underruns++; rk_i2s1_clear_underrun(); }
            fifo_now = (uint8_t)rk_i2s1_fifo_level();
            if (!rk_dma_busy(DMA_CH)) {
                ring_restarts++;
                playing = 0;
                log_msg("DMA RING STOPPED");
            }
        }
        if (now_ms() - t_int >= 500u && !powered_down) {
            uint8_t v;
            if (cs43198_read(&dac, CS43198_INT_STATUS2, &v) == 0)
                int2_acc |= v;
            else
                dac_errs++;
            t_int = now_ms();
            if (playing && meas_fs_x100)
                rr[cur].fs_x100 = meas_fs_x100, rr[cur].done = 1;
        }
        if (cmd_rate >= 0 && !powered_down) {
            unsigned to = (unsigned)cmd_rate;
            cmd_rate = -1;
            phase(0x30u + to);
            do_reclock(to);
            phase(0x20);
            playing = rk_dma_busy(DMA_CH);
        }
        if (cmd_mute >= 0 && !powered_down) {
            muted_dac = cmd_mute;
            cmd_mute = -1;
            (void)cs43198_mute(&dac, muted_dac);
            log_msg(muted_dac ? "DAC MUTE ON" : "DAC MUTE OFF");
        }
        if (cmd_line >= 0 && !powered_down) {
            int k = cmd_line;
            cmd_line = -1;
            phase(0x40u + (uint32_t)k);
            line_flip(k);
            phase(0x20);
        }
        if (cmd_off && !powered_down) {
            cmd_off = 0;
            phase(0x50);
            power_down();
        }
        int32_t w = input_wheel_take();
        if (w && !powered_down) {
            int v = vol_db - (int)w;             /* + = louder = fewer dB of attenuation */
            if (v < 20) v = 20;
            if (v > 80) v = 80;
            if (v != vol_db) { vol_db = v; (void)cs43198_set_volume(&dac, vol_code()); }
        }
        k_sleep(2u * MS);
    }
}

/* ---- drawing ---------------------------------------------------------------------------------- */
#define CORNER_R 62
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int inset(int y)
{
    int d = y < PANEL_H / 2 ? y : PANEL_H - 1 - (y + 7);
    if (d >= CORNER_R) return 1;
    int dy = CORNER_R - d;
    return CORNER_R - isqrt(CORNER_R * CORNER_R - dy * dy) + 1;
}
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    int x = inset(row_y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH) l->s[max] = 0;
    con_text(x, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
}
static void row_s(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg); }

#define NPAGES 3
static int page;

static void l_fs(struct line *l, uint32_t x100) { l_dec(l, x100 / 100u, 1); l_str(l, "."); l_dec(l, (x100 % 100u) / 10u, 1); }
static void l_ppm(struct line *l, uint32_t x100, uint32_t fs)
{
    uint64_t a = (uint64_t)fs * 100u;
    int neg = x100 < a;
    uint64_t d = (neg ? a - x100 : x100 - a) * 10000u / fs;                     /* ppm */
    l_str(l, neg ? "-" : "+"); l_dec(l, (uint32_t)d, 1); l_str(l, " PPM");
}

static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M7B FIRST SOUND  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/3");
    row(&l, YELLOW);
    const struct rk_i2c_stats *s = rk_i2c_stats(DAC_BUS);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " I2C "); l_dec(&l, s->xfers, 1); l_str(&l, "/");
    l_dec(&l, s->naks, 1); l_str(&l, "N/"); l_dec(&l, s->timeouts, 1); l_str(&l, "T");
    row(&l, s->timeouts ? RED : GREEN);

    if (page == 0) {
        const struct rate *r = &rates[cur];
        l_init(&l); l_str(&l, powered_down ? "POWERED DOWN" : playing ? "PLAYING " : "STOPPED ");
        if (!powered_down) { l_dec(&l, r->fs, 1); l_str(&l, " HZ, TONE "); l_c(&l, r->fs * 100u / r->period); l_str(&l, " HZ"); }
        row(&l, playing ? GREEN : RED);
        l_init(&l); l_str(&l, "VOLUME -"); l_dec(&l, (uint32_t)vol_db, 1); l_str(&l, " DB, TONE -6 DBFS, GAIN 1.41V");
        l_str(&l, muted_dac ? " MUTED" : ""); row(&l, WHITE);
        l_init(&l); l_str(&l, "MEASURED ");
        if (meas_fs_x100) { l_fs(&l, meas_fs_x100); l_str(&l, " HZ  "); l_ppm(&l, meas_fs_x100, r->fs); }
        else l_str(&l, "(AFTER 4 S)");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "MCLK "); l_dec(&l, mclk_hz, 1); l_str(&l, " PLL LOCK "); l_dec(&l, lock_us, 1); l_str(&l, "US");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "CKR "); l_hex(&l, rk_i2s1_ckr(), 8); l_str(&l, " TXCR "); l_hex(&l, rk_i2s1_txcr(), 4);
        l_str(&l, " FIFO "); l_dec(&l, fifo_now, 1); row(&l, WHITE);
        l_init(&l); l_str(&l, "UNDERRUNS "); l_dec(&l, underruns, 1); l_str(&l, " RING STOPS "); l_dec(&l, ring_restarts, 1);
        l_str(&l, " DMA "); l_dec(&l, (uint32_t)dma_rc, 1); row(&l, underruns || ring_restarts ? RED : WHITE);
        l_init(&l); l_str(&l, "DAC ASP ERR BITS "); l_hex(&l, int2_acc, 2);
        if (int2_acc & CS43198_INT2_ASP_NOLRCK) l_str(&l, " NOLRCK");
        if (int2_acc & CS43198_INT2_ASP_EARLY) l_str(&l, " EARLY");
        if (int2_acc & CS43198_INT2_ASP_LATE) l_str(&l, " LATE");
        if (int2_acc & CS43198_INT2_ASP_ERROR) l_str(&l, " ERR");
        if (int2_acc & CS43198_INT2_ASP_OVFL) l_str(&l, " OVFL");
        row(&l, int2_acc ? YELLOW : WHITE);
        l_init(&l); l_str(&l, "XTAL "); l_str(&l, tr.xtal_ok ? "READY " : "NOT READY "); l_dec(&l, tr.xtal_ms, 1);
        l_str(&l, "MS  PDN "); l_hex(&l, tr.pdn_after, 2); l_str(&l, " DAC ERRS "); l_dec(&l, dac_errs, 1); row(&l, WHITE);
        row_s("UP/DOWN RATE  WHEEL VOL  B MUTE  A LINE TEST", GREY);
        row_s("PLAY LONG: POWER DOWN   LEFT/RIGHT: PAGE", GREY);
        row_s("HEADPHONES ON THE PLUG, NOT ON THE HEAD", RED);
    } else if (page == 1) {
        row_s("LOG:", CYAN);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    } else {
        row_s("RATE (HZ)  MEASURED (HZ)  ERROR", CYAN);
        for (unsigned i = 0; i < NRATES; i++) {
            const struct rate_result *x = &rr[i];
            l_init(&l); l_dec(&l, rates[i].fs, 1); while (l.n < 7) l_str(&l, " "); l_str(&l, i == cur ? "* " : "  ");
            while (l.n < 11) l_str(&l, " ");
            if (x->done) { l_fs(&l, x->fs_x100); l_str(&l, " "); l_ppm(&l, x->fs_x100, rates[i].fs); }
            else l_str(&l, "-");
            row(&l, x->done ? WHITE : GREY);
            if (x->ms_total) {
                l_init(&l); l_str(&l, "  STOP "); l_dec(&l, x->ms_stop, 1); l_str(&l, " PLL "); l_dec(&l, x->ms_pll, 1);
                l_str(&l, " START "); l_dec(&l, x->ms_start, 1); l_str(&l, " ON "); l_dec(&l, x->ms_on, 1);
                l_str(&l, " = "); l_dec(&l, x->ms_total, 1); l_str(&l, " MS"); row(&l, GREY);
            }
        }
        row_s("LINE TEST (2 S FLIPPED, DAC ACK DURING):", CYAN);
        for (int k = 0; k < 4; k++) {
            l_init(&l); l_str(&l, ltl[k].name); l_str(&l, " ");
            if (lt_active == k) l_str(&l, "FLIPPED NOW");
            else if (lt_ack[k] == 99) l_str(&l, "-");
            else { l_str(&l, lt_level[k] ? "1->0 " : "0->1 "); l_str(&l, "ACK "); l_err(&l, lt_ack[k]); }
            row(&l, lt_active == k ? YELLOW : WHITE);
        }
    }
}

static struct k_task t_audio, t_ui;

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t last = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        int force = 0;
        while (input_get(&e)) {
            if (e.type == INPUT_LONG && e.key == KEY_START) { cmd_off = 1; continue; }
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_RIGHT) page = (page + 1) % NPAGES;
            if (e.key == KEY_LEFT) page = (page + NPAGES - 1) % NPAGES;
            if (!playing) continue;
            if (e.key == KEY_UP && cmd_rate < 0) cmd_rate = (int)((cur + 1u) % NRATES);
            if (e.key == KEY_DOWN && cmd_rate < 0) cmd_rate = (int)((cur + NRATES - 1u) % NRATES);
            if (e.key == KEY_B && cmd_mute < 0) cmd_mute = !muted_dac;
            if (e.key == KEY_A && cmd_line < 0 && lt_active < 0) { cmd_line = lt_next; lt_next = (lt_next + 1) % 4; }
        }
        uint32_t t = now_ms();
        if (force || t - last >= 500u) {
            draw_page();
            last = t;
        }
    }
}

/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_audio[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def audio_def = { "audio", audio_entry, 0, s_audio, 1024, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
}

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();

    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);

    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    /* audio lines GPIO2_1, GPIO2_2, GPIO2_14, GPIO1_4 and GPIO0_12 as GPIO; driven only by the audio task */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    k_init();
    k_task_create(&t_audio, &audio_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);

    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return;
    record(0x20u | (ipsr & 15u));
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    record(0x30u | ((ipsr - 16u) & 15u));
    cpu_system_reset();
}
