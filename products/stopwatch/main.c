/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A stopwatch. A: start / stop. B: back to zero (stopped). Power: screen; held 2 s: off. */
#include <stdint.h>
#include "config.h"
#include "munix/kernel.h"
#include "munix/system.h"
#include "munix/board.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/disp.h"
#include "munix/input.h"
#include "munix/pm.h"
#include "munix/battery.h"
#include "munix/ui.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BACKLIGHT 60u
_Static_assert(CFG_BUF_STOPWATCH_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }
static const uint8_t inset[] = BOARD_DISPLAY_INSET_INIT;
static struct pm pm;
static struct bat bat;
static uint32_t kept, since;                     /* ms counted before the last start; when that was */
static int running;

static void light(int on) { board_backlight(on ? BACKLIGHT : 0); }
static const struct pm_ops ops = { .backlight = light, .panel_sleep = panel_sleep };
static const struct pm_policy policy = { .other_wakes = 1, .panel_sleep = 1, .off_after_ms = 60000u };

static void two(char *p, uint32_t v) { p[0] = (char)('0' + v / 10u % 10u); p[1] = (char)('0' + v % 10u); }

static void draw(uint32_t ms)
{
    struct ui_canvas c;
    struct ui u;
    ui_canvas_columns_rtl(&c, disp_fb(), DISP_W, DISP_H);
    ui_init(&u, &c, &ui_themes[0], -1, inset, BOARD_DISPLAY_INSET_ROWS);
    ui_fill(&c, 0, 0, DISP_W - 1, DISP_H - 1, u.t->bg);
    ui_status_bar(&u, "Stopwatch", -1, bat.level, 0);
    char m[3] = "00", s[5] = "00.0";
    two(m, ms / 60000u);
    two(s, ms / 1000u % 60u);
    s[3] = (char)('0' + ms / 100u % 10u);
    const struct ui_font *f = u.ty->hero, *b = u.ty->body;
    int wm = ui_text_width(f, m), gap = 12, x = (DISP_W - wm - gap - ui_text_width(f, "00.0")) / 2, y = 92;
    ui_text(&c, x, y, m, f, u.t->text);
    ui_fill(&c, x + wm + 4, y + f->ascent - 14, x + wm + 6, y + f->ascent - 12, u.t->text);
    ui_fill(&c, x + wm + 4, y + f->ascent - 4, x + wm + 6, y + f->ascent - 2, u.t->text);
    ui_text(&c, x + wm + gap, y, s, f, u.t->text);
    y = 160;
    x = ui_key_cap(&u, 78, y, "A") + 6;
    x += ui_text(&c, x, y, running ? "Stop" : "Start", b, u.t->text) + 20;
    if (!running && ms) ui_text(&c, ui_key_cap(&u, x, y, "B") + 6, y, "Reset", b, u.t->text);
    disp_touch(0, DISP_W - 1);
    disp_flush();
}

static void main_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);         /* no check-in for 2 s: the watchdog restarts the device */
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    rk_dmac1_init();
    disp_init((uint16_t *)CFG_BUF_STOPWATCH_FB_BASE, 0, 11);
    bat_init(&bat, 0);
    while (now_ms() < 200u) k_sleep(5u * MS);    /* the battery's first samples */
    if (!bat_boot_ok(&bat.c, input_battery_mv(), board_usb_power())) system_power_off(input_power_down, 0);
    (void)bat_sample(&bat, input_battery_mv(), board_usb_power(), now_ms());
    draw(0);
    disp_wait();
    k_sleep(40u * MS);
    pm_init(&pm, &ops, &policy, now_ms());
    light(1);
    struct pm_hold hold = { 0 };
    uint32_t shown = 0, last_bat = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT, (running && !pm_is_off(&pm) ? 20u : 100u) * MS, &got);
        k_wd_checkin();
        uint32_t t = now_ms();
        int dirty = 0;
        struct input_event e;
        while (input_get(&e)) {
            if (pm_key(&pm, e.key == INPUT_KEY_POWER ? PM_KEY_POWER : e.key, e.type, t) != PM_PASS) { dirty = 1; continue; }
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_A) {
                if (running) kept += e.t_ms - since; else since = e.t_ms;
                running = !running;
                dirty = 1;
            } else if (e.key == KEY_B && !running) {
                kept = 0;
                dirty = 1;
            }
        }
        unsigned ev = 0;
        if (t - last_bat >= 500u) { ev = bat_sample(&bat, input_battery_mv(), board_usb_power(), t); last_bat = t; }
        if ((ev & BAT_EV_OFF) || pm_power_hold(&hold, input_power_down(), input_key_down() != KEY_NONE, t)) {
            disp_wait();
            system_power_off(input_power_down, 0);
        }
        if (running) pm_activity(&pm, t);        /* the screen stays on while it counts, unless Power says otherwise */
        pm_tick(&pm, t);
        uint32_t ms = kept + (running ? t - since : 0u);
        if (!pm_is_off(&pm) && (dirty || (ev & BAT_EV_LEVEL) || ms / 100u != shown / 100u)) { disp_wait(); draw(ms); shown = ms; }
    }
}

static struct k_task t_main;
static uint32_t s_main[768] __attribute__((aligned(8)));
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 768, 10 };

void firmware_start(uint32_t core_hz)
{
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    k_task_create(&t_main, &main_def);
    input_init(core_hz, 24, &tm, &t_main, BIT_INPUT);
}
