/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T36: sound over Bluetooth. A quiet sine runs through the DAC all the time (start as T24), and the talk with the
 * Bluetooth module is T27's. Questions: does a connected speaker play the DAC's tone, only after "the music runs"
 * (CY0 14)? Does the wired output play at the same time? Which output line, switched off, silences which of the two?
 * How does the DAC's volume come through, and do left and right both arrive?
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
#include "munix/rk_uart.h"
#include "munix/bt.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_UART  2u
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 100000u
#define DMA_CH 5u                                /* the channel stock uses for I2S1 TX */
#define FS 44100u
#define FS_SPRATE 1u
#define PERIOD 40u                               /* frames per tone period: 1102.5 Hz */
#define VOL_FIRST 24                             /* dB of attenuation */
#define VOL_LOUD 10
#define VOL_QUIET 80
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
static void l_hex2(struct line *l, uint32_t v) { const char *h = "0123456789ABCDEF"; char b[3] = { h[(v >> 4) & 15], h[v & 15], 0 }; l_str(l, b); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }

static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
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

/* ---- the tone --------------------------------------------------------------------- */
#define RING_FRAMES 1920u
#define RING_BLOCKS 4u
static uint32_t ring[RING_FRAMES * 2u] __attribute__((aligned(32)));
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));

static void fill_ring(unsigned sides)            /* bit 0 left, bit 1 right */
{
    uint32_t step = 0xFFFFFFFFu / PERIOD + 1u;
    for (uint32_t i = 0; i < RING_FRAMES; i++) {
        uint32_t w = (uint32_t)(sin_q31(step * (i % PERIOD)) >> 1) & 0xFFFFFF00u;   /* -6 dBFS, 24 bits, MSB-aligned */
        ring[2u * i] = sides & 1u ? w : 0u;
        ring[2u * i + 1u] = sides & 2u ? w : 0u;
    }
    cpu_dsb();
}

static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static volatile int playing, vol_db = VOL_FIRST, failed;          /* failed: the step that did not work */
static volatile uint32_t underruns, ring_stops, dac_errs;

/* what the audio task is asked for (by the UI task) */
#define NLINES 4
static const char *const lines_name[NLINES] = { "1 ALL ON", "2 AMP OFF", "3 GPIO2_1 HIGH", "4 GPIO2_14 HIGH" };
static const char *const side_name[4] = { "", "LEFT", "RIGHT", "BOTH" };
static volatile int want_lines = 2;              /* the headphones silent (measured) */
static volatile unsigned want_side = 3;

static void set_lines(int m)
{
    gpio_write(BOARD_PIN_AMP_ENABLE, m != 1);
    gpio_write(BOARD_PIN_DAC_MUTE, m == 2);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, m == 3);
}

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

static int stream_start(void)
{
    uint32_t lu = 0, mclk = rk_clk_audio_set(FS, &lu);
    if (!mclk) return -1;
    struct rk_i2s_fmt f = { 32u, mclk / (64u * FS), 64u };
    if (rk_i2s1_config(&f)) return -2;
    fill_ring(3);
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 };
    rk_i2s1_dma(1, 16u);                         /* request line on first: the ring fills the FIFO, then waits */
    if (rk_dma_m2p_ring(DMA_CH, &p, ring, RING_FRAMES * 2u, lli, RING_BLOCKS)) return -3;
    k_sleep(20u * MS);
    rk_i2s1_clear_underrun();
    rk_i2s1_start();
    return 0;
}

static void __attribute__((noreturn)) stop(int step) { failed = step; for (;;) k_sleep(1000u * MS); }

