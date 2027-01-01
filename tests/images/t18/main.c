/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T18: the UI screens on the device (ui/core, the player's ui/screens; D-025, D-026, D-028, D-029, D-030). The main menu, a
 * folder list, Now playing (cover left, cover top) and the settings list, drawn by the player's ui/screens through a ui/core canvas
 * straight into the display service's frame buffer (native order), inside the panel's visible spans (the board's
 * corner insets), then flushed. 200 MHz. Keys:
 *   LEFT / RIGHT  the screen (the sixth is the draw times of every screen in this theme, in microseconds)
 *   UP / DOWN     the selected row
 *   A             the theme (dark, light, retro, retro LCD)
 *   B             the font style (smooth / pixel; retro themes are always pixel)
 * Now playing shows a real cover: a JPEG of our own (cover_jpg.h, mkcover.py) decoded by services/image straight into
 * the cover box through ui_cover_row (masked or dithered per theme). The draw-time screen includes its time.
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
#include "munix/ui.h"
#include "munix/ui_screens.h"
#include "munix/ui_theme_gen.h"
#include "munix/jpeg.h"
#include "cover_jpg.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u

static uint16_t *const fbuf = (uint16_t *)CFG_BUF_T18_FB_BASE;
_Static_assert(CFG_BUF_T18_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static const uint8_t inset[BOARD_DISPLAY_INSET_ROWS] = BOARD_DISPLAY_INSET_INIT;
/* the cover: the embedded JPEG through the decoder into the box, no picture buffer */
struct mem { const uint8_t *p; uint32_t n, pos; };
static uint32_t mem_read(void *ctx, uint8_t *dst, uint32_t n)
{
    struct mem *m = ctx;
    uint32_t k = m->n - m->pos < n ? m->n - m->pos : n;
    for (uint32_t i = 0; i < k; i++) dst[i] = m->p[m->pos + i];
    m->pos += k;
    return k;
}
static struct jpeg_dec jd;
static uint8_t jwork[16384] __attribute__((aligned(4)));
static uint32_t cover_us;
static int cover_cb(void *ctx, struct ui *u, int x, int y, int s)
{
    (void)ctx;
    k_time_t t0 = port_now();
    struct mem m = { cover_jpg, sizeof cover_jpg, 0 };
    struct jpeg_info in;
    if (jpeg_info(&jd, mem_read, &m, (uint16_t)s, (uint16_t)s, &in) != JPEG_OK || jpeg_work_size(&jd, &in) > sizeof jwork)
        return -1;
    struct ui_cover cv;
    ui_cover_start(u, &cv, x, y, s, in.out_w, in.out_h);
    m.pos = 0;
    int r = jpeg_decode(&jd, mem_read, &m, (uint16_t)s, (uint16_t)s, jwork, sizeof jwork, ui_cover_row, &cv, &in);
    cover_us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    return r == JPEG_OK ? 0 : -1;
}

static const struct ui_now now = {
    "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
    "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ \xc2\xb7 \xe2\x88\x92" "40 dB", { 5, 9, 3, 7 }, cover_cb, 0, 0, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
static const struct ui_item folder[] = {
    { UI_ICON_FOLDER, 1, "Field Recordings", 0, { 0, 0 } }, { UI_ICON_FOLDER, 1, "Live 2019", 0, { 0, 0 } },
    { UI_ICON_NOTE, 1, "01 Morning Light", "4:05", { 0, 0 } }, { UI_ICON_NOTE, 1, "02 Harbour at Dusk", "6:12", { 0, 0 } },
    { UI_ICON_NOTE, 1, "03 Paper Boats", "3:48", { 0, 0 } }, { UI_ICON_NOTE, 1, "04 Long Weekend", "5:31", { 0, 0 } },
    { UI_ICON_NOTE, 1, "05 The Quiet Field", "7:02", { 0, 0 } }, { UI_ICON_NOTE, 1, "06 Salt and Glass", "4:44", { 0, 0 } },
    { UI_ICON_NOTE, 1, "07 Night Ferry", "5:09", { 0, 0 } },
};
static struct ui_item settings[] = {
    { UI_ICON_NONE, 1, "Theme", "Dark", { 0, 0 } }, { UI_ICON_NONE, 1, "Wheel", "Volume only", { 0, 0 } },
    { UI_ICON_NONE, 1, "Screen off", "30 s", { 0, 0 } }, { UI_ICON_NONE, 1, "Backlight", "60 %", { 0, 0 } },
    { UI_ICON_NONE, 1, "Row size", "Normal", { 0, 0 } }, { UI_ICON_NONE, 1, "Font", "Smooth", { 0, 0 } },
    { UI_ICON_NONE, 1, "Keys", "Default", { 0, 0 } }, { UI_ICON_NONE, 1, "About", 0, { 0, 0 } },
};
static const char *const theme_label[UI_THEMES] = { "Dark", "Light", "Retro", "Retro LCD" };
#define NSCR 6
static int scr, sel[NSCR] = { 0, 2, 0, 0, 0, 0 }, theme = UI_THEME_RETRO, font = -1;
static uint32_t draw_us[5];
static char times[6][16];
static struct ui_item stats[6];

static void draw(struct ui *u, int s)
{
    switch (s) {
    case 0: ui_scr_menu(u, sel[0], &now); break;
    case 1: ui_scr_list(u, "Ambient", folder, 9, sel[1], 0, 14, 1, &now); break;
    case 2: ui_scr_now(u, &now, 0); break;
    case 3: ui_scr_now(u, &now, 1); break;
    case 4: ui_scr_list(u, "Settings", settings, 8, sel[4], 0, 8, 1, &now); break;
    default: ui_scr_list(u, "Draw times", stats, 6, sel[5], 0, 6, 1, &now); break;
    }
}

static void page(void)
{
    struct ui_canvas c;
    struct ui u;
    ui_canvas_columns_rtl(&c, disp_fb(), DISP_W, DISP_H);
    ui_init(&u, &c, &ui_themes[theme], font, inset, BOARD_DISPLAY_INSET_ROWS);
    settings[0].value = theme_label[theme];
    settings[5].value = ui_themes[theme].retro || font == 1 || (font < 0 && ui_themes[theme].font_style) ? "Pixel" : "Smooth";
    /* each screen's draw time, in this theme and font style */
    static const char *const names[5] = { "Main menu", "Folders", "Now playing A", "Now playing B", "Settings" };
    for (int s = 0; s < 5; s++) {
        k_time_t t0 = port_now();
        draw(&u, s);
        draw_us[s] = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
        char *p = times[s];
        const char *q = con_dec(p, draw_us[s], 0);
        int n = 0;
        while (q[n]) { p[n] = q[n]; n++; }
        p[n++] = ' '; p[n++] = 'u'; p[n++] = 's'; p[n] = 0;
        stats[s] = (struct ui_item){ UI_ICON_NONE, 1, names[s], times[s], { 0, 0 } };
    }
    {
        char *p = times[5];
        const char *q = con_dec(p, cover_us, 0);
        int n = 0;
        while (q[n]) { p[n] = q[n]; n++; }
        p[n++] = ' '; p[n++] = 'u'; p[n++] = 's'; p[n] = 0;
        stats[5] = (struct ui_item){ UI_ICON_NONE, 1, "Cover decode", times[5], { 0, 0 } };
    }
    draw(&u, scr);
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
    static const int rows[NSCR] = { 4, 7, 1, 1, 8, 6 };
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 1000u * MS, &got);
        struct input_event e;
        int redraw = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS && e.type != INPUT_REPEAT)
                continue;
            switch (e.key) {
            case KEY_RIGHT: scr = (scr + 1) % NSCR; break;
            case KEY_LEFT: scr = (scr + NSCR - 1) % NSCR; break;
            case KEY_DOWN: sel[scr] = (sel[scr] + 1) % rows[scr]; break;
            case KEY_UP: sel[scr] = (sel[scr] + rows[scr] - 1) % rows[scr]; break;
            case KEY_A: theme = (theme + 1) % UI_THEMES; break;
            case KEY_B: font = font == 1 ? 0 : 1; break;
            default: continue;
            }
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
