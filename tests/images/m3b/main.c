/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M3b: the rest of T1 that the audio engine depends on (MUNIX specs test_images.md T1 steps 5-6, audio.md AU-A13,
 * architecture.md risks R2 / R3). Three parts, all reported on the LCD:
 *  1. DMA reach (DC-5): DMAC1 memory-to-memory, 4 KiB, SYSRAM0 <-> HIGHRAM0 / HIGHRAM1 / PMU-SRAM in both
 *     directions with each AHB master pairing, once with core B idle and once under core-B memory load.
 *  2. IRQ routing (DC-4): which NVIC lines core B sees pending, for the background sources (kernel TIMER deadline,
 *     SAR-ADC of the input service), a DMAC1 transfer-complete, and spare mailbox channels in both directions;
 *     core A's own view of the lines it keeps disabled.
 *  3. Audio ring placement (AU-A13): the M7 tone ring (5760 frames, 45 KiB) streamed by DMAC1 to I2S1 from SYSRAM0,
 *     HIGHRAM1 or PMU-SRAM, with core B idle or running a read-modify-write loop over 96 KiB of HIGHRAM1; per setting:
 *     underruns, stopped ring, DAC ASP error bits, lowest I2S FIFO level, the frame rate over 10 s windows, a soak
 *     timer.
 * Keys: Up / Down rate, Left / Right ring placement, A core-B load on / off, B DAC mute, wheel volume, Function page,
 * Play long: run parts 1 and 2 again.
 *
 * Listening: headphones on the plug, NOT on the head; -6 dBFS tone, level starts at -40 dB, at most -20 dB.
 * Never touched: storage (no SD/eMMC code in the image), GPIO0_14, GPIO1_0 as GPIO.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/mailbox.h"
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
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define EV_MB0 2u                                /* B->A ch0: event ring */
#define EV_MB2 4u                                /* B->A ch2: urgent */
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 100000u
#define DMA_CH 5u                                /* I2S1 TX, as stock */
#define TEST_CH 2u                               /* memory-to-memory tests */

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D334231u                /* "M3B1" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M3B_PERSIST_BASE;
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
static void l_mmss(struct line *l, uint32_t s) { l_dec(l, s / 60u, 2); l_str(l, ":"); l_dec(l, s % 60u, 2); }

#define LOG_N 20u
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
static void dac_sleep(uint32_t us)
{
    if (us >= 2000u)
        k_sleep((us / 1000u) * MS);
    else
        busy_us(us);
}

/* ---- core B ---------------------------------------------------------------------------------- */
static struct k_task t_main, t_ui;
static volatile int coreb_ok, coreb_fault;
static volatile uint32_t coreb_ready_us, coreb_hz;

void rk_irq9_handler(void)
{
    rk_mbox_ack(COREB_DB_CTRL);
    k_signal(&t_main, EV_MB0);
}

void rk_irq11_handler(void)
{
    rk_mbox_ack(COREB_DB_URGENT);
    coreb_fault = 1;
    k_signal(&t_main, EV_MB2);
}

static uint32_t cmd_seq;
static int send(uint32_t type, const uint32_t *w)
{
    struct coreb_rec r = { type, ++cmd_seq, { 0 } };
    for (unsigned i = 0; i < 6u && w; i++)
        r.w[i] = w[i];
    if (coreb_ring_push(&rk_coreb_ctrl()->cmd, &r) != 0)
        return -1;
    rk_mbox_ring(COREB_DB_CTRL, COREB_DB_CTRL, cmd_seq);
    return 0;
}

static int next_event(struct coreb_rec *r, uint32_t timeout)
{
    k_time_t end = k_now() + timeout;
    for (;;) {
        int n = coreb_ring_pop(&rk_coreb_ctrl()->evt, r);
        if (n != 0)
            return n;
        k_time_t now = k_now();
        if (now >= end)
            return 0;
        uint32_t got;
        k_wait(EV_MB0, (uint32_t)(end - now), &got);
    }
}

/* one command and its reply (same type and sequence number); 0 = ok */
static int call(uint32_t type, const uint32_t *w, struct coreb_rec *r)
{
    if (!coreb_ok || send(type, w))
        return -1;
    for (int k = 0; k < 4; k++) {
        if (next_event(r, 50u * MS) != 1)
            return -2;
        if (r->seq == cmd_seq)
            return r->type == type ? 0 : -3;
    }
    return -4;
}

