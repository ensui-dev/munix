/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T21: the UI scene (ui/scene, the player's ui/scenes) against full redraws (ui_shell_draw: the whole screen on every change, the
 * way of an image without the player's ui/scenes; until UI backlog C-8 it was the hand-written partial redraws), on the
 * Cortex-M3 at 200 MHz (specs ui.md § Declarative updates). The same scripted events (navigation, list scrolls,
 * playback seconds, play / pause, battery, a new track, screen changes) run once per path and theme (retro, dark);
 * every step is drawn into the frame buffer (columns-rtl, the AP30's order) and its rectangles flushed. Per path and
 * kind of step the panel then shows the mean draw time (CPU), the mean flush time (the display's own measure, so the
 * pacing to the panel's period is left out) and the mean pixels sent. No keys, no storage.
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
#include "munix/rk_dmac.h"
#include "munix/disp.h"
#include "munix/rk_clk.h"
#include "munix/ui.h"
#include "munix/ui_scene.h"
#include "munix/ui_shell.h"
#include "munix/ui_shell_settings.h"
#include "munix/settings.h"
#include "munix/cfgstore.h"

#define MS K_TICKS_PER_MS

static uint16_t *const fbuf = (uint16_t *)CFG_BUF_T21_FB_BASE;
_Static_assert(CFG_BUF_T21_FB_SIZE >= DISP_FB_BYTES, "frame buffer");
static const uint8_t inset[BOARD_DISPLAY_INSET_ROWS] = BOARD_DISPLAY_INSET_INIT;

/* ---- a fake library and player ---- */
static int depth;
static struct ui_now now;
static void put(char *d, unsigned n, const char *a)
{
    unsigned k = 0;
    while (*a && k + 1 < n) d[k++] = *a++;
    d[k] = 0;
}
static const char *ftitle(void *c) { (void)c; return depth ? "Ambient" : "MUSIC"; }
static int fcount(void *c) { (void)c; return depth ? 20 : 3; }
static void fitem(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    static const char *const fold[3] = { "Ambient", "Jazz Standards", "Live 2019" };
    static const char *const trk[5] = { "Morning Light", "Paper Boats", "Harbour at Dusk", "Salt and Glass", "Ferry" };
    char d[12];
    if (!depth) {
        it->icon = UI_ICON_FOLDER;
        put(l, ls, fold[i % 3]);
        return;
    }
    it->icon = UI_ICON_NOTE;
    char *p = l;
    *p++ = (char)('0' + (i + 1) / 10); *p++ = (char)('0' + (i + 1) % 10); *p++ = ' ';
    put(p, ls - 3, trk[i % 5]);
    put(v, vs, ui_fmt_time(d, 150u + (unsigned)i * 37u % 300u));
}
static int fopen_(void *c, int i) { (void)c; (void)i; if (!depth) { depth = 1; return 1; } return 2; }
static int fup(void *c) { (void)c; if (depth) { depth = 0; return 1; } return 0; }
static void pp(void *c) { (void)c; now.playing ^= 1; }
static void nop(void *c, int d) { (void)c; (void)d; }
static void prefs_keep(void *c, const struct ui_prefs *p);
static const struct ui_shell_ops ops = { 0, ftitle, fcount, fitem, fopen_, fup, pp, nop, nop, prefs_keep, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

static uint8_t ram_disk[16 * 512] __attribute__((aligned(4)));
static int rrd(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    for (uint32_t k = 0; k < n * 512u; k++) ((uint8_t *)b)[k] = ram_disk[lba * 512u + k];
    return 0;
}
static int rwr(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    for (uint32_t k = 0; k < n * 512u; k++) ram_disk[lba * 512u + k] = ((const uint8_t *)b)[k];
    return 0;
}
static const struct cfg_io io = { 0, rrd, rwr };
static struct cfg_store store;
static struct settings set;
static void prefs_keep(void *c, const struct ui_prefs *p) { (void)c; ui_prefs_keep(&set, p, (uint32_t)(port_now() / MS)); }

/* ---- the benchmark ---- */
enum { NAV, TICK, STATE, SCREEN, SCROLL, KINDS };   /* SCROLL: a move that scrolled the list (UI backlog C-1) */
static const char *const kname[KINDS] = { "NAV", "SECOND", "STATE", "SCREEN", "SCROLL" };
struct acc { uint32_t n, draw_us, draw_max, flush_us, px; };
static struct acc acc[2][KINDS];
static struct ui_shell sh;
static struct ui_scene scene;
static struct ui_canvas cv;
static int path;
static uint32_t empty;                          /* full redraws that drew nothing: the script missed its screens */

static void step(int kind)
{
    k_time_t t0 = port_now();
    if (path) ui_shell_draw_scene(&sh, &scene);
    else ui_shell_draw(&sh);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    struct acc *a = &acc[path][kind];
    a->n++;
    a->draw_us += us;
    if (us > a->draw_max) a->draw_max = us;
    for (int i = 0; i < sh.ndrawn; i++) {
        const struct ui_box *b = &sh.drawn[i];
        disp_touch_rect(b->x0, b->y0, b->x1, b->y1);
        a->px += (uint32_t)(b->x1 - b->x0 + 1) * (uint32_t)(b->y1 - b->y0 + 1);
    }
    if (!path && !sh.ndrawn) empty++;
    if (sh.ndrawn) {
        disp_flush();
        disp_wait();
        struct disp_stats ds;
        disp_get_stats(&ds);
        a->flush_us += ds.last_us;
    }
}
static void ev(enum ui_ev e) { ui_shell_event(&sh, e, 0, 1000); }
/* a move: a scroll when the list's first row changed */
static void nav(enum ui_ev e)
{
    int f = sh.first[sh.scr];
    ev(e);
    step(sh.first[sh.scr] != f ? SCROLL : NAV);
}
static void ticks(int n) { for (int i = 0; i < n; i++) { now.elapsed++; ev(UI_EV_TICK); step(TICK); } }

static void script(void)
{
    struct ui_prefs pr = ui_prefs_from(&set.v);
    ui_shell_init(&sh, &cv, inset, BOARD_DISPLAY_INSET_ROWS, &pr, &ops, &now);
    static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
    ui_scene_init(&scene, &cost);
    depth = 0;
    now = (struct ui_now){ "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
                           "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ off", { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
    step(SCREEN);
    nav(UI_EV_DOWN);
    nav(UI_EV_UP);
    nav(sh.u.t->retro ? UI_EV_DOWN : UI_EV_RIGHT);   /* to Folders: below in retro's list, beside in the tiles */
    ticks(5);
    ev(UI_EV_OK); step(SCREEN);
    nav(UI_EV_DOWN);
    ev(UI_EV_OK); step(SCREEN);
    for (int i = 0; i < 14; i++) nav(UI_EV_DOWN);
    for (int i = 0; i < 4; i++) nav(UI_EV_UP);
    ticks(10);
    now.battery--; ev(UI_EV_BATTERY); step(STATE);
    ev(UI_EV_PLAY); ev(UI_EV_STATE); step(STATE);
    ev(UI_EV_PLAY); ev(UI_EV_STATE); step(STATE);
    ev(UI_EV_OK); step(SCREEN);
    ticks(60);
    ev(UI_EV_OK); ev(UI_EV_STATE); step(STATE);
    ev(UI_EV_OK); ev(UI_EV_STATE); step(STATE);
    now.title = "Paper Boats"; now.track = 2; now.elapsed = 0;
    ev(UI_EV_TRACK); step(STATE);
    ev(UI_EV_BACK); step(SCREEN);
    ev(UI_EV_BACK); step(SCREEN);
    ev(UI_EV_BACK); step(SCREEN);
}

static void report(void)
{
    char b[12], line[64];
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0);
    disp_text(4, 4, "T21 SCENE VS FULL, 200 MHZ", 0xFFFFu, 0, 1);
    disp_text(4, 16, "MEAN PER STEP: DRAW US / MAX, FLUSH US, PX", 0xC618u, 0, 1);
    int y = 32;
    for (int p = 0; p < 2; p++) {
        disp_text(4, y, p ? "SCENE" : "FULL", p ? 0x07E0u : 0xFD20u, 0, 1);
        y += 10;
        for (int k = 0; k < KINDS; k++) {
            const struct acc *a = &acc[p][k];
            uint32_t n = a->n ? a->n : 1u;
            char *q = line;
            const char *s = kname[k];
            while (*s) *q++ = *s++;
            while (q < line + 7) *q++ = ' ';
            const uint32_t v[5] = { a->n, a->draw_us / n, a->draw_max, a->flush_us / n, a->px / n };
            for (int i = 0; i < 5; i++) {
                s = con_dec(b, v[i], 0);
                while (*s) *q++ = *s++;
                *q++ = i == 1 ? '/' : ' ';
            }
            *q = 0;
            disp_text(10, y, line, 0xFFFFu, 0, 1);
            y += 10;
        }
        y += 6;
    }
    char *q = line;
    const char *s = "SCENE RAM ";
    while (*s) *q++ = *s++;
    s = con_dec(b, (uint32_t)sizeof scene, 0);
    while (*s) *q++ = *s++;
    s = "  EMPTY STEPS ";
    while (*s) *q++ = *s++;
    s = con_dec(b, empty, 0);
    while (*s) *q++ = *s++;
    *q = 0;
    disp_text(4, y, line, empty ? 0xF800u : 0xC618u, 0, 1);
    disp_flush();
    disp_wait();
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
    (void)cfg_open(&store, &io, 0, 8, 2);
    settings_load(&set, &store);
    ui_canvas_columns_rtl(&cv, disp_fb(), DISP_W, DISP_H);
    static const uint8_t themes[2] = { 2, 0 };   /* retro (the AP30 default), dark */
    for (int t = 0; t < 2; t++)
        for (path = 0; path < 2; path++) {
            set.v.theme = themes[t];
            script();
        }
    report();
    for (;;) k_sleep(1000u * MS);
}

static uint32_t s_ui[1536] __attribute__((aligned(8)));   /* the scene draw: 4.4 KB deep at worst (gcc -fstack-usage) */
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1536, 10 };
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
    rk_kport_time_init();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);
    k_init();
    k_task_create(&t_ui, &ui_def);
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
