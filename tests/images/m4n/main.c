/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M4N self-test: native-orientation panel writes (specs display_input.md open
 * question 17, test_images.md DI-17; driver rules from M4 / M4D).
 *
 * Revision 2 (docs/m4n.md; R1 answered the geometry, the scan axis and the
 * period). The whole GRAM is written every time, in the orientation MADCTL
 * selects. Backlight dimmed (PWM, ~30 % on) for the camera.
 *  1. off-glass stripes, native order 0x00: 8-row stripes in a 4-colour cycle
 *     with their row number, row 295 white, row 296 magenta (12 s, photo)
 *  2. slow beat, 200 MHz, strobe 1/1/1: one update per period, a horizontal
 *     screen bar (a physical-column band) stepped 8 px per update, 8 s each:
 *     with the scan (0x00) at 16.60 / 16.66 / 16.68 / 16.70 / 16.76 ms, then
 *     against the scan (0x80) at 16.68 ms
 * A hang in the clock change is recorded in PMU-SRAM; the next boot stays at
 * 48 MHz (the M4D timings at 48 MHz are slower than one refresh, so step 2
 * then shows less). Never touches storage.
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
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/rk_clk.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/rk_pwm.h"

#define MS K_TICKS_PER_MS

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D344E32u                /* "M4N2" */
#define PHASE_PLL     5u
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)0x03090000u;
static uint32_t prev_code, prev_phase;

static void record(uint32_t code)
{
    persist->magic = PERSIST_MAGIC;
    persist->code = code;
    cpu_dsb();
}

/* ---- colours ---------------------------------------------------------------------- */
#define BLACK   RGB565(0, 0, 0)
#define WHITE   RGB565(255, 255, 255)
#define RED     RGB565(255, 0, 0)
#define GREEN   RGB565(0, 255, 0)
#define BLUE    RGB565(0, 0, 255)
#define YELLOW  RGB565(255, 255, 0)
#define CYAN    RGB565(0, 255, 255)
#define MAGENTA RGB565(255, 0, 255)
#define DGREY   RGB565(64, 64, 64)
#define GREY_A  RGB565(80, 80, 80)
#define GREY_B  RGB565(176, 176, 176)

/* ---- the GRAM image, in the current orientation ------------------------------------ */
#define GRAM_PX (320 * 240)
static uint16_t fb[GRAM_PX] __attribute__((aligned(4)));
static struct rk_dma_lli lli[12];
static int gw = 320, gh = 240;                   /* window size for the current MADCTL */
static uint8_t madctl = 0xA0;

static void fb_fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            fb[y * gw + x] = c;
}

static void fb_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int sc)
{
    for (; *s; s++, x += 6 * sc) {
        unsigned ch = (unsigned char)*s;
        const uint8_t *g = console_font5x7[(ch >= 0x20u && ch <= 0x7Eu ? ch : '?') - 0x20u];
        if (x < 0 || x + 6 * sc > gw || y < 0 || y + 8 * sc > gh)
            continue;
        for (int r = 0; r < 8 * sc; r++)
            for (int c = 0; c < 6 * sc; c++)
                fb[(y + r) * gw + x + c] =
                    r / sc < 7 && c / sc < 5 && ((g[r / sc] >> (4 - c / sc)) & 1u) ? fg : bg;
    }
}

/* ---- panel orientation and DMA flush of the whole GRAM ------------------------------ */
#define DMA_CH   0u
#define EV_DMA   0x1u
static struct k_task t_test;
static volatile uint32_t dma_status;
static uint32_t dma_errors, dma_timeouts;

/* the DMA driver's completion hook (IRQ 6) */
static void dma_done(unsigned ch, int err)
{
    dma_status |= err ? 0x100u << ch : 1u << ch;
    k_signal(&t_test, EV_DMA);
}

static void set_madctl(uint8_t v)
{
    madctl = v;
    gw = (v & 0x20u) ? 320 : 240;
    gh = (v & 0x20u) ? 240 : 320;
    rk_vop_mode(RK_VOP_BYTE);
    rk_vop_cmd(0x36);                            /* MADCTL */
    rk_vop_data(v);
    rk_vop_mode(RK_VOP_PIX16);
}

