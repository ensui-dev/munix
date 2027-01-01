/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T24: the output goes silent for 4-5 s when USB power arrives, laptop or charger, while playback runs on. Which line
 * does it? A quiet sine as M7b (same start, 44.1 kHz, -40 dB); then, with the cable out, A picks what is driven:
 *
 *  1 AS PLAYER     GPIO0_14 as the loader left it, GPIO1_0 = I2S1 CLK output
 *  2 0_14 HIGH     GPIO0_14 output 1, as stock from its boot on (USB lines to the RKNanoD)
 *  3 1_0 HIGH      GPIO1_0 as GPIO, output 1, as stock while it charges
 *  4 BOTH HIGH     2 and 3, stock's state while it charges
 *
 * Plug the cable in, press B when the tone is back (or at once when it never stopped): the time since VBUS is kept
 * per setting. For 8 s after VBUS the log takes every GPIO input that changes and the DAC's interrupt bits.
 * Wheel = volume (-80 .. -20 dB), Left / Right = page.
 *
 * GPIO0_14 and GPIO1_0 are on the board's never-touch list. This test drives them only to the level stock drives:
 * 1, never 0 (0 on GPIO0_14 would move the USB lines away from the loader). No flash access. A restart undoes all.
 * Listening: headphones on the plug, NOT on the head.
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
#define PERSIST_MAGIC 0x54323431u                /* "T241" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_T24_PERSIST_BASE;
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

#define LOG_N 22u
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
static int id_rc = 99, setup_rc = 99, on_rc = 99;
static volatile unsigned cur = 1;                /* index into rates[] */
static volatile int playing, muted_dac, vol_db = 40, powered_down;
static volatile uint32_t mclk_hz, lock_us;
static volatile uint32_t meas_fs_x100;           /* measured frame rate, 1/100 Hz */
static volatile uint32_t frames_total, underruns, int2_acc, dac_errs, ring_restarts;
static volatile uint8_t fifo_now;
static volatile int dma_rc = 99;
struct rate_result { uint32_t fs_x100; uint16_t ms_stop, ms_pll, ms_start, ms_on, ms_total; uint8_t done; };

/* the settings under test */
#define PIN_USB_SWITCH GPIO_PIN(0, 14)
#define PIN_I2S_CLK    GPIO_PIN(1, 0)
#define NMODES 4
static const char *const mode_name[NMODES] = { "1 AS PLAYER", "2 0_14 HIGH", "3 1_0 HIGH ", "4 BOTH HIGH" };
struct mode_result { uint8_t plugs, marks; uint16_t ms[3]; uint8_t int1, int2, nak; };
static struct mode_result mr[NMODES];
static volatile int mode, vbus_now, watching;
static volatile uint32_t vbus_ms;
static uint32_t sw_mux0, sw_ddr0, sw_dr0, sw_in0;     /* GPIO0_14 as the loader left it */

static void set_mode(int m)
{
    uint32_t b = 1u << 14;
    if (m & 1) {                                 /* 2, 4 */
        gpio_set_output(PIN_USB_SWITCH, 1);
        GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x3000u, 0u);
    } else {                                     /* never drives 0: back to the loader's state */
        GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x3000u, sw_mux0);
        if (!sw_ddr0) REG32(RK_GPIO0_BASE + GPIO_DDR) &= ~b;
        if (!sw_dr0) REG32(RK_GPIO0_BASE + GPIO_DR) &= ~b;
    }
    if (m & 2) {                                 /* 3, 4 */
        gpio_set_output(PIN_I2S_CLK, 1);
        GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0003u, 0u);
    } else {
        GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0003u, 1u);
        gpio_set_input(PIN_I2S_CLK);
    }
    mode = m;
}

/* commands from the UI task */
static volatile int cmd_mode = -1, cmd_mark;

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