static void audio_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    audio_lines_stock_on();
    int rc = 0;
    for (int i = 0; i < 5 && rc != 1; i++) {
        rc = cs43198_identify(&dac, &id);
        if (rc != 1) k_sleep(20u * MS);
    }
    if (rc != 1) stop(1);
    struct cs43198_play pc = { FS_SPRATE, 0x02u, 1u, 0x02u, vol_code(), 0x20u };
    if (cs43198_play_setup(&dac, &pc, dac_sleep, &tr)) stop(2);
    rk_dmac1_init();
    rk_i2s1_init();
    if (stream_start()) stop(3);
    if (cs43198_output_on(&dac, dac_sleep, &tr)) stop(4);
    k_sleep(500u * MS);
    unmute_lines();
    playing = 1;
    int lines = 0;
    unsigned side = 3;
    for (;;) {
        if (rk_i2s1_status() & 2u) { underruns++; rk_i2s1_clear_underrun(); }
        if (playing && !rk_dma_busy(DMA_CH)) { ring_stops++; playing = 0; }
        if (lines != want_lines) { lines = want_lines; set_lines(lines); }
        if (side != want_side) { side = want_side; fill_ring(side); }
        int32_t w = input_wheel_take();
        if (w) {
            int v = vol_db - 2 * (int)w;         /* 2 dB per click, + = louder */
            if (v < VOL_LOUD) v = VOL_LOUD;
            if (v > VOL_QUIET) v = VOL_QUIET;
            if (v != vol_db) { vol_db = v; if (cs43198_set_volume(&dac, vol_code())) dac_errs++; }
        }
        k_sleep(2u * MS);
    }
}

/* ---- the Bluetooth module (as T27) ------------------------------------------------ */
#define NLOG 6
struct rec { uint32_t ms; uint8_t n, tx, b[12]; };           /* the first 12 bytes; n: all of them */
static struct rec logs[NLOG];
static uint32_t nlog, bauds, keys[4];
static struct bt bt;
static int sel, dirty = 1;
static struct k_task t_audio, t_ui;

static void rec(const uint8_t *b, uint32_t n, int tx)
{
    struct rec *r = &logs[nlog++ % NLOG];
    r->ms = now_ms(); r->n = (uint8_t)n; r->tx = (uint8_t)tx;
    for (uint32_t i = 0; i < 12u; i++) r->b[i] = i < n ? b[i] : 0;
    dirty = 1;
}
static void power(int on)
{
    if (on) {
        bauds = rk_uart1_on(115200u, &t_ui, BIT_UART);
        gpio_set_output(BOARD_PIN_BT_POWER, BOARD_BT_POWER_ACTIVE_HIGH);
        return;
    }
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_CONSOLE_TX, 0);                 /* all three low: nothing driven into it while it is off */
    gpio_set_output(BOARD_PIN_BT_UART_RX, 0);
    rk_uart1_off();
}
static void send(const uint8_t *b, uint32_t n) { (void)rk_uart1_send(b, n); rec(b, n, 1); }
static void changed(void) { dirty = 1; }
static void key(unsigned k)
{
    keys[k == BT_K_PAUSE ? BT_K_PLAY : k & 3u]++;
    if (k == BT_K_PLAY || k == BT_K_PAUSE) bt_playing(&bt, k == BT_K_PLAY);
    dirty = 1;
}
static const struct bt_ops ops = { power, send, changed, key, rk_uart1_again };

/* ---- the lab: how many commands late the module is, what makes it so, what ends it. Past bt.c, with the module connected
   and resting. "CY000" can be told from a poll by its answer: so many polls until "CYOK" comes = so many late */
#define NLAB 11
static const char *const lab_name[NLAB] = { "FRESH", "2 AT ONCE", "2, 20 MS APART", "2, 60 MS APART", "2, 150 MS APART",
    "10 S OF SILENCE", "A NUL", "CR LF", "A SPLIT FRAME", "KEY + POLL AT ONCE", "KEY + POLL 0.6 S ON" };
