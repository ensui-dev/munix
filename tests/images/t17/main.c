/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T17: MUNIX Sans on the device (D-027, D-030). Every font the themes use (generated for this product and board:
 * glyph bits in the frame buffer's column order) drawn through a ui/core canvas straight into the display service's
 * frame buffer, then flushed. Each line shows the font and how long one draw of the 26-character sample took
 * on a known background (ui_text_bg: the UI's case), in microseconds, the mean of 32 draws into a scratch area
 * cleared before each; the blending path (ui_text) is measured too and kept in us_x100. 200 MHz.
 * Keys: A = the retro colours (yellow on indigo), B = the light theme's colours, any other = dark.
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
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_dmac.h"
#include "munix/disp.h"
#include "munix/rk_clk.h"
#include "munix/ui_font.h"
#include "munix/ui_fonts_gen.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u

static uint16_t *const fbuf = (uint16_t *)CFG_BUF_T17_FB_BASE;
_Static_assert(CFG_BUF_T17_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static const struct { const struct ui_font *f; const char *name; } fonts[] = {
    { &ui_font_smooth_11, "smooth 11" }, { &ui_font_smooth_13, "smooth 13" }, { &ui_font_smooth_13b, "smooth 13b" },
    { &ui_font_smooth_17b, "smooth 17b" }, { &ui_font_pixel_12, "pixel 12" }, { &ui_font_pixel_14, "pixel 14" },
    { &ui_font_pixel_12b, "pixel 12b" }, { &ui_font_pixel_14b, "pixel 14b" }, { &ui_font_pixel_16b, "pixel 16b" },
};
#define NF (sizeof fonts / sizeof fonts[0])
static const char sample[] = "Morning Light \xc2\xb7 4:05 \xe2\x80\xa6";
static uint32_t us_x100[NF], bg_x100[NF];
static uint16_t bg = 0x0841, fg = 0xFFFF, dim = 0x8C51;

static void fmt(char *b, const char *name, uint32_t v)
{
    int n = 0;
    while (name[n]) { b[n] = name[n]; n++; }
    b[n++] = ' ';
    char d[12];
    const char *s = con_dec(d, v / 100u, 0);
    while (*s) b[n++] = *s++;
    b[n++] = '.';
    b[n++] = (char)('0' + v / 10u % 10u);
    b[n++] = (char)('0' + v % 10u);
    b[n++] = ' '; b[n++] = 'u'; b[n++] = 's';
    b[n] = 0;
}

static void page(void)
{
    struct ui_canvas c;
    ui_canvas_columns_rtl(&c, disp_fb(), DISP_W, DISP_H);
    /* the time per draw: a scratch band at the bottom, cleared before each draw */
    for (unsigned i = 0; i < NF; i++) {
        uint32_t total = 0;
        for (int r = 0; r < 32; r++) {
            disp_fill(0, 214, DISP_W - 1, DISP_H - 1, bg);
            k_time_t t0 = port_now();
            ui_text(&c, 40, 214, sample, fonts[i].f, fg);
            total += (uint32_t)(port_now() - t0);
        }
        us_x100[i] = (uint32_t)((uint64_t)total * 100u / 32u / K_TICKS_PER_US);
        total = 0;
        for (int r = 0; r < 32; r++) {
            disp_fill(0, 214, DISP_W - 1, DISP_H - 1, bg);
            k_time_t t0 = port_now();
            ui_text_bg(&c, 40, 214, sample, fonts[i].f, fg, bg);
            total += (uint32_t)(port_now() - t0);
        }
        bg_x100[i] = (uint32_t)((uint64_t)total * 100u / 32u / K_TICKS_PER_US);
    }
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, bg);
    int y = 22;
    for (unsigned i = 0; i < NF; i++) {
        char lab[40];
        fmt(lab, fonts[i].name, bg_x100[i]);
        int x = 30 + ui_text_bg(&c, 30, y, sample, fonts[i].f, fg, bg) + 6;
        ui_text(&c, x, y + fonts[i].f->ascent - ui_font_smooth_11.ascent, lab, &ui_font_smooth_11, dim);
        y += fonts[i].f->line_h + 4;
    }
    ui_text(&c, 160, 2, "MUNIX Sans", &ui_font_smooth_13b, fg);
    ui_text(&c, 200, 184, "Ag", &ui_font_pixel_32b, fg);
    ui_text(&c, 240, 184, "Ag", &ui_font_smooth_24b, fg);
    disp_touch(0, DISP_W - 1);
    disp_flush();
}

static struct k_task t_ui;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    disp_init(fbuf, 0, 11);
    page();
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 1000u * MS, &got);
        struct input_event e;
        int redraw = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS)
                continue;
            if (e.key == KEY_A) { bg = 0x18E7; fg = 0xFEEC; dim = 0xC618; }           /* retro: indigo, yellow */
            else if (e.key == KEY_B) { bg = 0xF7BE; fg = 0x18C3; dim = 0x738E; }      /* light */
            else { bg = 0x0841; fg = 0xFFFF; dim = 0x8C51; }                          /* dark */
            redraw = 1;
        }
        if (redraw) {
            disp_wait();
            page();
        }
    }
}

static uint32_t s_ui[1024] __attribute__((aligned(8)));
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1024, 10 };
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
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    uint32_t hz = rk_clk_set(&c200, 0) == 0 ? rk_clk_sys_hz() : 48000000u;
    k_init();
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(hz, 24, &tm, &t_ui, BIT_INPUT);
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
