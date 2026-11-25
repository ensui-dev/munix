/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M4N self-test: native-orientation panel writes (specs display_input.md open
 * question 17, test_images.md DI-17; driver rules from M4 / M4D).
 *
 * The whole 320 x 240 GRAM is written every time (76,800 pixels), in the
 * orientation a MADCTL value selects: with the row/column exchange bit (MV,
 * bit 5) the window is 320 columns x 240 rows, without it 240 x 320.
 * One pass, then a static screen (docs/m4n.md):
 *  1. MADCTL sweep: 8 values (MY bit 7, MX bit 6, MV bit 5), 4 s each: gradient
 *     (red along columns, green along rows), corner markers, a 1-pixel frame on
 *     the outermost GRAM rows / columns, the value as text at address (40, 40)
 *  2. 200 MHz, strobe 1/1/1 (M4D: about 4.65 ms per frame): bar animations,
 *     3 s each, in three write orders: screen order (0xA0), native order
 *     (0x00), native order reversed (0x80); a column band, then a row band
 *  3. beat test, native order: full frames alternating two greys at fixed
 *     periods 15.40 ... 16.40 ms, 4 s each; where the period matches the panel
 *     refresh the tear line stands still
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

#define MS K_TICKS_PER_MS

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D344E31u                /* "M4N1" */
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

void rk_irq6_handler(void)
{
    dma_status |= rk_dma_take();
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

/* ---- 1. MADCTL sweep ------------------------------------------------------------------- */
static void sweep_screen(uint8_t v)
{
    char a[12];
    set_madctl(v);
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++)
            fb[y * gw + x] = (uint16_t)(((x * 31 / (gw - 1)) << 11) | ((y * 63 / (gh - 1)) << 5) | 4u);
    fb_fill(0, 0, gw - 1, 0, WHITE);             /* 1-pixel frame on the outermost GRAM lines */
    fb_fill(0, gh - 1, gw - 1, gh - 1, WHITE);
    fb_fill(0, 0, 0, gh - 1, WHITE);
    fb_fill(gw - 1, 0, gw - 1, gh - 1, WHITE);
    fb_fill(2, 2, 25, 25, WHITE);                /* address (0, 0) */
    fb_fill(gw - 26, 2, gw - 3, 25, YELLOW);     /* (last column, 0) */
    fb_fill(2, gh - 26, 25, gh - 3, CYAN);       /* (0, last row) */
    fb_fill(gw - 26, gh - 26, gw - 3, gh - 3, MAGENTA);
    fb_fill(30, 2, 80, 6, WHITE);                /* arrow along increasing columns */
    fb_fill(2, 30, 6, 80, WHITE);                /* and along increasing rows */
    fb_text(40, 40, "MADCTL", WHITE, BLACK, 2);
    fb_text(40, 60, con_hex(a, v, 2), WHITE, BLACK, 3);
    flush_all();
}

/* ---- 2. bar animations in three write orders ---------------------------------------------- */
static uint32_t anim_frames[3][2];

static void animate(uint8_t v, int rowband, uint32_t ms, uint32_t *frames)
{
    set_madctl(v);
    int len = rowband ? gh : gw, bw = 16, pos = 0;
    fb_fill(0, 0, gw - 1, gh - 1, DGREY);
    uint32_t n = 0;
    k_time_t t0 = port_now();
    while (port_now() - t0 < ms * MS) {
        int old = pos;
        pos = (pos + 8) % (len - bw);
        if (rowband) {
            fb_fill(0, old, gw - 1, old + bw - 1, DGREY);
            fb_fill(0, pos, gw - 1, pos + bw - 1, WHITE);
        } else {
            fb_fill(old, 0, old + bw - 1, gh - 1, DGREY);
            fb_fill(pos, 0, pos + bw - 1, gh - 1, WHITE);
        }
        flush_all();
        n++;
    }
    *frames = n;
}

/* ---- 3. beat test ------------------------------------------------------------------------- */
static const uint16_t beat_p100[6] = { 1540, 1560, 1580, 1600, 1620, 1640 };   /* ms x 100 */
static uint32_t beat_late[6];

