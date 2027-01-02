/* SPDX-License-Identifier: @LICENCE@ */
/* @NAME@: one screen and one key. A counts up, B goes back to zero. Power: screen; held 2 s: off. */
#include <stdint.h>
#include "config.h"
#include "munix/kernel.h"
#include "munix/system.h"
#include "munix/board.h"
#include "munix/screen.h"
#include "munix/clock.h"
#include "munix/disp.h"
#include "munix/input.h"
#include "munix/power.h"
#include "munix/ui_pages.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u

static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }
static struct power power;
static const struct pm_policy policy = { .other_wakes = 1, .panel_sleep = 1, .clock_low = 1, .off_after_ms = 60000u };
static struct ui_scene scene;
static struct ui_pages pages;
static uint32_t count;

/* the page: what it shows, what its keys do, what stands at the bottom */
static uint32_t count_build(struct ui_pages *p, void *ctx, uint32_t t)
{
    (void)ctx; (void)t;
    char s[12];
    (void)ui_put_num(s, sizeof s, 0, count, 1);
    ui_node_text_in(p->s, &p->u, 1, (struct ui_box){ 0, ui_m.status_h, DISP_W - 1, DISP_H - 1 - ui_m.now_h }, UI_CENTRE,
                    s, p->u.ty->hero, p->u.t->text, p->u.t->bg);
    return UI_WAKE_NEVER;                        /* nothing moves by itself */
}
static int count_event(struct ui_pages *p, void *ctx, enum ui_ev ev, int held, uint32_t t)
{
    (void)p; (void)ctx; (void)held; (void)t;
    if (ev == UI_EV_OK) count++;
    else if (ev == UI_EV_BACK) count = 0;
    return 1;
}
static int count_hints(struct ui_pages *p, void *ctx, struct ui_hint h[UI_HINTS])
{
    (void)p; (void)ctx;
    h[0] = (struct ui_hint){ "A", "Count" };
    h[1] = (struct ui_hint){ "B", "Zero" };
    return 2;
}
static const struct ui_page page = { .build = count_build, .event = count_event, .hints = count_hints };

/* what the power service asks of the firmware */
static void light(int on) { board_backlight(on ? 60u : 0u); }
static struct k_clock_need need_screen;
static void slow(int low) { (void)k_clock_need(&need_screen, low ? 0u : K_CLOCK_FULL); }
static void screen(int off) { ui_pages_screen(&pages, !off); }
static const struct pm_ops ops = { .backlight = light, .panel_sleep = board_screen_sleep, .clock_low = slow, .changed = screen };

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
    screen_start((uint16_t *)CFG_BUF_@IDENT@_FB_BASE, 0, 11);
    if (!power_start(&power, &ops, &policy)) system_power_off(input_power_down, 0);
    ui_scene_init(&scene, &(struct ui_scene_cost)UI_SCENE_COST_AP30);
    ui_pages_init(&pages, &scene, disp_fb(), &ui_themes[0], -1, 1, &page);
    ui_pages_battery(&pages, power.bat.level);
    draw();
    disp_wait();
    k_sleep(SCREEN_SHOWN_MS * MS);
    light(1);
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT, 100u * MS, &got);                     /* 100 ms: Power held, the battery */
        k_wd_checkin();
        uint32_t t = now_ms();
        struct input_event e;
        while (input_get(&e)) {
            if (pm_key(&power.pm, e.key == INPUT_KEY_POWER ? PM_KEY_POWER : e.key, e.type, t) != PM_PASS) continue;
            if (e.type == INPUT_PRESS && (e.key == KEY_A || e.key == KEY_B))
                ui_pages_event(&pages, e.key == KEY_A ? UI_EV_OK : UI_EV_BACK, 0, e.t_ms);
        }
        unsigned ev = power_step(&power, t);
        if (ev & (POWER_HELD | POWER_EMPTY)) {
            disp_wait();
            system_power_off(input_power_down, 0);
        }
        if (ev & POWER_LEVEL) ui_pages_battery(&pages, power.bat.level);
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
