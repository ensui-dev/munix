/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T19: the UI shell on the device (alpha gate A-3; D-025, D-026, D-030). The player's ui/shell owns the screens over a fake
 * library (three folders of 30 tracks, in RAM) and a fake player whose position moves each second while it plays.
 * Settings live in a RAM-only store (nothing is written to the flash). Keys (D-025):
 *   D-pad = up / down / left / right, A = OK, B = back, Play = play / pause, the wheel = volume (or list scrolling
 *   when the Wheel setting says so).
 * The shell draws through the scene (ui/scene, the player's ui/scenes; since UI backlog C-8, as the UI app does). The folder
 * screen's title shows the last redraw's time in us with P (partial) or F (whole), then the display's last flush time
 * in us (only the drawn rectangles go to the panel).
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
#include "munix/ui_shell.h"
#include "munix/ui_shell_settings.h"
#include "munix/ui_scene.h"
#include "munix/settings.h"
#include "munix/cfgstore.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u

static uint16_t *const fbuf = (uint16_t *)CFG_BUF_T19_FB_BASE;
_Static_assert(CFG_BUF_T19_FB_SIZE >= DISP_FB_BYTES, "frame buffer");
static const uint8_t inset[BOARD_DISPLAY_INSET_ROWS] = BOARD_DISPLAY_INSET_INIT;

/* ---- a fake library and player ---- */
static const char *const folders[3] = { "Ambient", "Jazz Standards", "Live 2019" };
static const char *const words[10] = { "Morning", "Harbour", "Paper", "Long", "Quiet", "Salt", "Night", "Glass",
                                        "Ferry", "Field" };
static int depth, cur_folder, cur_track = -1, volume = 40;
static char title_buf[48], track_title[40];
static uint32_t last_us;
static int last_kind;
static struct ui_now now = {
    "Nothing playing", "", "", 0, 0, 0, 0, 0, 0, 78, "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ off", { 5, 9, 3, 7 },
    0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };

static void put(char *d, unsigned n, const char *a, const char *b)
{
    unsigned k = 0;
    while (*a && k + 1 < n) d[k++] = *a++;
    while (b && *b && k + 1 < n) d[k++] = *b++;
    d[k] = 0;
}

static const char *ftitle(void *c)
{
    (void)c;
    char t[32], d[12], *p = t;
    struct disp_stats ds;
    disp_get_stats(&ds);
    const char *q = con_dec(d, last_us, 0);
    while (*q) *p++ = *q++;
    *p++ = last_kind == 2 ? 'F' : 'P';
    *p++ = ' ';
    q = con_dec(d, ds.last_us, 0);               /* the display's last flush, us */
    while (*q) *p++ = *q++;
    *p = 0;
    /* the times only (the title's room is narrow in retro): draw us + P / F, then the last flush us */
    put(title_buf, sizeof title_buf, t, 0);
    return title_buf;
}
static int fcount(void *c) { (void)c; return depth ? 30 : 3; }
static void track_name(int i, char *l, unsigned n)
{
    char a[4] = { (char)('0' + (i + 1) / 10), (char)('0' + (i + 1) % 10), ' ', 0 };
    put(l, n, a, words[i % 10]);
    unsigned k = 0;
    while (l[k]) k++;
    put(l + k, n - k, " ", words[(i * 7 + 3) % 10]);
}
static void fitem(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    if (!depth) {
        it->icon = UI_ICON_FOLDER;
        put(l, ls, folders[i], 0);
        return;
    }
    it->icon = UI_ICON_NOTE;
    track_name(i, l, ls);
    char t[12];
    put(v, vs, ui_fmt_time(t, 150u + (unsigned)i * 37u % 300u), 0);
}
static void start(int i)
{
    cur_track = i;
    track_name(i, track_title, sizeof track_title);
    now.title = track_title;
    now.artist = "The Lanterns";
    now.album = folders[cur_folder];
    now.year = 2021;
    now.track = (unsigned)i + 1u;
    now.tracks = 30;
    now.elapsed = 0;
    now.length = 150u + (unsigned)i * 37u % 300u;
    now.playing = 1;
}
static int fopen_(void *c, int i) { (void)c; if (!depth) { depth = 1; cur_folder = i; return 1; } start(i); return 2; }
static int fup(void *c) { (void)c; if (depth) { depth = 0; return 1; } return 0; }
static struct ui_shell sh;
static void pp(void *c) { (void)c; if (cur_track >= 0) { now.playing ^= 1; ui_shell_event(&sh, UI_EV_STATE, 0, 0); } }
static void skip(void *c, int d)
{
    (void)c;
    if (cur_track < 0) return;
    start((cur_track + d + 30) % 30);
    ui_shell_event(&sh, UI_EV_TRACK, 0, 0);
}
static void vol(void *c, int d)
{
    (void)c;
    volume += d;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    now.volume = UI_VOL_ON | (unsigned)volume;   /* the status bar shows it (L-9) */
    ui_shell_event(&sh, UI_EV_VOLUME, 0, 0);
}
static void prefs_keep(void *c, const struct ui_prefs *p);
static const struct ui_shell_ops ops = { 0, ftitle, fcount, fitem, fopen_, fup, pp, skip, vol, prefs_keep, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

/* settings in RAM only */
static uint8_t ram_disk[16 * 512] __attribute__((aligned(4)));   /* the store: 8 slots of 2 sectors (cfg_open below) */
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

static struct ui_scene scene;
static void draw(void)
{
    k_time_t t0 = port_now();
    int k = ui_shell_draw_scene(&sh, &scene);
    if (!k)
        return;
    last_us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    last_kind = k;
    struct ui_box keep[6];
    int nkeep = sh.ndrawn;
    for (int i = 0; i < nkeep; i++) keep[i] = sh.drawn[i];
    if (sh.scr == UI_SCR_FOLDERS) {              /* show the time: the title again (not measured) */
        ui_shell_event(&sh, UI_EV_BATTERY, 0, 0);
        ui_shell_draw_scene(&sh, &scene);
        for (int i = 0; i < sh.ndrawn; i++)
            disp_touch_rect(sh.drawn[i].x0, sh.drawn[i].y0, sh.drawn[i].x1, sh.drawn[i].y1);
    }
    for (int i = 0; i < nkeep; i++)
        disp_touch_rect(keep[i].x0, keep[i].y0, keep[i].x1, keep[i].y1);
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
    (void)cfg_open(&store, &io, 0, 8, 2);
    settings_load(&set, &store);
    set.v.theme = 2;                             /* the AP30 product's default: retro (D-029) */
    static struct ui_canvas c;
    ui_canvas_columns_rtl(&c, disp_fb(), DISP_W, DISP_H);
    struct ui_prefs pr = ui_prefs_from(&set.v);
    ui_shell_init(&sh, &c, inset, BOARD_DISPLAY_INSET_ROWS, &pr, &ops, &now);
    static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
    ui_scene_init(&scene, &cost);
    draw();
    k_time_t next_sec = port_now() + 1000u * MS;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 100u * MS, &got);
        uint32_t ms = (uint32_t)(port_now() / MS);
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS && e.type != INPUT_REPEAT)
                continue;
            enum ui_ev ev = 0;
            switch (e.key) {
            case KEY_UP: ev = UI_EV_UP; break;
            case KEY_DOWN: ev = UI_EV_DOWN; break;
            case KEY_LEFT: ev = UI_EV_LEFT; break;
            case KEY_RIGHT: ev = UI_EV_RIGHT; break;
            case KEY_A: ev = UI_EV_OK; break;
            case KEY_B: ev = UI_EV_BACK; break;
            case KEY_START: ev = UI_EV_PLAY; break;  /* the Play pill (F-003) */
            default: break;
            }
            if (ev && !(e.type == INPUT_REPEAT && ev != UI_EV_UP && ev != UI_EV_DOWN))
                ui_shell_event(&sh, ev, e.type == INPUT_REPEAT, ms);   /* (a held Up / Down pages, B-2) */
        }
        int32_t w = input_wheel_take();
        if (w)
            ui_shell_event(&sh, UI_EV_WHEEL, (int)w, ms);
        (void)ui_shell_time(&sh, ms);            /* the volume overlay's end (L-9) */
        if (port_now() >= next_sec) {            /* the fake player's second */
            next_sec += 1000u * MS;
            if (now.playing && cur_track >= 0) {
                if (++now.elapsed >= now.length)
                    skip(0, 1);
                else
                    ui_shell_event(&sh, UI_EV_TICK, 0, ms);
            }
        }
        (void)settings_poll(&set, ms, 0);        /* RAM only here */
        disp_wait();
        draw();
    }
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