/* whole GRAM, four-phase with the swap bit (natural layout); returns ticks */
static uint32_t flush_all(void)
{
    struct rk_dma_m2p p = {
        .dst = RK_VOP_BASE + VOP_MCU_DATA, .request = 14u, .width = RK_DMA_W32, .msize = 3u,
    };
    panel_window_raw(0, 0, gw - 1, gh - 1);
    rk_vop_mode(RK_VOP_PIX32_HWS);
    uint32_t got;
    k_wait(EV_DMA, K_NOWAIT, &got);
    dma_status = 0;
    k_time_t t0 = port_now();
    if (rk_dma_m2p_start(DMA_CH, &p, fb, GRAM_PX / 2u, lli, 12) == RK_DMA_OK &&
        k_wait(EV_DMA, 200u * MS, &got) != K_OK) {
        rk_dma_abort(DMA_CH);
        dma_timeouts++;
    }
    if (dma_status & (1u << (8 + DMA_CH)))
        dma_errors++;
    rk_vop_drain(24000u);
    uint32_t t = (uint32_t)(port_now() - t0);
    rk_vop_mode(RK_VOP_PIX16);
    return t;
}

/* a label screen in the normal orientation (CPU path, logical coordinates) */
static void label(const char *a, const char *b)
{
    set_madctl(0xA0);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    con_text(40, 100, a, WHITE, BLACK, 2);
    if (b)
        con_text(40, 124, b, YELLOW, BLACK, 2);
}

/* ---- backlight dimmed for the camera ------------------------------------------------------- */
static void backlight_dim(uint32_t pclk_hz)
{
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0300u, 0x0100u);   /* GPIO2_A4 = pwm0_out */
    rk_pwm_start(0, 0, pclk_hz, 15000u, 700u, 0);             /* DUTY = off time: ~30 % on */
}

/* ---- 1. off-glass stripes, native order 0x00 (physical row = logical row) ---------------------- */
static void stripes(void)
{
    static const uint16_t cyc[4] = { RED, GREEN, BLUE, WHITE };
    char a[12];
    set_madctl(0x00);                            /* 240 columns x 320 rows */
    for (int r = 0; r < gh; r++) {
        uint16_t c = cyc[(r / 8) & 3];
        for (int x = 0; x < gw; x++)
            fb[r * gw + x] = c;
    }
    for (int r = 0; r < gh; r += 8)              /* row number inside each stripe, from column 60 */
        fb_text(60, r, con_dec(a, (uint32_t)r, 3), BLACK, cyc[(r / 8) & 3], 1);
    fb_fill(0, 295, gw - 1, 295, WHITE);         /* last visible row (predicted) */
    fb_fill(0, 296, gw - 1, 296, MAGENTA);       /* first off-glass row (predicted) */
    flush_all();
}

/* ---- 2. slow beat: a scan-crossing bar stepped once per period --------------------------------- */
#define BEATS 6
static const uint16_t beat_p100[BEATS] = { 1660, 1666, 1668, 1670, 1676, 1668 };  /* ms x 100 */
static const uint8_t beat_mad[BEATS] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x80 };
static uint32_t beat_late[BEATS];

static void beat(unsigned k)
{
    char a[12], b[28];
    int n = 0;
    const char *q = beat_mad[k] ? "AGAINST " : "WITH ";
    while (*q) b[n++] = *q++;
    con_dec(a, beat_p100[k] / 100u, 2);
    for (q = a; *q;) b[n++] = *q++;
    b[n++] = '.';
    con_dec(a, beat_p100[k] % 100u, 2);
    for (q = a; *q;) b[n++] = *q++;
    b[n++] = ' '; b[n++] = 'M'; b[n++] = 'S'; b[n] = 0;
    label(b, beat_mad[k] ? "WRITE AGAINST SCAN" : "WRITE WITH SCAN");
    k_sleep(1000u * MS);

    set_madctl(beat_mad[k]);                     /* 240 x 320: physical column = screen y */
    uint32_t period = (uint32_t)beat_p100[k] * 240u;
    int pos = 0, bw = 24;
    k_time_t t0 = port_now(), next = t0;
    uint32_t i = 0;
    while (port_now() - t0 < 8000u * MS) {
        /* dark field, white band across all physical rows (a horizontal screen
         * bar): every row is the same, so build row 0 and copy it by words */
        for (int x = 0; x < gw; x++)
            fb[x] = (x >= pos && x < pos + bw) ? WHITE : DGREY;
        const uint32_t *src = (const uint32_t *)(const void *)fb;
        uint32_t *dst = (uint32_t *)(void *)&fb[gw];
        for (int r = 1; r < gh; r++)
            for (int w = 0; w < gw / 2; w++)
                *dst++ = src[w];
        k_time_t now = port_now();
        if (now < next)
            k_sleep((uint32_t)(next - now));
        else if (i && now - next > MS)
            beat_late[k]++;
        flush_all();
        next += period;
        pos = (pos + 8) % (gw - bw);
        i++;
    }
}

