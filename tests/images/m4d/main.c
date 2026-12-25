/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M4 part 2 self-test: DMA display flushes (specs architecture.md § 11 M4;
 * test_images.md T2 steps 5b-d, 6; display_input.md § DMAC1, DI-4, DI-15).
 *
 * One pass, then a static result screen (docs/m4d.md):
 *  1. panel up as in M4 (driver rules from the M4 runs), backlight on
 *  2. 48 MHz: full-frame DMA flush times at four strobe widths, with the CPU
 *     time left free during the flush (a low-priority spinner task counts);
 *     a 40-row band flush; the same frame by CPU stores for comparison
 *  3. tearing: a bar moving 8 px per frame, full-frame flushes as fast as
 *     possible (vertical, then horizontal), then horizontal with dirty-band
 *     flushes; frames per second
 *  4. guarded: system clock 48 -> 200 MHz (stock PLL factors, APB / 8, SRAM
 *     response cycles); frame times at five strobe widths; a vertical-bar
 *     animation at the stock rule's timing. A hang there is recorded in
 *     PMU-SRAM and the next boot skips this step.
 *  5. result screen, composed in the frame buffer: write-mode bands flushed by
 *     DMA in their own modes, every number, one patch per 200 MHz strobe
 *     width flushed at that width
 * Never touches storage. Times in TIMER ch1 ticks (24 MHz), shown in us.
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
#define US K_TICKS_PER_US
#define W  PANEL_W
#define H  PANEL_H

/* ---- PMU-SRAM record (survives resets) --------------------------------------- */
#define PERSIST_MAGIC 0x4D344431u                /* "M4D1" */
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

/* ---- colours ------------------------------------------------------------------ */
#define BLACK   RGB565(0, 0, 0)
#define WHITE   RGB565(255, 255, 255)
#define RED     RGB565(255, 0, 0)
#define GREEN   RGB565(0, 255, 0)
#define BLUE    RGB565(0, 0, 255)
#define YELLOW  RGB565(255, 255, 0)
#define DGREY   RGB565(64, 64, 64)

/* ---- frame buffer: natural layout (pixel x at fb[y * W + x]) ------------------- */
static uint16_t fb[W * H] __attribute__((aligned(4)));
static struct rk_dma_lli lli[12];

static void fb_fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            fb[y * W + x] = c;
}

static int fb_text(int x, int y, const char *s, uint16_t fg, uint16_t bg)
{
    for (; *s; s++, x += 6) {
        unsigned ch = (unsigned char)*s;
        const uint8_t *g = console_font5x7[(ch >= 0x20u && ch <= 0x7Eu ? ch : '?') - 0x20u];
        if (x < 0 || x + 6 > W || y < 0 || y + 8 > H)
            continue;
        for (int r = 0; r < 8; r++)
            for (int c = 0; c < 6; c++)
                fb[(y + r) * W + x + c] =
                    r < 7 && c < 5 && ((g[r] >> (4 - c)) & 1u) ? fg : bg;
    }
    return x;
}

static int txt(int x, int y, const char *s) { return fb_text(x, y, s, WHITE, BLACK); }

static int num(int x, int y, uint32_t v, int width)
{
    char a[12];
    return txt(x, y, con_dec(a, v, width));
}

/* swap the two pixels of every 32-bit word in rows y0..y1 (stock DMA layout) */
static void fb_swap_rows(int y0, int y1)
{
    uint32_t *p = (uint32_t *)(void *)&fb[y0 * W];
    for (uint32_t n = (uint32_t)(y1 - y0 + 1) * W / 2u; n--; p++)
        *p = (*p >> 16) | (*p << 16);
}

/* ---- DMA flush ----------------------------------------------------------------- */
#define DMA_CH   0u
#define EV_DMA   0x1u
#define EV_SPIN  0x1u

static struct k_task t_test, t_spin;
static volatile uint32_t dma_status;
static uint32_t dma_errors, dma_timeouts;

/* the DMA driver's completion hook (IRQ 6) */
static void dma_done(unsigned ch, int err)
{
    dma_status |= err ? 0x100u << ch : 1u << ch;
    k_signal(&t_test, EV_DMA);
}

/* spinner: counts while spin_on is set; measures the CPU time a flush leaves free */
static volatile uint32_t spin_on, spin_count;

static void spin_entry(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t got;
        k_wait(EV_SPIN, K_FOREVER, &got);
        while (spin_on)
            spin_count++;
    }
}

struct ftime { uint32_t dma, total, spins; };