static uint8_t lab_late[NLAB];                                /* 99: no "CYOK" in 12 polls, 98: no answer at all, 97: no key */
static unsigned lab_n, lab_on;
static void draw(void);
static int has(const uint8_t *b, uint32_t n, const char *s, uint32_t m)
{
    for (uint32_t i = 0, k; i + m <= n; i++) {
        for (k = 0; k < m && b[i + k] == (uint8_t)s[k]; k++) { }
        if (k == m) return 1;
    }
    return 0;
}
/* what comes in ms: 1 "CYOK", 2 a play or pause key (and back at once), 4 anything */
static unsigned hear(uint32_t ms, int key_ends)
{
    unsigned r = 0;
    for (uint32_t t0 = now_ms(); now_ms() - t0 < ms;) {
        uint32_t got;
        uint8_t b[BT_BURST];
        (void)k_wait(BIT_UART, rk_uart1_pending() ? 2u * MS : 10u * MS, &got);
        uint32_t n = rk_uart1_burst(b, sizeof b, 4000u);
        if (!n) continue;
        rec(b, n, 0);
        r |= 4u;
        if (has(b, n, "CYOK", 4)) r |= 1u;
        if (has(b, n, "CPOK", 4) || has(b, n, "CCOK", 4)) { r |= 2u; if (key_ends) return r; }
    }
    return r;
}
static const uint8_t f_poll[10] = "CQ00\0CQ00", f_rest[5] = "CY0\0";
static unsigned late(void)
{
    unsigned any = 0;
    for (unsigned n = 0; n <= 12u; n++) {
        send(n ? f_poll : f_rest, 5);
        unsigned r = hear(400, 0);
        any |= r;
        if (r & 1u) return n;
    }
    return any ? 99u : 98u;
}
static void lab(void)
{
    static const uint8_t apart[5] = { 0, 0, 20, 60, 150 };
    lab_on = 1;
    for (lab_n = 0; lab_n < NLAB; lab_n++) {
        int no_key = 0;
        draw();
        if (lab_n == 1u) send(f_poll, 10);
        else if (lab_n >= 2u && lab_n <= 4u) { send(f_poll, 5); (void)hear(apart[lab_n], 0); send(f_poll, 5); }
        else if (lab_n == 5u) (void)hear(10000, 0);
        else if (lab_n == 6u) send((const uint8_t *)"\0", 1);
        else if (lab_n == 7u) send((const uint8_t *)"\r\n", 2);
        else if (lab_n == 8u) { send(f_poll, 2); (void)hear(30, 0); send(f_poll + 2, 3); }
        else if (lab_n >= 9u) {
            no_key = !(hear(30000, 1) & 2u);
            if (lab_n == 10u) (void)hear(600, 0);
            send(f_poll, 5);
        }
        (void)hear(600, 0);
        lab_late[lab_n] = no_key ? 97u : (uint8_t)late();
    }
    lab_on = 0;
    bt_off(&bt);                                              /* what it left queued goes with the power */
}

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
    row_y += 10;
}
static void l_txt(struct line *l, const char *s) { for (; *s; s++) l_str(l, (char[2]){ *s >= 32 && *s < 127 ? *s : '.', 0 }); }