static int coreb_start(void)
{
    uint32_t t;
    if (rk_coreb_powered() && rk_coreb_power_off(10u * MS, &t) != 0)
        return -1;
    if (rk_coreb_power_on(10u * MS, &t) != 0)
        return -2;
    coreb_hz = rk_coreb_set_clock(100000000u);   /* before any PD_HIGH access; <= 100 MHz: single-cycle HIGHRAM */
    rk_mbox_init();
    rk_mbox_enable(COREB_DB_CTRL);
    rk_mbox_enable(COREB_DB_URGENT);
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_CTRL))) = 0x80u;
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_URGENT))) = 0x80u;
    REG32(NVIC_ICPR(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(2));
    REG32(NVIC_ISER(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(2));
    if (rk_coreb_load() != 0)
        return -3;
    (void)rk_coreb_ctrl_init(coreb_hz);
    k_time_t t0 = k_now();
    rk_coreb_release();
    struct coreb_rec r;
    if (next_event(&r, 500u * MS) != 1 || r.type != COREB_R_READY || rk_coreb_ctrl()->state != COREB_ST_READY)
        return -4;
    coreb_ready_us = (uint32_t)((k_now() - t0) / K_TICKS_PER_US);
    coreb_ok = 1;
    return 0;
}

#define LOAD_BASE CFG_BUF_M3B_LOAD_BASE
#define LOAD_SIZE CFG_BUF_M3B_LOAD_SIZE
static volatile int load_on;
static volatile uint32_t load_kbs;               /* core-B load traffic, KiB/s (read + write) */
static int set_load(int on)
{
    uint32_t w[6] = { on ? LOAD_BASE : 0u, on ? LOAD_SIZE : 0u, 0, 0, 0, 0 };
    struct coreb_rec r;
    int e = call(COREB_R_LOAD, w, &r);
    if (!e)
        load_on = on;
    return e;
}

/* ---- part 1: DMA reach ------------------------------------------------------------------- */
#define REACH_WORDS 1024u
static uint32_t s0_a[REACH_WORDS] __attribute__((aligned(32)));
static uint32_t s0_b[REACH_WORDS] __attribute__((aligned(32)));
struct region { const char *name; uint32_t *buf; };
static const struct region regions[] = {
    { "SYSRAM0", s0_b },
    { "HIGHRAM0", (uint32_t *)CFG_BUF_M3B_REACH_HR0_BASE },
    { "HIGHRAM1", (uint32_t *)CFG_BUF_M3B_REACH_HR1_BASE },
    { "PMUSRAM", (uint32_t *)CFG_BUF_M3B_REACH_PMU_BASE },
};
#define NREG 4u
enum { R_NOTRUN = 0, R_OK, R_ERR, R_TIMEOUT, R_MISMATCH, R_START };
/* [load][region][direction 0 = SYSRAM0 -> region, 1 = region -> SYSRAM0][masters src * 2 + dst] */
static uint8_t reach[2][NREG][2][4];
static uint16_t reach_bad[2][NREG][2][4];
static uint16_t reach_us[2][NREG][2][4];

static uint32_t pattern(uint32_t i, uint32_t seed) { return (i * 2654435761u) ^ seed; }

/* Underruns during the tests: the main loop polls the I2S underrun flag, but the same task runs the tests, and the
   flag is sticky, so the main loop saw at most one per rerun (M3b R1: exactly one per long-Play rerun). Check it after
   every copy and probe instead: the count, and the first and last step that saw one (ld << 8 | rg << 4 | dir << 2 |
   m for a copy, 0x300 + probe for the routing). */
static uint32_t t_ur, t_ur_first, t_ur_last;
static int ur_playing(void);
static void ur_add(uint32_t n);
static uint32_t t_fs;                            /* the tests' last run: the rate playing (0 = no audio) */
static unsigned t_place;
static void ur_snap(void);
static void ur_check(uint32_t step)
{
    if (ur_playing() && (rk_i2s1_status() & 2u)) {
        rk_i2s1_clear_underrun();
        if (!t_ur++)
            t_ur_first = step;
        t_ur_last = step;
    }
}

static void reach_one(int ld, unsigned rg, int dir, unsigned m)
{
    uint32_t *src = dir ? regions[rg].buf : s0_a, *dst = dir ? s0_a : regions[rg].buf;
    uint32_t seed = 0x5AA5C33Cu ^ (rg << 8) ^ ((uint32_t)dir << 4) ^ m ^ ((uint32_t)ld << 12);
    for (uint32_t i = 0; i < REACH_WORDS; i++) {
        src[i] = pattern(i, seed);
        dst[i] = ~pattern(i, seed);
    }
    cpu_dsb();
    k_time_t t0 = port_now();
    int e = rk_dma_m2m_start(TEST_CH, dst, src, REACH_WORDS, RK_DMA_W32, m >> 1, m & 1u);
    if (e) { reach[ld][rg][dir][m] = R_START; return; }
    e = rk_dma_wait_poll(TEST_CH, 10u * MS);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    reach_us[ld][rg][dir][m] = (uint16_t)(us > 0xFFFFu ? 0xFFFFu : us);
    ur_check((uint32_t)ld << 8 | rg << 4 | (uint32_t)dir << 2 | m);
    if (e == RK_DMA_EERROR) { reach[ld][rg][dir][m] = R_ERR; return; }
    if (e == RK_DMA_ETIMEOUT) { reach[ld][rg][dir][m] = R_TIMEOUT; return; }
    uint32_t bad = 0;
    for (uint32_t i = 0; i < REACH_WORDS; i++)
        if (dst[i] != pattern(i, seed)) bad++;
    reach_bad[ld][rg][dir][m] = (uint16_t)bad;
    reach[ld][rg][dir][m] = bad ? R_MISMATCH : R_OK;
}

static void reach_all(int ld)
{
    for (unsigned rg = 0; rg < NREG; rg++)
        for (int dir = 0; dir < 2; dir++)
            for (unsigned m = 0; m < 4u; m++) {
                phase(0x20u + rg);
                reach_one(ld, rg, dir, m);
            }
}

/* ---- part 2: IRQ routing --------------------------------------------------------------------- */
enum { P_BASE, P_DMA, P_A2B2, P_A2B3, P_B2A1, P_B2A3, NPROBE };
static const char *const probe_name[NPROBE] = { "BASELINE", "DMAC1 DONE", "MBOX A2B 2", "MBOX A2B 3", "MBOX B2A 1",
                                                "MBOX B2A 3" };
struct route { uint8_t done; int8_t err; uint32_t b0, b1, a0; };
static struct route route[NPROBE];
static uint32_t coreb_iser0, coreb_iser1;

static int nvic_b(uint32_t sub, uint32_t arg, struct coreb_rec *r)
{
    uint32_t w[6] = { sub, arg, 0, 0, 0, 0 };
    return call(COREB_R_NVIC, w, r);
}

static void route_probe(int p)
{
    struct coreb_rec r;
    struct route *x = &route[p];
    uint32_t a_lines = (1u << 6) | (1u << MBOX_IRQ(1)) | (1u << MBOX_IRQ(3));   /* disabled on core A */
    /* A->B channels 0 and 1 are the executive's doorbells (enabled on core B): the probe uses 2 and 3 */
    x->err = 0;
    if (p == P_A2B2 || p == P_A2B3)
        x->err = (int8_t)nvic_b(COREB_NVIC_A2B_INTEN, 0xCu, &r);                /* ch2 + ch3 status raise the line */
    if (p == P_B2A1 || p == P_B2A3) {
        unsigned ch = p == P_B2A1 ? 1u : 3u;
        MBOX_REG(MBOX_B2A_STATUS) = 1u << ch;
        MBOX_REG(MBOX_B2A_INTEN) |= 1u << ch;                                    /* core A owns B2A_INTEN */
    }
    REG32(NVIC_ICPR(0)) = a_lines;
    if (!x->err)
        x->err = (int8_t)nvic_b(COREB_NVIC_CLEAR, 0, &r);
    if (x->err) return;
    switch (p) {
    case P_DMA:
        rk_dma_irq(TEST_CH, 1);
        if (rk_dma_m2m_start(TEST_CH, s0_b, s0_a, 64u, RK_DMA_W32, 1, 1) == 0)
            busy_us(200);                                                        /* done, status left set */
        break;
    case P_A2B2: case P_A2B3:
        rk_mbox_ring(p == P_A2B2 ? 2u : 3u, 0x55u, 0xAAu);
        break;
    case P_B2A1: case P_B2A3:
        x->err = (int8_t)nvic_b(COREB_NVIC_B2A_RING, p == P_B2A1 ? 1u : 3u, &r);
        break;
    default:
        break;
    }
    ur_check(0x300u + (uint32_t)p);
    k_sleep(50u * MS);                                                           /* the background gets the same time */
    x->a0 = REG32(NVIC_ISPR(0)) & a_lines;
    if (!x->err)
        x->err = (int8_t)nvic_b(COREB_NVIC_READ, 0, &r);
    if (!x->err) {
        x->b0 = r.w[0];
        x->b1 = r.w[1];
        coreb_iser0 = r.w[2];
        coreb_iser1 = r.w[3];
        x->done = 1;
    }
    /* clean up */
    if (p == P_DMA) {
        (void)rk_dma_wait_poll(TEST_CH, 5u * MS);
        (void)rk_dma_take();
        rk_dma_irq(TEST_CH, 0);
    }
    if (p == P_A2B2 || p == P_A2B3)
        (void)nvic_b(COREB_NVIC_A2B_INTEN, 0, &r);                               /* back to the doorbells only */
    if (p == P_B2A1 || p == P_B2A3) {
        unsigned ch = p == P_B2A1 ? 1u : 3u;
        MBOX_REG(MBOX_B2A_INTEN) &= ~(1u << ch);
        MBOX_REG(MBOX_B2A_STATUS) = 1u << ch;
    }
    REG32(NVIC_ICPR(0)) = a_lines;
}

static volatile int tests_running;
static void run_tests(void)
{
    tests_running = 1;
    t_ur = t_ur_first = t_ur_last = 0;
    ur_snap();
    if (ur_playing() && (rk_i2s1_status() & 2u))
        rk_i2s1_clear_underrun();                /* one from before the tests belongs to the main loop's count */
    if (!coreb_ok) { log_msg("TESTS: CORE B NOT RUNNING"); tests_running = 0; return; }
    int was = load_on;
    if (was) set_load(0);
    phase(0x20);
    reach_all(0);
    if (set_load(1) == 0) {
        k_sleep(20u * MS);
        reach_all(1);
    }
    set_load(0);
    log_msg("DMA REACH DONE (IDLE + LOAD)");
    phase(0x30);
    for (int p = 0; p < NPROBE; p++)
        route_probe(p);
    log_msg("IRQ ROUTING DONE");
    if (ur_playing()) {
        struct line l; l_init(&l); l_str(&l, "TEST UNDERRUNS "); l_dec(&l, t_ur, 1);
        if (t_ur) { l_str(&l, " FIRST "); l_hex(&l, t_ur_first, 3); l_str(&l, " LAST "); l_hex(&l, t_ur_last, 3); }
        log_line(&l);
        ur_add(t_ur);
    }
    if (was) set_load(1);
    tests_running = 0;
}

/* ---- part 3: audio ring placement ---------------------------------------------------------------- */
static int32_t sin_q31(uint32_t p)
{
    int neg = p >= 0x80000000u;
    p &= 0x7FFFFFFFu;
    if (p > 0x40000000u)
        p = 0x80000000u - p;
    int64_t x = (int64_t)(((uint64_t)p * 3373259426u) >> 31);
    int64_t x2 = (x * x) >> 30, t = x, s = x;
    static const int32_t inv[6] = { 178956971, 53687091, 25565282, 14913081, 9761289, 6882960 };
    for (int k = 0; k < 6; k++) {
        t = -((((t * x2) >> 30) * inv[k]) >> 30);
        s += t;
    }
    if (s > 0x40000000) s = 0x40000000;
    int32_t r = (int32_t)(s > 0x3FFFFFFF ? 0x7FFFFFFF : s << 1);
    return neg ? -r : r;
}

#define RING_FRAMES 5760u                        /* whole tone periods at every rate below (lcm 960 x 6) */
#define RING_BLOCKS 16u
struct place { const char *name; uint32_t *ring; };
static const struct place places[] = {
    { "SYSRAM0", (uint32_t *)CFG_BUF_M3B_RING_S0_BASE },
    { "HIGHRAM1", (uint32_t *)CFG_BUF_M3B_RING_HR1_BASE },
    { "PMUSRAM", (uint32_t *)CFG_BUF_M3B_RING_PMU_BASE },
};
#define NPLACE 3u
_Static_assert(CFG_BUF_M3B_RING_S0_SIZE >= RING_FRAMES * 8u && CFG_BUF_M3B_RING_HR1_SIZE >= RING_FRAMES * 8u &&
               CFG_BUF_M3B_RING_PMU_SIZE >= RING_FRAMES * 8u, "ring buffers");
static struct rk_dma_lli lli[RING_BLOCKS] __attribute__((aligned(8)));

struct rate { uint32_t fs; uint8_t sprate; uint16_t period; };
static const struct rate rates[] = {
    { 44100u, 1, 40 }, { 48000u, 2, 48 }, { 88200u, 3, 80 }, { 96000u, 4, 96 }, { 176400u, 5, 160 }, { 192000u, 6, 192 },
};
#define NRATES (sizeof rates / sizeof rates[0])

static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static volatile unsigned cur = 1, place = 1;     /* 48 kHz, HIGHRAM1 */
static volatile int playing, muted_dac, vol_db = 40;
static volatile uint32_t underruns;
static int ur_playing(void) { return playing; }
static void ur_add(uint32_t n) { underruns += n; }
static void ur_snap(void) { t_fs = playing ? rates[cur].fs : 0u; t_place = place; }
static volatile uint32_t mclk_hz, lock_us;
static volatile uint32_t ring_stops, int2_acc, dac_errs;
static volatile uint8_t fifo_now, fifo_min = 0xFF;

static void fill_ring(uint32_t *ring, unsigned period)
{
    uint32_t step = 0xFFFFFFFFu / period + 1u;
    for (uint32_t i = 0; i < RING_FRAMES; i++) {
        int32_t s = (int32_t)(((int64_t)sin_q31(step * (i % period)) * 0x40000000) >> 31);   /* -6 dBFS */
        uint32_t w = (uint32_t)s & 0xFFFFFF00u;
        ring[2u * i] = w;
        ring[2u * i + 1u] = w;
    }
    cpu_dsb();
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

static void unmute_lines(void)
{
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    k_sleep(10u * MS);
    gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
}

static uint8_t vol_code(void) { return (uint8_t)(2 * vol_db); }

/* measurement: DMA read position against the crystal timer, 10 s windows */
#define MEAS_MS 10000u
static uint32_t pos_last, frames_total, meas_f0;
static k_time_t meas_t0, meas_last;
static int meas_windows;
static volatile uint32_t meas_fs_x100, meas_min_x100, meas_max_x100, gaps;

static void meas_reset(void)
{
    uint32_t a = rk_dma_src_now(DMA_CH) - (uint32_t)(uintptr_t)places[place].ring;
    pos_last = a < RING_FRAMES * 8u ? a / 8u : 0u;
    meas_t0 = meas_last = port_now();
    meas_f0 = frames_total;
    meas_windows = 0;
    meas_fs_x100 = 0;
}

static void meas_poll(void)
{
    uint32_t a = rk_dma_src_now(DMA_CH) - (uint32_t)(uintptr_t)places[place].ring;
    k_time_t now = port_now();
    if (a >= RING_FRAMES * 8u)
        return;
    uint32_t pos = a / 8u;
    if (now - meas_last > 15u * MS) {
        /* a blocking step: the ring (30 ms at 192 kHz) may have wrapped unseen; restart the window here */
        gaps++;
        pos_last = pos;
        meas_t0 = meas_last = now;
        meas_f0 = frames_total;
        meas_windows = 0;
        return;
    }
    meas_last = now;
    frames_total += (pos + RING_FRAMES - pos_last) % RING_FRAMES;
    pos_last = pos;
    k_time_t dt = now - meas_t0;
    if (dt >= (k_time_t)MEAS_MS * MS) {
        uint64_t fr = frames_total - meas_f0;
        if (meas_windows++) {
            meas_fs_x100 = (uint32_t)(fr * 100u * (1000u * MS) / dt);
            if (!meas_min_x100 || meas_fs_x100 < meas_min_x100) meas_min_x100 = meas_fs_x100;
            if (meas_fs_x100 > meas_max_x100) meas_max_x100 = meas_fs_x100;
        }
        meas_t0 = now;
        meas_f0 = frames_total;
    }
}

/* soak per setting (rate, placement, load) */
#define SOAK_MS (10u * 60u * 1000u)
static volatile uint32_t soak_t0, soak_under0, soak_stops0, soak_int2, soak_gaps0, load_p0, load_t0;
static volatile int soak_logged;
static void soak_reset(void)
{
    soak_t0 = now_ms();
    soak_under0 = underruns;
    soak_stops0 = ring_stops;
    soak_gaps0 = gaps;
    soak_int2 = 0;
    soak_logged = 0;
    fifo_min = 0xFF;
    meas_min_x100 = meas_max_x100 = 0;
    load_p0 = coreb_ok ? rk_coreb_ctrl()->load_passes : 0u;
    load_t0 = now_ms();
}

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
    uint32_t *ring = places[place].ring;
    fill_ring(ring, r->period);
    static const struct rk_dma_m2p p = { RK_I2S1_TXDR, RK_I2S1_DMA_REQ, RK_DMA_W32, 2, 1 };
    rk_i2s1_dma(1, 16u);
    if (rk_dma_m2p_ring(DMA_CH, &p, ring, RING_FRAMES * 2u, lli, RING_BLOCKS))
        return -3;
    k_sleep(20u * MS);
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

static void log_setting(const char *what)
{
    struct line l;
    l_init(&l); l_str(&l, what); l_dec(&l, rates[cur].fs, 1); l_str(&l, " HZ "); l_str(&l, places[place].name);
    l_str(&l, load_on ? " LOAD" : " IDLE"); log_line(&l);
}

/* move the stream to rate `to` and ring placement `pl` */
static void restart(unsigned to, unsigned pl)
{
    (void)cs43198_mute(&dac, 1);
    k_sleep(30u * MS);
    (void)cs43198_output_off(&dac, dac_sleep, &tr);
    stream_stop();
    if (to != cur) (void)cs43198_set_rate(&dac, rates[to].sprate);
    cur = to;
    place = pl;
    int e = stream_start();
    if (e) {
        struct line l; l_init(&l); l_str(&l, "STREAM START FAILED STEP "); l_dec(&l, (uint32_t)-e, 1); log_line(&l);
        playing = 0;
        return;
    }
    (void)cs43198_output_on(&dac, dac_sleep, &tr);
    (void)cs43198_mute(&dac, muted_dac);
    playing = 1;
    meas_reset();
    soak_reset();
    log_setting("NOW ");
}

static int audio_start(void)
{
    struct line l;
    audio_lines_stock_on();
    int id_rc = 99;
    for (int i = 0; i < 5 && id_rc != 1; i++) {
        id_rc = cs43198_identify(&dac, &id);
        if (id_rc != 1) k_sleep(20u * MS);
    }
    if (id_rc != 1) { log_msg("NO CS43198"); return -1; }
    struct cs43198_play pc = { rates[cur].sprate, 0x02u, 1u, 0x02u, vol_code(), 0x20u };
    int setup_rc = cs43198_play_setup(&dac, &pc, dac_sleep, &tr);
    l_init(&l); l_str(&l, "DAC SETUP "); l_str(&l, setup_rc == 0 ? "OK" : setup_rc == 1 ? "NO XTAL READY" : "I2C ERR");
    log_line(&l);
    if (setup_rc < 0) return -2;
    if (muted_dac) (void)cs43198_mute(&dac, 1);
    if (stream_start()) { log_msg("STREAM START FAILED"); return -3; }
    (void)cs43198_output_on(&dac, dac_sleep, &tr);
    k_sleep(500u * MS);
    unmute_lines();
    (void)cs43198_mute(&dac, muted_dac);
    playing = 1;
    meas_reset();
    soak_reset();
    log_setting("PLAYING ");
    return 0;
}

/* commands from the UI task */
static volatile int cmd_rate = -1, cmd_place = -1, cmd_mute = -1, cmd_load = -1, cmd_tests;

static void main_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    rk_dmac1_init();
    rk_i2s1_init();

    phase(0x10);
    int e = coreb_start();
    {
        struct line l; l_init(&l); l_str(&l, "CORE B ");
        if (e) { l_str(&l, "START FAILED "); l_dec(&l, (uint32_t)-e, 1); }
        else { l_str(&l, "READY "); l_dec(&l, coreb_ready_us, 1); l_str(&l, " US AT "); l_dec(&l, coreb_hz / 1000000u, 1);
               l_str(&l, " MHZ, ABI "); l_hex(&l, rk_coreb_ctrl()->abi, 8); }
        log_line(&l);
    }
    run_tests();

    phase(0x40);
    if (audio_start()) { for (;;) k_sleep(1000u * MS); }

    phase(0x50);
    uint32_t t_int = now_ms();
    for (;;) {
        if (playing) {
            meas_poll();
            if (rk_i2s1_status() & 2u) { underruns++; rk_i2s1_clear_underrun(); }
            uint8_t f = (uint8_t)rk_i2s1_fifo_level();
            fifo_now = f;
            if (f < fifo_min) fifo_min = f;
            if (!rk_dma_busy(DMA_CH)) { ring_stops++; playing = 0; log_msg("DMA RING STOPPED"); }
        }
        if (coreb_fault) {
            coreb_fault = 0;
            struct coreb_ctrl *c = rk_coreb_ctrl();
            struct line l; l_init(&l); l_str(&l, "CORE B FAULT PC "); l_hex(&l, c->fault_pc, 8); l_str(&l, " CFSR ");
            l_hex(&l, c->fault_cfsr, 8); log_line(&l);
            coreb_ok = 0;
            load_on = 0;
        }
        if (now_ms() - t_int >= 500u) {
            uint8_t v;
            if (cs43198_read(&dac, CS43198_INT_STATUS2, &v) == 0) { int2_acc |= v; soak_int2 |= v; }
            else dac_errs++;
            t_int = now_ms();
            if (coreb_ok && load_on) {
                uint32_t dt = now_ms() - load_t0;
                if (dt >= 2000u) {
                    uint32_t dp = rk_coreb_ctrl()->load_passes - load_p0;
                    load_kbs = (uint32_t)((uint64_t)dp * (LOAD_SIZE / 1024u) * 2u * 1000u / dt);
                }
            }
            if (playing && !soak_logged && now_ms() - soak_t0 >= SOAK_MS) {
                soak_logged = 1;
                int clean = underruns == soak_under0 && ring_stops == soak_stops0 && !soak_int2;
                struct line l; l_init(&l); l_str(&l, clean ? "10 MIN CLEAN " : "10 MIN NOT CLEAN "); l_dec(&l, rates[cur].fs, 1);
                l_str(&l, " "); l_str(&l, places[place].name); l_str(&l, load_on ? " LOAD" : " IDLE"); log_line(&l);
            }
        }
        if (cmd_rate >= 0 || cmd_place >= 0) {
            unsigned to = cmd_rate >= 0 ? (unsigned)cmd_rate : cur, pl = cmd_place >= 0 ? (unsigned)cmd_place : place;
            cmd_rate = cmd_place = -1;
            phase(0x60);
            restart(to, pl);
            phase(0x50);
        }
        if (cmd_load >= 0) {
            int on = cmd_load;
            cmd_load = -1;
            if (set_load(on) == 0) { soak_reset(); load_kbs = 0; log_setting(on ? "LOAD ON " : "LOAD OFF "); }
            else log_msg("CORE B LOAD COMMAND FAILED");
        }
        if (cmd_mute >= 0) {
            muted_dac = cmd_mute;
            cmd_mute = -1;
            (void)cs43198_mute(&dac, muted_dac);
            log_msg(muted_dac ? "DAC MUTE ON" : "DAC MUTE OFF");
        }
        if (cmd_tests) {
            cmd_tests = 0;
            run_tests();
            meas_reset();
            soak_reset();
            phase(0x50);
        }
        int32_t w = input_wheel_take();
        if (w) {
            int v = vol_db - (int)w;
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

/* the stack headroom of every task (k_stack_unused): bytes never touched so far, for design review D2 */
static void stack_rows(void)
{
    struct line l;
    l_init(&l); l_str(&l, "STACK FREE:");
    for (unsigned i = 0; i < K_MAX_TASKS; i++) {
        const struct k_task *t = k_task_at(i);
        if (!t) continue;
        if (l.n + 1 + (int)K_NAME_LEN + 1 + 5 > LINE_CH) { row(&l, GREY); l_init(&l); l_str(&l, "  "); }
        l_str(&l, " ");
        for (unsigned k = 0; k < K_NAME_LEN && t->name[k]; k++) {
            char c = t->name[k];
            char s[2] = { c >= 'a' && c <= 'z' ? (char)(c - 32) : c, 0 };
            l_str(&l, s);
        }
        l_str(&l, " "); l_dec(&l, k_stack_unused(t), 1);
    }
    row(&l, GREY);
}

#define NPAGES 5
static int page;

static void l_fs(struct line *l, uint32_t x100) { l_dec(l, x100 / 100u, 1); l_str(l, "."); l_dec(l, (x100 % 100u) / 10u, 1); }
static void l_ppm(struct line *l, uint32_t x100, uint32_t fs)
{
    uint64_t a = (uint64_t)fs * 100u;
    int neg = x100 < a;
    uint64_t d = (neg ? a - x100 : x100 - a) * 10000u / fs;
    l_str(l, neg ? "-" : "+"); l_dec(l, (uint32_t)d, 1); l_str(l, " PPM");
}

static const char *reach_txt(uint8_t r)
{
    return r == R_OK ? "OK" : r == R_ERR ? "ER" : r == R_TIMEOUT ? "TO" : r == R_MISMATCH ? "BD" : r == R_START ? "ST" : "--";
}

static void draw_page_rows(void)
{
    struct line l;
    row_y = 4;
    l_init(&l); l_str(&l, "M3B DMA REACH / IRQ / RING  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/5");
    row(&l, YELLOW);
    const struct rk_i2c_stats *s = rk_i2c_stats(DAC_BUS);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " I2C "); l_dec(&l, s->xfers, 1); l_str(&l, "/");
    l_dec(&l, s->naks, 1); l_str(&l, "N/"); l_dec(&l, s->timeouts, 1); l_str(&l, "T");
    row(&l, s->timeouts ? RED : GREEN);

    if (page == 0) {
        const struct rate *r = &rates[cur];
        l_init(&l); l_str(&l, playing ? "PLAYING " : "STOPPED "); l_dec(&l, r->fs, 1); l_str(&l, " HZ, RING IN ");
        l_str(&l, places[place].name); row(&l, playing ? GREEN : RED);
        l_init(&l); l_str(&l, "CORE B "); l_str(&l, !coreb_ok ? "DOWN" : load_on ? "LOAD " : "IDLE");
        if (coreb_ok && load_on) { l_dec(&l, load_kbs / 1024u, 1); l_str(&l, " MB/S ON HIGHRAM1"); }
        if (coreb_ok) { l_str(&l, " HB "); l_dec(&l, rk_coreb_ctrl()->heartbeat / 1000u, 1); l_str(&l, "S"); }
        row(&l, coreb_ok ? WHITE : RED);
        l_init(&l); l_str(&l, "VOLUME -"); l_dec(&l, (uint32_t)vol_db, 1); l_str(&l, " DB, TONE -6 DBFS");
        l_str(&l, muted_dac ? " MUTED" : ""); row(&l, WHITE);
        l_init(&l); l_str(&l, "MEASURED ");
        if (meas_fs_x100) { l_fs(&l, meas_fs_x100); l_str(&l, " HZ "); l_ppm(&l, meas_fs_x100, r->fs); }
        else l_str(&l, "(AFTER 20 S)");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "  RANGE ");
        if (meas_min_x100) { l_ppm(&l, meas_min_x100, r->fs); l_str(&l, " .. "); l_ppm(&l, meas_max_x100, r->fs); }
        else l_str(&l, "-");
        row(&l, WHITE);
        l_init(&l); l_str(&l, "FIFO "); l_dec(&l, fifo_now, 1); l_str(&l, " MIN "); l_dec(&l, fifo_min == 0xFF ? 0u : fifo_min, 1);
        l_str(&l, " OF 32  MCLK "); l_dec(&l, mclk_hz / 1000u, 1); l_str(&l, "K"); row(&l, fifo_min < 4u ? YELLOW : WHITE);
        l_init(&l); l_str(&l, "UNDERRUNS "); l_dec(&l, underruns, 1); l_str(&l, " RING STOPS "); l_dec(&l, ring_stops, 1);
        l_str(&l, " GAPS "); l_dec(&l, gaps, 1); row(&l, underruns || ring_stops ? RED : WHITE);
        l_init(&l); l_str(&l, "DAC ASP ERR BITS "); l_hex(&l, int2_acc, 2); l_str(&l, " DAC ERRS "); l_dec(&l, dac_errs, 1);
        row(&l, int2_acc ? YELLOW : WHITE);
        {
            uint32_t el = (now_ms() - soak_t0) / 1000u;
            uint32_t du = underruns - soak_under0, ds = ring_stops - soak_stops0;
            int bad = du || ds || soak_int2;
            l_init(&l); l_str(&l, "SOAK "); l_mmss(&l, el); l_str(&l, " UNDER "); l_dec(&l, du, 1); l_str(&l, " STOPS ");
            l_dec(&l, ds, 1); l_str(&l, " ASP "); l_hex(&l, soak_int2, 2);
            if (!bad && el >= SOAK_MS / 1000u) l_str(&l, " 10 MIN CLEAN");
            row(&l, bad ? RED : el >= SOAK_MS / 1000u ? GREEN : WHITE);
        }
        row_s("UP/DN RATE  L/R RING PLACE  A CORE-B LOAD", GREY);
        row_s("B MUTE  WHEEL VOL  FN PAGE  PLAY LONG: TESTS", GREY);
        row_s("HEADPHONES ON THE PLUG, NOT ON THE HEAD", RED);
    } else if (page == 1) {
        row_s("DMA REACH, DMAC1 4 KIB, MASTERS SRC/DST", CYAN);
        row_s("          TO: 11 12 21 22  FROM: 11 12 21 22", GREY);
        for (int ld = 0; ld < 2; ld++) {
            row_s(ld ? "CORE B LOAD ON HIGHRAM1:" : "CORE B IDLE:", WHITE);
            for (unsigned rg = 0; rg < NREG; rg++) {
                l_init(&l); l_str(&l, " "); l_str(&l, regions[rg].name); while (l.n < 14) l_str(&l, " ");
                int any_bad = 0;
                for (int dir = 0; dir < 2; dir++) {
                    for (unsigned m = 0; m < 4u; m++) {
                        uint8_t x = reach[ld][rg][dir][m];
                        if (x != R_OK) any_bad = 1;
                        l_str(&l, reach_txt(x)); l_str(&l, " ");
                    }
                    if (!dir) l_str(&l, "      ");
                }
                row(&l, any_bad ? YELLOW : GREEN);
            }
        }
        l_init(&l); l_str(&l, "US 1->HR1 ");
        l_dec(&l, reach_us[0][2][0][0], 1); l_str(&l, " HR1->1 "); l_dec(&l, reach_us[0][2][1][0], 1);
        l_str(&l, " LOAD "); l_dec(&l, reach_us[1][2][0][0], 1); l_str(&l, "/"); l_dec(&l, reach_us[1][2][1][0], 1);
        row(&l, GREY);
        row_s("OK  ER DMA ERROR  TO TIMEOUT  BD DATA WRONG", GREY);
    } else if (page == 2) {
        row_s("IRQ ROUTING: CORE B PENDING (ISPR0 ISPR1)", CYAN);
        row_s("PROBE        CORE B              CORE A", GREY);
        for (int p = 0; p < NPROBE; p++) {
            const struct route *x = &route[p];
            l_init(&l); l_str(&l, probe_name[p]); while (l.n < 13) l_str(&l, " ");
            if (!x->done) { l_str(&l, x->err ? "ERROR" : "-"); row(&l, GREY); continue; }
            l_hex(&l, x->b0, 8); l_str(&l, " "); l_hex(&l, x->b1, 2); l_str(&l, "   "); l_hex(&l, x->a0, 4);
            row(&l, WHITE);
            if (p != P_BASE) {
                uint32_t n0 = x->b0 & ~route[P_BASE].b0, n1 = x->b1 & ~route[P_BASE].b1;
                l_init(&l); l_str(&l, "  NEW ON B:");
                for (int b = 0; b < 64; b++)
                    if ((b < 32 ? n0 >> b : n1 >> (b - 32)) & 1u) { l_str(&l, " "); l_dec(&l, (uint32_t)b, 1); }
                if (!n0 && !n1) l_str(&l, " NONE");
                row(&l, n0 || n1 ? GREEN : GREY);
            }
        }
        l_init(&l); l_str(&l, "CORE B ENABLED "); l_hex(&l, coreb_iser0, 8); l_str(&l, " "); l_hex(&l, coreb_iser1, 2);
        row(&l, GREY);
        row_s("LINES: 6 DMAC1 9-12 MBOX 19 TIMER 20 ADC", GREY);
    } else if (page == 4) {
        /* every copy's time (ap30emu's DMAC model): the last run of the tests, so during playback after a long Play */
        row_s("COPY TIMES US, 4 KIB, MASTERS SRC/DST", CYAN);
        row_s("              TO THE REGION     FROM IT", GREY);
        row_s("              11  12  21  22    11  12  21  22", GREY);
        for (int ld = 0; ld < 2; ld++) {
            row_s(ld ? "CORE B LOAD ON HIGHRAM1:" : "CORE B IDLE:", WHITE);
            for (unsigned rg = 0; rg < NREG; rg++) {
                l_init(&l); l_str(&l, " "); l_str(&l, regions[rg].name); while (l.n < 13) l_str(&l, " ");
                for (int dir = 0; dir < 2; dir++) {
                    for (unsigned m = 0; m < 4u; m++) {
                        uint32_t us = reach_us[ld][rg][dir][m];
                        if (us > 999u) us = 999u;
                        if (us < 100u) l_str(&l, " ");
                        if (us < 10u) l_str(&l, " ");
                        l_dec(&l, us, 1); l_str(&l, " ");
                    }
                    if (!dir) l_str(&l, "  ");
                }
                row(&l, WHITE);
            }
        }
        l_init(&l); l_str(&l, t_fs ? "TAKEN WHILE PLAYING " : "TAKEN WITHOUT AUDIO");
        if (t_fs) { l_dec(&l, t_fs, 1); l_str(&l, " HZ, RING "); l_str(&l, places[t_place].name); }
        row(&l, GREY);
    } else {
        stack_rows();
        row_s("LOG:", CYAN);
        uint32_t nlog = log_head < LOG_N ? log_head : LOG_N;
        uint32_t fit = row_y < PANEL_H - 12 ? (uint32_t)(PANEL_H - 12 - row_y) / 9u : 0u;
        if (nlog > fit) nlog = fit;
        for (uint32_t i = log_head - nlog; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    }
}

/* design_review D5: rows overwrite themselves (padded to full width on black), so the screen is cleared only when
   the page changes; otherwise just the rows below the last one drawn are cleared. Clearing the whole panel before
   every redraw showed as a flicker on the device (M10a R1). */
static void draw_page(void)
{
    static int last_page = -1, last_end = PANEL_H;
    if (page != last_page) {
        panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
        last_page = page;
        last_end = 0;
    }
    draw_page_rows();
    if (row_y < last_end)
        panel_fill(0, row_y, PANEL_W - 1, last_end - 1, BLACK);
    last_end = row_y < PANEL_H ? row_y : PANEL_H;
}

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
            if (e.type == INPUT_LONG && e.key == KEY_START) { if (!tests_running) cmd_tests = 1; continue; }
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_SELECT) page = (page + 1) % NPAGES;
            if (!playing || tests_running) continue;
            if (e.key == KEY_UP && cmd_rate < 0) cmd_rate = (int)((cur + 1u) % NRATES);
            if (e.key == KEY_DOWN && cmd_rate < 0) cmd_rate = (int)((cur + NRATES - 1u) % NRATES);
            if (e.key == KEY_RIGHT && cmd_place < 0) cmd_place = (int)((place + 1u) % NPLACE);
            if (e.key == KEY_LEFT && cmd_place < 0) cmd_place = (int)((place + NPLACE - 1u) % NPLACE);
            if (e.key == KEY_A && cmd_load < 0 && coreb_ok) cmd_load = !load_on;
            if (e.key == KEY_B && cmd_mute < 0) cmd_mute = !muted_dac;
        }
        uint32_t t = now_ms();
        if (force || t - last >= 500u) {
            draw_page();
            last = t;
        }
    }
}

/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_main[1536] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 1536, 12 };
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
    /* audio lines GPIO2_1, GPIO2_2, GPIO2_14, GPIO1_4 and GPIO0_12 as GPIO; driven only by the main task */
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
    k_task_create(&t_main, &main_def);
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