/* rows y0..y1, mode PIX32 / PIX32_HWS (32-bit items) or PIX16 (16-bit items) */
static int flush(int y0, int y1, enum rk_vop_mode m, int spin, struct ftime *ft)
{
    struct rk_dma_m2p p = {
        .dst = RK_VOP_BASE + VOP_MCU_DATA, .request = 14u,
        .width = m == RK_VOP_PIX16 ? RK_DMA_W16 : RK_DMA_W32, .msize = 3u,
    };
    uint32_t px = (uint32_t)(y1 - y0 + 1) * W;
    uint32_t items = m == RK_VOP_PIX16 ? px : px / 2u;
    panel_window(0, y0, W - 1, y1);
    rk_vop_mode(m);
    uint32_t got;
    k_wait(EV_DMA, K_NOWAIT, &got);              /* drop a stale event */
    dma_status = 0;
    if (spin) {
        spin_count = 0;
        spin_on = 1;
        k_signal(&t_spin, EV_SPIN);
    }
    k_time_t t0 = port_now();
    int r = rk_dma_m2p_start(DMA_CH, &p, &fb[y0 * W], items, lli, 12);
    if (r == RK_DMA_OK && k_wait(EV_DMA, 200u * MS, &got) != K_OK) {
        rk_dma_abort(DMA_CH);
        dma_timeouts++;
        r = RK_DMA_ETIMEOUT;
    }
    k_time_t t1 = port_now();
    spin_on = 0;
    if (dma_status & (1u << (8 + DMA_CH))) {
        dma_errors++;
        r = RK_DMA_EERROR;
    }
    rk_vop_drain(24000u);
    k_time_t t2 = port_now();
    rk_vop_mode(RK_VOP_PIX16);
    if (ft) {
        ft->dma = (uint32_t)(t1 - t0);
        ft->total = (uint32_t)(t2 - t0);
        ft->spins = spin_count;
    }
    return r;
}

/* spinner counts per 1000 ticks with nothing else running */
static uint32_t spin_rate(void)
{
    spin_count = 0;
    spin_on = 1;
    k_signal(&t_spin, EV_SPIN);
    k_time_t t0 = port_now();
    k_sleep(10u * MS);
    spin_on = 0;
    uint32_t t = (uint32_t)(port_now() - t0);
    return (uint32_t)((uint64_t)spin_count * 1000u / (t ? t : 1u));
}

static uint32_t free_pct(const struct ftime *ft, uint32_t rate)
{
    if (!rate || !ft->dma)
        return 0;
    uint64_t v = (uint64_t)ft->spins * 1000u * 100u / ((uint64_t)rate * ft->dma);
    return v > 100u ? 100u : (uint32_t)v;
}

/* CPU-store frame (two-phase), for comparison */
static uint32_t cpu_frame(void)
{
    panel_window(0, 0, W - 1, H - 1);
    k_time_t t0 = port_now();
    for (uint32_t i = 0; i < W * H; i++)
        rk_vop_data(fb[i]);
    rk_vop_drain(24000u);
    return (uint32_t)(port_now() - t0);
}

/* ---- results ---------------------------------------------------------------------- */
static const uint8_t t48[4][3] = { {1, 1, 1}, {1, 2, 1}, {1, 4, 1}, {1, 8, 1} };
static const uint8_t t200[5][3] = { {1, 2, 1}, {1, 1, 1}, {1, 4, 1}, {2, 8, 2}, {4, 16, 4} };
static struct ftime f48[4], f200[5], fband;
static uint32_t free48[4], rate48, cpu48, cpu200;
static uint32_t fps_v, fps_h, fps_band, fps_v200;
static uint32_t pll_lock, sys_hz_before, sys_hz_after, pll_result = 0xFFu;   /* FF = not run */
static uint32_t loop_before, loop_after;

static void timing(const uint8_t t[3]) { rk_vop_timing(t[0], t[1], t[2]); }

/* pattern for timing runs: grey ramp, so a wrong frame is visible too */
static void fb_pattern(void)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            fb[y * W + x] = (uint16_t)(((x >> 3) << 11) | ((y >> 2) << 5) | (31 - (x >> 3)));
}

/* bar animation: `dir` 0 vertical bar moving right, 1 horizontal bar moving down;
 * band = flush only the rows that changed. Returns frames per 10 s. */
