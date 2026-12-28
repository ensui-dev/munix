/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A stopwatch. A: start / stop. B: back to zero (stopped). Right: settings. Power: screen; held 2 s: off. */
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
#include "munix/ui_pages.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
_Static_assert(CFG_BUF_STOPWATCH_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }
static struct pm pm;
static struct pm_policy policy = { .other_wakes = 1, .panel_sleep = 1, .off_after_ms = 60000u };
static struct bat bat;
static struct ui_scene scene;
static struct ui_pages pages;
static uint32_t kept, since;                     /* ms counted before the last start; when that was */
static int running, bright = 60;                 /* percent */

/* the settings: lost when it is switched off, as this firmware has no storage */
static const struct { const char *name; uint32_t ms; } offs[] = {
    { "30 s", 30000u }, { "1 min", 60000u }, { "5 min", 300000u }, { "Never", 0u } };
#define OFFS ((int)(sizeof offs / sizeof *offs))
static int off_at = 1;

static void bright_value(void *ctx, char *b, unsigned n)
{
    (void)ctx;
    (void)ui_put(b, n, ui_put_num(b, n, 0, (uint32_t)bright, 1), " %");
}
static void bright_change(void *ctx, int dir)
{
    (void)ctx;
    bright += 10 * dir;
    bright = bright < 10 ? 10 : bright > 100 ? 100 : bright;
    board_backlight((unsigned)bright);
}
static void off_value(void *ctx, char *b, unsigned n) { (void)ctx; (void)ui_put(b, n, 0, offs[off_at].name); }
static void off_change(void *ctx, int dir)
{
    (void)ctx;
    off_at = (off_at + dir + OFFS) % OFFS;
    policy.off_after_ms = offs[off_at].ms;
    pm_set_policy(&pm, &policy);
}
static const struct ui_row rows[] = {
    { .label = "Backlight", .value = bright_value, .change = bright_change },
    { .label = "Screen off after", .value = off_value, .change = off_change },
};
static int settings_hints(struct ui_pages *p, void *ctx, struct ui_hint h[UI_HINTS])
{
    (void)p; (void)ctx;
    h[0] = (struct ui_hint){ "A", "Change" };
    h[1] = (struct ui_hint){ "B", "Back" };
    return 2;
}
static const struct ui_page settings = { .title = "Settings", .rows = rows, .nrows = 2, .hints = settings_hints };

static uint32_t watch_build(struct ui_pages *p, void *ctx, uint32_t t)
{
    (void)ctx;
    uint32_t ms = kept + (running ? t - since : 0u);
    char s[8];
    unsigned at = ui_put_num(s, sizeof s, 0, ms / 60000u % 100u, 2);
    at = ui_put_num(s, sizeof s, ui_put(s, sizeof s, at, ":"), ms / 1000u % 60u, 2);
    (void)ui_put_num(s, sizeof s, ui_put(s, sizeof s, at, "."), ms / 100u % 10u, 1);
    ui_node_text_in(p->s, &p->u, 1, (struct ui_box){ 0, ui_m.status_h, DISP_W - 1, DISP_H - 1 - ui_m.now_h }, UI_CENTRE,
                    s, p->u.ty->hero, p->u.t->text, p->u.t->bg);
    return running ? 100u - ms % 100u : UI_WAKE_NEVER;
}
static int watch_event(struct ui_pages *p, void *ctx, enum ui_ev ev, int held, uint32_t t)
{
    (void)ctx;
    if (held) return 1;
    if (ev == UI_EV_OK) {
        if (running) kept += t - since; else since = t;
        running = !running;
    } else if (ev == UI_EV_BACK && !running) kept = 0;
    else if (ev == UI_EV_RIGHT) ui_pages_push(p, &settings);
    return 1;
}
static int watch_hints(struct ui_pages *p, void *ctx, struct ui_hint h[UI_HINTS])
{
    (void)p; (void)ctx;
    int n = 0;
    h[n++] = (struct ui_hint){ "A", running ? "Stop" : "Start" };
    if (!running && kept) h[n++] = (struct ui_hint){ "B", "Reset" };
    h[n++] = (struct ui_hint){ "Right", "Settings" };
    return n;
}
static const struct ui_page watch = { .build = watch_build, .event = watch_event, .hints = watch_hints };

static const uint8_t ev_of[INPUT_KEY_COUNT] = {
    [KEY_UP] = UI_EV_UP, [KEY_DOWN] = UI_EV_DOWN, [KEY_LEFT] = UI_EV_LEFT, [KEY_RIGHT] = UI_EV_RIGHT,
    [KEY_A] = UI_EV_OK, [KEY_B] = UI_EV_BACK };

static void light(int on) { board_backlight(on ? (unsigned)bright : 0u); }
static void screen(int off) { ui_pages_screen(&pages, !off); }
static const struct pm_ops ops = { .backlight = light, .panel_sleep = panel_sleep, .changed = screen };

static void draw(void)
{
    if (ui_pages_wait(&pages, now_ms())) return;
    disp_wait();
    int n = ui_pages_draw(&pages, now_ms());
    for (int i = 0; i < n; i++) disp_touch_rect(scene.rect[i].x0, scene.rect[i].y0, scene.rect[i].x1, scene.rect[i].y1);
    if (n) disp_flush();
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
    ui_scene_init(&scene, &(struct ui_scene_cost)UI_SCENE_COST_AP30);
    ui_pages_init(&pages, &scene, disp_fb(), &ui_themes[0], -1, 1, &watch);
    ui_pages_battery(&pages, bat.level);
    draw();
    disp_wait();
    k_sleep(40u * MS);
    pm_init(&pm, &ops, &policy, now_ms());
    light(1);
    struct pm_hold hold = { 0 };
    uint32_t last_bat = 0;
    for (;;) {
        uint32_t got = 0, w = ui_pages_wait(&pages, now_ms());
        (void)k_wait(BIT_INPUT, (w < 100u ? w : 100u) * MS, &got);    /* 100 ms: Power held, the battery */
        k_wd_checkin();
        uint32_t t = now_ms();
        struct input_event e;
        while (input_get(&e)) {
            if (pm_key(&pm, e.key == INPUT_KEY_POWER ? PM_KEY_POWER : e.key, e.type, t) != PM_PASS) continue;
            if (ev_of[e.key] && (e.type == INPUT_PRESS || e.type == INPUT_REPEAT))
                ui_pages_event(&pages, (enum ui_ev)ev_of[e.key], e.type == INPUT_REPEAT, e.t_ms);
        }
        unsigned ev = 0;
        if (t - last_bat >= 500u) { ev = bat_sample(&bat, input_battery_mv(), board_usb_power(), t); last_bat = t; }
        if ((ev & BAT_EV_OFF) || pm_power_hold(&hold, input_power_down(), input_key_down() != KEY_NONE, t)) {
            disp_wait();
            system_power_off(input_power_down, 0);
        }
        if (ev & BAT_EV_LEVEL) ui_pages_battery(&pages, bat.level);
        if (running) pm_activity(&pm, t);        /* the screen stays on while it counts, unless Power says otherwise */
        pm_tick(&pm, t);
        draw();
    }
}

static struct k_task t_main;
static uint32_t s_main[1024] __attribute__((aligned(8)));         /* drawing takes about 2 KB of it */
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 1024, 10 };

void firmware_start(uint32_t core_hz)
{
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    k_task_create(&t_main, &main_def);
    input_init(core_hz, 24, &tm, &t_main, BIT_INPUT);
}