/* ---- clock --------------------------------------------------------------------------------- */
static uint32_t pll_result = 0xFFu;

static int pll200(void)
{
    static const struct rk_clk_cfg c200 = {
        .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3,
    };
    rk_vop_timing(4, 16, 4);
    persist->phase = PHASE_PLL;
    cpu_dsb();
    uint32_t c = port_crit_enter();
    int r = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    persist->phase = 0;
    cpu_dsb();
    pll_result = (uint32_t)(r < 0 ? -r : r);
    return r;
}

/* ---- tasks ---------------------------------------------------------------------------------- */
static uint32_t s_test[512] __attribute__((aligned(8)));

static void test_entry(void *arg)
{
    (void)arg;
    char a[12];
    rk_vop_init();
    panel_init();
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    backlight_dim(24000000u);                    /* pclk 24 MHz under the loader clocks */
    rk_dmac1_init();
    rk_dma_on_done(DMA_CH, dma_done);
    rk_vop_timing(1, 1, 1);

    int fast = 0;
    if (prev_phase != PHASE_PLL)
        fast = pll200() == RK_CLK_OK;
    else
        pll_result = 0xEEu;
    if (fast)
        backlight_dim(25000000u);                /* pclk 25 MHz after the switch */
    rk_vop_timing(1, 1, 1);

    label("OFF-GLASS STRIPES", "PHOTO NOW, 12 S");
    k_sleep(1500u * MS);
    stripes();
    k_sleep(12000u * MS);

    for (unsigned k = 0; k < BEATS; k++)
        beat(k);

    set_madctl(0xA0);
    rk_vop_timing(4, 16, 4);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    con_text(64, 8, "MUNIX M4N R2", WHITE, BLACK, 1);
    con_text(30, 24, "1 STRIPES, ROWS 295 WHITE 296 MAGENTA", WHITE, BLACK, 1);
    con_text(30, 36, "2 BEAT WITH SCAN 16.60 .66 .68 .70 .76", WHITE, BLACK, 1);
    con_text(30, 46, "  AGAINST SCAN 16.68   LATE:", WHITE, BLACK, 1);
    for (unsigned k = 0; k < BEATS; k++)
        con_text(42 + (int)k * 36, 58, con_dec(a, beat_late[k], 3), WHITE, BLACK, 1);
    int x = con_text(30, 76, "PLL ", WHITE, BLACK, 1);
    x = con_text(x, 76, con_hex(a, pll_result, 2), WHITE, BLACK, 1);
    x = con_text(x, 76, fast ? " 200MHZ" : " 48MHZ", WHITE, BLACK, 1);
    x = con_text(x, 76, " PREV ", WHITE, BLACK, 1);
    con_text(x, 76, con_hex(a, prev_code, 2), WHITE, BLACK, 1);
    x = con_text(30, 88, "DMA ERR ", WHITE, BLACK, 1);
    x = con_text(x, 88, con_dec(a, dma_errors, 1), WHITE, BLACK, 1);
    x = con_text(x, 88, " TO ", WHITE, BLACK, 1);
    con_text(x, 88, con_dec(a, dma_timeouts, 1), WHITE, BLACK, 1);
    con_text(120, 110, "DONE", WHITE, BLACK, 2);
    k_exit();
}

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
}

static const struct k_task_def defs[] = {
    { "test", test_entry, 0, s_test, 512, 20 },
};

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

    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        persist->boots++;
    } else {
        prev_code = 0;
        prev_phase = 0;
        persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &defs[0]);

    REG8(NVIC_IPR_BYTE(RK_DMA_IRQ)) = 0x80u;
    REG32(NVIC_ICPR(0)) = 1u << RK_DMA_IRQ;
    REG32(NVIC_ISER(0)) = 1u << RK_DMA_IRQ;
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