static void beat(unsigned k)
{
    char a[12], b[24];
    int n = 0;
    const char *q = "BEAT ";
    while (*q) b[n++] = *q++;
    con_dec(a, beat_p100[k] / 100u, 2);
    for (q = a; *q;) b[n++] = *q++;
    b[n++] = '.';
    con_dec(a, beat_p100[k] % 100u, 2);
    for (q = a; *q;) b[n++] = *q++;
    b[n++] = ' '; b[n++] = 'M'; b[n++] = 'S'; b[n] = 0;
    label(b, "TEAR STILL = MATCH");
    k_sleep(1000u * MS);

    set_madctl(0x00);
    uint32_t period = (uint32_t)beat_p100[k] * 240u;   /* ticks: ms x 100 x 24000 / 100 */
    k_time_t t0 = port_now(), next = t0;
    uint32_t i = 0;
    while (port_now() - t0 < 4000u * MS) {
        uint16_t c = (i & 1u) ? GREY_B : GREY_A;
        for (uint32_t j = 0; j < GRAM_PX; j++)
            fb[j] = c;
        k_time_t now = port_now();
        if (now < next)
            k_sleep((uint32_t)(next - now));
        else if (i && now - next > MS)          /* slot missed by more than 1 ms (not the first) */
            beat_late[k]++;
        flush_all();
        next += period;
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

static void put_line(int y, const char *s) { con_text(30, y, s, WHITE, BLACK, 1); }

static void test_entry(void *arg)
{
    (void)arg;
    char a[12];
    rk_vop_init();
    panel_init();
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    rk_dma_irq(DMA_CH, 1);
    rk_vop_timing(1, 1, 1);                      /* M4: right at 48 MHz */

    static const uint8_t sweep[8] = { 0x00, 0x40, 0x80, 0xC0, 0x20, 0x60, 0xA0, 0xE0 };
    for (unsigned i = 0; i < 8; i++) {
        sweep_screen(sweep[i]);
        k_sleep(4000u * MS);
    }

    int fast = 0;
    if (prev_phase != PHASE_PLL)
        fast = pll200() == RK_CLK_OK;
    else
        pll_result = 0xEEu;
    rk_vop_timing(1, 1, 1);                      /* M4D: right at 200 MHz too */

    static const uint8_t order[3] = { 0xA0, 0x00, 0x80 };
    static const char *names[3] = { "SCREEN ORDER A0", "NATIVE ORDER 00", "NATIVE REV 80" };
    for (unsigned m = 0; m < 3; m++) {
        label(names[m], "COLUMN BAR, ROW BAR");
        k_sleep(1000u * MS);
        animate(order[m], 0, 3000, &anim_frames[m][0]);
        animate(order[m], 1, 3000, &anim_frames[m][1]);
    }
    for (unsigned k = 0; k < 6; k++)
        beat(k);

    set_madctl(0xA0);
    rk_vop_timing(4, 16, 4);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    con_text(64, 8, "MUNIX M4N NATIVE ORDER", WHITE, BLACK, 1);
    put_line(24, "1 MADCTL 00 40 80 C0 20 60 A0 E0");
    put_line(36, "2 BARS A0 / 00 / 80, FRAMES:");
    for (unsigned m = 0; m < 3; m++) {
        int x = con_text(42, 48 + (int)m * 10, con_hex(a, order[m], 2), WHITE, BLACK, 1);
        x = con_text(x + 12, 48 + (int)m * 10, con_dec(a, anim_frames[m][0], 4), WHITE, BLACK, 1);
        con_text(x + 12, 48 + (int)m * 10, con_dec(a, anim_frames[m][1], 4), WHITE, BLACK, 1);
    }
    put_line(84, "3 BEAT 15.40-16.40 MS, LATE:");
    for (unsigned k = 0; k < 6; k++)
        con_text(42 + (int)k * 36, 96, con_dec(a, beat_late[k], 3), WHITE, BLACK, 1);
    int x = con_text(30, 116, "PLL ", WHITE, BLACK, 1);
    x = con_text(x, 116, con_hex(a, pll_result, 2), WHITE, BLACK, 1);
    x = con_text(x, 116, fast ? " 200MHZ" : " 48MHZ", WHITE, BLACK, 1);
    x = con_text(x, 116, " PREV ", WHITE, BLACK, 1);
    con_text(x, 116, con_hex(a, prev_code, 2), WHITE, BLACK, 1);
    x = con_text(30, 128, "DMA ERR ", WHITE, BLACK, 1);
    x = con_text(x, 128, con_dec(a, dma_errors, 1), WHITE, BLACK, 1);
    x = con_text(x, 128, " TO ", WHITE, BLACK, 1);
    con_text(x, 128, con_dec(a, dma_timeouts, 1), WHITE, BLACK, 1);
    con_text(120, 150, "DONE", WHITE, BLACK, 2);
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