static void draw(void)
{
    static const char *const st[] = { "OFF", "RESET", "STARTING", "READY", "SEARCHING", "CONNECTING", "CONNECTED", "LEAVING" };
    static const char *const why[] = { "", "NO ANSWER", "SEARCH FAILED", "CONNECT FAILED", "TIMED OUT", "LOST" };
    struct line l;
    row_y = 6;
    l_init(&l); l_str(&l, "T36 SOUND OVER BLUETOOTH"); row(&l, YELLOW);
    l_init(&l); l_str(&l, st[bt.state]); l_str(&l, "  "); l_str(&l, why[bt.fail]);
    if (bt.state == BT_CONNECTING || bt.state == BT_CONNECTED) l_txt(&l, bt.dev.name);
    row(&l, bt.fail ? RED : bt.state == BT_CONNECTED ? GREEN : CYAN);
    l_init(&l); l_str(&l, bt.playing ? "WANTED: MUSIC RUNS" : "WANTED: MUSIC RESTS");
    if (bt.state == BT_CONNECTED) { l_str(&l, bt.sure && bt.said == bt.playing ? "  DONE, LATE " : "  NOT YET, LATE "); l_dec(&l, bt.sure ? bt.lag : bt.pushes, 0); }
    row(&l, bt.playing ? GREEN : WHITE);
    l_init(&l);
    if (failed) { l_str(&l, "NO TONE, STEP "); l_dec(&l, (uint32_t)failed, 0); }
    else { l_str(&l, playing ? "TONE ON  VOLUME -" : "TONE OFF  VOLUME -"); l_dec(&l, (uint32_t)vol_db, 0); l_str(&l, " DB  SIDE "); l_str(&l, side_name[want_side & 3u]); }
    row(&l, playing ? GREEN : RED);
    l_init(&l); l_str(&l, "OUTPUT "); l_str(&l, lines_name[want_lines]); if (bt.deaf) l_str(&l, "  DEAF"); row(&l, bt.deaf ? RED : YELLOW);
    const struct rk_uart_stats *u = rk_uart1_stats();
    l_init(&l); l_str(&l, "LOST "); l_dec(&l, u->lost, 0); l_str(&l, " ERR "); l_dec(&l, u->errors, 0); l_str(&l, " ODD "); l_dec(&l, bt.bad, 0);
    l_str(&l, " KEYS "); l_dec(&l, keys[1], 0); l_str(&l, " "); l_dec(&l, keys[2], 0); l_str(&l, " "); l_dec(&l, keys[3], 0); row(&l, GREY);
    l_init(&l); l_str(&l, "UART AGAIN "); l_dec(&l, u->again, 0); l_str(&l, "  WAS "); l_hex2(&l, u->ier); l_hex2(&l, u->iir);
    l_hex2(&l, u->lsr); l_hex2(&l, u->usr); l_str(&l, " "); l_dec(&l, u->waiting, 0); row(&l, u->again ? YELLOW : GREY);
    l_init(&l); l_str(&l, "UNDERRUNS "); l_dec(&l, underruns, 0); l_str(&l, " STOPS "); l_dec(&l, ring_stops, 0); l_str(&l, " DAC ERRS ");
    l_dec(&l, dac_errs, 0); row(&l, underruns || ring_stops || dac_errs ? RED : GREY);
    row_y += 3;
    if (lab_n) {
        for (unsigned i = 0; i < NLAB; i++) {
            l_init(&l);
            l_str(&l, lab_name[i]);
            l_str(&l, ": ");
            if (i < lab_n) {
                if (lab_late[i] < 97u) { l_dec(&l, lab_late[i], 0); l_str(&l, " LATE"); }
                else l_str(&l, lab_late[i] == 97u ? "NO KEY CAME" : lab_late[i] == 98u ? "SILENT" : "NEVER");
            } else if (i == lab_n && lab_on) l_str(&l, i >= 9u ? "PRESS PLAY ON THE SPEAKER" : "...");
            row(&l, i == lab_n && lab_on ? YELLOW : i < lab_n ? WHITE : GREY);
            if (i == 5u) row_y += 3;                          /* (the lines where the log has its own) */
        }
        l_init(&l); l_str(&l, lab_on ? "WAIT" : "DONE: TAKE A PHOTO.  A: ON AGAIN"); row(&l, lab_on ? YELLOW : GREEN);
        l_init(&l); row(&l, GREY);
        l_init(&l); row(&l, GREY);
        return;
    }
    for (int i = 0; i < (int)BT_FOUND_MAX; i++) {
        l_init(&l);
        if (i < bt.nfound) { l_str(&l, i == sel ? "> " : "  "); l_txt(&l, bt.found[i].name[0] ? bt.found[i].name : "(NO NAME)"); }
        row(&l, i == sel ? CYAN : WHITE);
    }
    row_y += 3;
    for (uint32_t i = 0; i < NLOG; i++) {
        l_init(&l);
        if (i < nlog) {
            const struct rec *r = &logs[(nlog - 1u - i) % NLOG];
            uint32_t n = r->n < 10u ? r->n : 10u;
            l_dec(&l, r->ms % 1000000u, 6); l_str(&l, r->tx ? " > " : " < ");
            for (uint32_t k = 0; k < n; k++) l_hex2(&l, r->b[k]);
            l_str(&l, " ");
            for (uint32_t k = 0; k < n; k++) l_str(&l, (char[2]){ r->b[k] >= 32 && r->b[k] < 127 ? (char)r->b[k] : '.', 0 });
            if (r->n > n) { l_str(&l, " +"); l_dec(&l, r->n - n, 0); }
            row(&l, r->tx ? GREY : WHITE);
        } else row(&l, WHITE);
    }
    l_init(&l); l_str(&l, "A CONNECT/CHECK  PLAY RUNS/RESTS  WHEEL VOLUME"); row(&l, GREY);
    l_init(&l); l_str(&l, "UP/DOWN OUTPUT  L/R SIDE  B LEAVE"); row(&l, GREY);
}