static uint32_t animate(int dir, int band, uint32_t ms)
{
    fb_fill(0, 0, W - 1, H - 1, DGREY);
    flush(0, H - 1, RK_VOP_PIX32_HWS, 0, 0);
    int pos = 0, len = dir ? H : W, bw = 16;
    uint32_t frames = 0;
    k_time_t t0 = port_now();
    while (port_now() - t0 < ms * MS) {
        int old = pos;
        pos = (pos + 8) % (len - bw);
        if (dir) {
            fb_fill(0, old, W - 1, old + bw - 1, DGREY);
            fb_fill(0, pos, W - 1, pos + bw - 1, WHITE);
        } else {
            fb_fill(old, 0, old + bw - 1, H - 1, DGREY);
            fb_fill(pos, 0, pos + bw - 1, H - 1, WHITE);
        }
        if (band && dir) {
            int a = old < pos ? old : pos, b = (old > pos ? old : pos) + bw - 1;
            flush(a, b, RK_VOP_PIX32_HWS, 0, 0);
        } else {
            flush(0, H - 1, RK_VOP_PIX32_HWS, 0, 0);
        }
        frames++;
    }
    uint32_t t = (uint32_t)(port_now() - t0);
    return (uint32_t)((uint64_t)frames * 10u * 24000000u / (t ? t : 1u));
}

/* busy loop of fixed length, timed: core clock ratio before / after */
static uint32_t loop_time(void)
{
    k_time_t t0 = port_now();
    for (volatile uint32_t i = 0; i < 200000u; i++) {
    }
    return (uint32_t)(port_now() - t0);
}

static void measure48(void)
{
    fb_pattern();
    rate48 = spin_rate();
    for (unsigned k = 0; k < 4; k++) {
        timing(t48[k]);
        flush(0, H - 1, RK_VOP_PIX32_HWS, 1, &f48[k]);
        free48[k] = free_pct(&f48[k], rate48);
    }
    timing(t48[0]);
    flush(0, 39, RK_VOP_PIX32_HWS, 0, &fband);
    cpu48 = cpu_frame();
}

static int pll200(void)
{
    static const struct rk_clk_cfg c200 = {
        .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100,     /* stock: VCO 400 MHz */
        .core_div = 1, .apb_log2 = 3,     /* hclk 200, pclk 25 MHz (stock /4 = 50 MHz would halve the WDT timeout) */
    };
    sys_hz_before = rk_clk_sys_hz();
    loop_before = loop_time();
    rk_vop_timing(4, 16, 4);                     /* safe at 200 MHz before the switch */
    persist->phase = PHASE_PLL;
    cpu_dsb();
    uint32_t c = port_crit_enter();
    int r = rk_clk_set(&c200, &pll_lock);
    port_crit_exit(c);
    persist->phase = 0;
    cpu_dsb();
    pll_result = (uint32_t)(r < 0 ? -r : r);
    sys_hz_after = rk_clk_sys_hz();
    loop_after = loop_time();
    return r;
}

static void measure200(void)
{
    fb_pattern();
    for (unsigned k = 0; k < 5; k++) {
        timing(t200[k]);
        flush(0, H - 1, RK_VOP_PIX32_HWS, 0, &f200[k]);
    }
    timing(t200[0]);
    cpu200 = cpu_frame();
    fps_v200 = animate(0, 0, 3000);
    rk_vop_timing(4, 16, 4);
}

/* write-mode band: bars + 1-pixel red/blue column strip, rows y..y+15 */
static void fb_band(int y, const char *label)
{
    static const uint16_t bars[4] = { RED, GREEN, BLUE, WHITE };
    txt(24, y + 4, label);
    for (int b = 0; b < 4; b++)
        fb_fill(80 + b * 48, y, 80 + b * 48 + 47, y + 9, bars[b]);
    for (int x = 80; x < 272; x++)
        for (int r = y + 11; r <= y + 15; r++)
            fb[r * W + x] = x & 1 ? BLUE : RED;
}

static int fps_txt(int x, int y, uint32_t f10)
{
    x = num(x, y, f10 / 10u, 1);
    x = txt(x, y, ".");
    return num(x, y, f10 % 10u, 1);
}