/* every 2 ms: VBUS, and for 8 s after it each GPIO input that changes (pins that toggle before it are left out) */
#define WATCH_MS 8000u
static uint32_t in_last[3], in_busy[3];
static uint32_t busy_t0;
static uint8_t pin_logs;
static void watch_poll(void)
{
    static const uintptr_t base[3] = { RK_GPIO0_BASE, RK_GPIO1_BASE, RK_GPIO2_BASE };
    uint32_t t = now_ms();
    struct line l;
    int v = (int)((GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u);
    int rose = v && !vbus_now;
    if (rose) {
        vbus_ms = t;
        watching = 1;
        pin_logs = 0;
        mr[mode].plugs++;
        l_init(&l); l_str(&l, "VBUS ON, "); l_str(&l, mode_name[mode]); log_line(&l);
    }
    if (!v && vbus_now) { watching = 0; busy_t0 = t; log_msg("VBUS OFF"); }
    vbus_now = v;
    if (watching && t - vbus_ms > WATCH_MS) { watching = 0; log_msg("8 S OVER"); }
    if (!v && t - busy_t0 >= 3000u) {            /* the last 3 s only: a wheel turn does not hide its pins for good */
        busy_t0 = t;
        for (int b = 0; b < 3; b++) in_busy[b] = 0;
    }
    for (int b = 0; b < 3; b++) {
        uint32_t in = REG32(base[b] + GPIO_EXT_PORT), ch = in ^ in_last[b];
        in_last[b] = in;
        if (!v) { in_busy[b] |= ch; continue; }
        ch &= ~in_busy[b];
        if (b == 1) ch &= ~0xFu;                 /* I2S1A */
        for (unsigned n = 0; watching && ch && n < 32u; n++) {
            if (!(ch >> n & 1u)) continue;
            ch &= ~(1u << n);
            if (pin_logs >= 12u) continue;
            pin_logs++;
            l_init(&l); l_str(&l, "+"); l_dec(&l, t - vbus_ms, 1); l_str(&l, "MS GPIO"); l_dec(&l, (uint32_t)b, 1);
            l_str(&l, "_"); l_dec(&l, n, 1); l_str(&l, in >> n & 1u ? " = 1" : " = 0"); log_line(&l);
        }
    }
}

static void mark(void)
{
    struct mode_result *r = &mr[mode];
    struct line l;
    if (!vbus_now) { log_msg("B WITHOUT VBUS: NOT COUNTED"); return; }
    uint32_t d = now_ms() - vbus_ms;
    if (d > 60000u) d = 60000u;
    r->ms[r->marks % 3u] = (uint16_t)d;
    r->marks++;
    l_init(&l); l_str(&l, "TONE BACK AFTER "); l_dec(&l, d, 1); l_str(&l, " MS"); log_line(&l);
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
    log_msg("TONE ON");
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
        watch_poll();
        if (now_ms() - t_int >= (watching ? 50u : 500u)) {
            uint8_t v1 = 0, v2 = 0;
            int e = cs43198_read(&dac, CS43198_INT_STATUS1, &v1);
            if (!e) e = cs43198_read(&dac, CS43198_INT_STATUS2, &v2);
            if (e) dac_errs++;
            int2_acc |= v2;
            if (watching) {
                struct mode_result *r = &mr[mode];
                uint8_t n1 = (uint8_t)(v1 & ~r->int1), n2 = (uint8_t)(v2 & ~r->int2);
                if (e && r->nak < 255u) r->nak++;
                r->int1 |= v1; r->int2 |= v2;
                if (n1 || n2 || (e && r->nak == 1u)) {
                    l_init(&l); l_str(&l, "+"); l_dec(&l, now_ms() - vbus_ms, 1); l_str(&l, "MS DAC INT ");
                    l_hex(&l, v1, 2); l_str(&l, " "); l_hex(&l, v2, 2); l_str(&l, " "); l_err(&l, e); log_line(&l);
                }
            }
            t_int = now_ms();
        }
        if (cmd_mark) { cmd_mark = 0; mark(); }
        if (cmd_mode >= 0) {
            int m = cmd_mode;
            cmd_mode = -1;
            if (vbus_now) log_msg("CABLE OUT FIRST, THEN A");
            else {
                phase(0x40u + (uint32_t)m);
                set_mode(m);
                l_init(&l); l_str(&l, "SETTING "); l_str(&l, mode_name[m]); log_line(&l);
            }
        }
        int32_t w = input_wheel_take();
        if (w) {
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

#define NPAGES 2
static int page;

static void l_fs(struct line *l, uint32_t x100) { l_dec(l, x100 / 100u, 1); l_str(l, "."); l_dec(l, (x100 % 100u) / 10u, 1); }
static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "T24 USB POWER AND SOUND  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/2");
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); row(&l, GREEN);
    if (page == 1) {
        row_s("LOG:", CYAN);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
        return;
    }
    l_init(&l); l_str(&l, playing ? "TONE ON, VOLUME -" : "TONE STOPPED, VOLUME -"); l_dec(&l, (uint32_t)vol_db, 1);
    l_str(&l, " DB, RATE "); l_fs(&l, meas_fs_x100); row(&l, playing ? GREEN : RED);
    l_init(&l); l_str(&l, "SETTING "); l_str(&l, mode_name[mode]); row(&l, YELLOW);
    l_init(&l); l_str(&l, vbus_now ? "CABLE IN, SECONDS " : "CABLE OUT");
    if (vbus_now) l_dec(&l, (now_ms() - vbus_ms) / 1000u, 1);
    row(&l, vbus_now ? GREEN : WHITE);
    l_init(&l); l_str(&l, "LOADER LEFT 0_14: MUX "); l_dec(&l, sw_mux0 >> 12, 1); l_str(&l, " OUT "); l_dec(&l, sw_ddr0, 1);
    l_str(&l, " DR "); l_dec(&l, sw_dr0, 1); l_str(&l, " IN "); l_dec(&l, sw_in0, 1); row(&l, WHITE);
    l_init(&l); l_str(&l, "UNDERRUNS "); l_dec(&l, underruns, 1); l_str(&l, " RING STOPS "); l_dec(&l, ring_restarts, 1);
    l_str(&l, " DAC ERRS "); l_dec(&l, dac_errs, 1); row(&l, underruns || ring_restarts || dac_errs ? RED : WHITE);
    row_s("SETTING     PLUGS  TONE BACK AFTER (MS)", CYAN);
    for (int k = 0; k < NMODES; k++) {
        const struct mode_result *r = &mr[k];
        l_init(&l); l_str(&l, mode_name[k]); l_str(&l, "  "); l_dec(&l, r->plugs, 1); l_str(&l, "   ");
        for (unsigned i = 0; i < 3u && i < r->marks; i++) { l_str(&l, " "); l_dec(&l, r->ms[i], 1); }
        row(&l, k == mode ? YELLOW : WHITE);
        l_init(&l); l_str(&l, "   DAC INT "); l_hex(&l, r->int1, 2); l_str(&l, " "); l_hex(&l, r->int2, 2);
        l_str(&l, " NAK "); l_dec(&l, r->nak, 1); row(&l, GREY);
    }
    row_s("A: NEXT SETTING (CABLE OUT)  WHEEL: VOLUME", GREY);
    row_s("B: THE TONE IS BACK   LEFT/RIGHT: PAGE", GREY);
    row_s("HEADPHONES ON THE PLUG, NOT ON THE HEAD", RED);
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
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_RIGHT) page = (page + 1) % NPAGES;
            if (e.key == KEY_LEFT) page = (page + NPAGES - 1) % NPAGES;
            if (!playing) continue;
            if (e.key == KEY_B) cmd_mark = 1;
            if (e.key == KEY_A && cmd_mode < 0) cmd_mode = (mode + 1) % NMODES;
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

    sw_mux0 = GRF_REG(GRF_IOMUX(0, 1)) & 0x3000u;
    sw_ddr0 = REG32(RK_GPIO0_BASE + GPIO_DDR) >> 14 & 1u;
    sw_dr0 = REG32(RK_GPIO0_BASE + GPIO_DR) >> 14 & 1u;
    sw_in0 = REG32(RK_GPIO0_BASE + GPIO_EXT_PORT) >> 14 & 1u;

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