static void pressed(unsigned k)
{
    uint32_t now = now_ms();
    if (bt.state == BT_CONNECTED || bt.state == BT_OFF) {      /* else UP / DOWN choose a device */
        if (k == KEY_UP) want_lines = (want_lines + NLINES - 1) % NLINES;
        if (k == KEY_DOWN) want_lines = (want_lines + 1) % NLINES;
    } else {
        if (k == KEY_UP && sel) sel--;
        if (k == KEY_DOWN && sel + 1 < bt.nfound) sel++;
    }
    if (k == KEY_LEFT) want_side = want_side == 1u ? 3u : 1u;
    if (k == KEY_RIGHT) want_side = want_side == 2u ? 3u : 2u;
    if (k == KEY_SELECT) bt_off(&bt);
    if (k == KEY_START) bt_playing(&bt, !bt.playing);
    if (k == KEY_B && bt_scan_stop(&bt, now)) (void)bt_disconnect(&bt, now);
    if (k == KEY_A) {
        if (bt.state == BT_OFF) { lab_n = 0; bt_on(&bt, 0, now); }
        else if (bt.state == BT_CONNECTED) { if (!bt.playing && bt.sure) lab(); }
        else if (!bt.nfound) (void)bt_scan(&bt, now);
        else (void)bt_connect(&bt, &bt.found[sel], now);
    }
    if (sel >= bt.nfound) sel = 0;
    dirty = 1;
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    bt_init(&bt, &ops);
    bt.stay = 1;
    power(0);
    int asked = 0, vol = 0, on = 0;                                            /* the first search comes by itself */
    for (;;) {
        uint32_t got;
        uint8_t b[BT_BURST];
        (void)k_wait(BIT_INPUT | BIT_UART, rk_uart1_pending() ? 2u * MS : 100u * MS, &got);
        struct input_event e;
        while (input_get(&e))
            if (e.type == INPUT_PRESS) pressed(e.key);
        uint32_t n = rk_uart1_burst(b, sizeof b, 4000u);
        if (n) { rec(b, n, 0); bt_rx(&bt, b, n, now_ms()); }
        bt_tick(&bt, now_ms());
        if (bt.state == BT_OFF) asked = 0;
        if (bt.state == BT_IDLE && !asked) { asked = 1; (void)bt_scan(&bt, now_ms()); }
        if (vol != vol_db || on != playing) { vol = vol_db; on = playing; dirty = 1; }
        if (dirty && !rk_uart1_pending()) { dirty = 0; draw(); }
    }
}

static uint32_t s_audio[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def audio_def = { "audio", audio_entry, 0, s_audio, 1024, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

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

    rk_kport_time_init();
    k_init();
    k_task_create(&t_audio, &audio_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);

    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return; (void)ipsr;
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    (void)ipsr;
    cpu_system_reset();
}