static void compose_and_show(int have200)
{
    char a[12];
    fb_fill(0, 0, W - 1, H - 1, BLACK);
    txt(64, 4, "MUNIX M4D DMA FLUSH TEST");
    fb_band(16, "A HWS");
    fb_band(34, "B STK");
    fb_band(52, "C W16");

    int y = 72;
    txt(30, y, "48MHZ FULL FRAME DMA  US   CPU FREE");
    for (unsigned k = 0; k < 4; k++) {
        y += 9;
        int x = num(30, y, t48[k][0], 1); x = txt(x, y, "/");
        x = num(x, y, t48[k][1], 1); x = txt(x, y, "/");
        num(x, y, t48[k][2], 1);
        num(84, y, f48[k].total / US, 6);
        num(150, y, free48[k], 3);
        txt(168, y, "%");
    }
    y += 10;
    int x = txt(30, y, "BAND40 ");
    x = num(x, y, fband.total / US, 5);
    x = txt(x, y, "US  CPU ");
    x = num(x, y, cpu48 / US, 5);
    txt(x, y, "US");
    y += 9;
    x = txt(30, y, "FPS V ");
    x = fps_txt(x, y, fps_v);
    x = txt(x, y, " H ");
    x = fps_txt(x, y, fps_h);
    x = txt(x, y, " BAND ");
    fps_txt(x, y, fps_band);

    y += 10;
    x = txt(30, y, "PLL ");
    x = txt(x, y, con_hex(a, pll_result, 2));
    x = txt(x, y, " LOCK ");
    x = num(x, y, pll_lock / US, 4);
    x = txt(x, y, "US SYS ");
    x = num(x, y, sys_hz_after / 1000000u, 3);
    x = txt(x, y, " LOOP ");
    num(x, y, loop_after ? loop_before * 100u / loop_after : 0u, 3);
    y += 9;
    x = txt(30, y, have200 ? "200MHZ CPU " : "200MHZ SKIPPED");
    if (have200) {
        x = num(x, y, cpu200 / US, 5);
        x = txt(x, y, "US FPS V ");
        fps_txt(x, y, fps_v200);
    }
    int ypatch = y + 10;                         /* 5 patch rows, 10 px each */
    for (unsigned k = 0; k < 5; k++) {
        int yy = ypatch + (int)k * 10;
        x = num(30, yy, t200[k][0], 1); x = txt(x, yy, "/");
        x = num(x, yy, t200[k][1], 2); x = txt(x, yy, "/");
        num(x, yy, t200[k][2], 1);
        num(84, yy, f200[k].total / US, 6);
        static const uint16_t bars[4] = { RED, GREEN, BLUE, WHITE };
        for (int b = 0; b < 4; b++)
            fb_fill(136 + b * 30, yy, 136 + b * 30 + 27, yy + 7, bars[b]);
    }
    y = ypatch + 52;
    x = txt(40, y, "PREV ");
    x = txt(x, y, con_hex(a, prev_code, 2));
    x = txt(x, y, " DMA ERR ");
    x = num(x, y, dma_errors, 1);
    x = txt(x, y, " TO ");
    x = num(x, y, dma_timeouts, 1);
    txt(x + 12, y, "DONE");

    /* 1. everything at the safe timing */
    rk_vop_timing(4, 16, 4);
    flush(0, H - 1, RK_VOP_PIX32_HWS, 0, 0);
    if (dma_errors || dma_timeouts) {
        cpu_frame();                             /* DMA broken: show the results by CPU stores */
        return;
    }
    /* 2. bands A / B / C again, each in its own write mode */
    flush(16, 31, RK_VOP_PIX32_HWS, 0, 0);
    fb_swap_rows(34, 49);
    flush(34, 49, RK_VOP_PIX32, 0, 0);
    fb_swap_rows(34, 49);
    flush(52, 67, RK_VOP_PIX16, 0, 0);
    /* 3. each 200 MHz patch row at its own strobe width */
    if (have200) {
        for (unsigned k = 0; k < 5; k++) {
            int yy = ypatch + (int)k * 10;
            timing(t200[k]);
            flush(yy, yy + 7, RK_VOP_PIX32_HWS, 0, 0);
        }
        rk_vop_timing(4, 16, 4);
    }
}

/* ---- tasks ---------------------------------------------------------------------- */
static uint32_t s_test[512] __attribute__((aligned(8)));
static uint32_t s_spin[128] __attribute__((aligned(8)));

static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    panel_fill(0, 0, W - 1, H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    rk_dma_on_done(DMA_CH, dma_done);

    measure48();
    timing(t48[0]);
    fps_v = animate(0, 0, 4000);
    fps_h = animate(1, 0, 4000);
    fps_band = animate(1, 1, 4000);

    int have200 = 0;
    if (prev_phase == PHASE_PLL) {
        pll_result = 0xEEu;                      /* hung here on the previous boot: skipped */
    } else {
        have200 = pll200() == RK_CLK_OK;
        if (have200)
            measure200();
    }
    compose_and_show(have200);
    k_exit();
}

void rk_irq8_handler(void)
{
    record(0x10);                                /* watchdog pre-warning */
    REG32(NVIC_ICER(0)) = 1u << 8;
}

static const struct k_task_def defs[] = {
    { "test", test_entry, 0, s_test, 512, 20 },
    { "spin", spin_entry, 0, s_spin, 128, 2 },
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
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);   /* GPIO2_A4, A5, A7 = gpio */
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);    /* force_jtag off */
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);   /* GPIO2_B6 / B7 = gpio */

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
    k_task_create(&t_spin, &defs[1]);

    REG8(NVIC_IPR_BYTE(RK_DMA_IRQ)) = 0x80u;      /* kernel-aware band */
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
