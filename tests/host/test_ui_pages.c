/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * ui/pages: a stopwatch with settings and a long list, driven by keys in every theme and font style. After each step the
 * frame buffer, of which only the reported rectangles were drawn, must be what a drawing from nothing gives. Also the
 * times it asks to be woken, that a tenth of a second draws a few glyphs, and what held keys, Back, popups and a dark
 * screen do. UI_SHOTS=DIR: writes pictures there.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/ui_pages.h"

#define W 296
#define H 240
static uint16_t fb[W * H], full[W * H], before[W * H];
static int fails, checks, theme, style;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d (theme %d): %s\n", __LINE__, theme, #c); } } while (0)

static struct ui_scene sc, sc2;
static struct ui_pages p, p2;
static uint32_t now, since;
static int running, light = 60, wrap = 1, opened = -1, resets, items = 40;
static const struct ui_page settings, list;

static uint32_t sw_build(struct ui_pages *q, void *ctx, uint32_t t)
{
    (void)ctx;
    char s[16];
    uint32_t ms = running ? t - since : 0u;
    snprintf(s, sizeof s, "%02u:%02u.%u", ms / 60000u % 100u, ms / 1000u % 60u, ms / 100u % 10u);
    ui_node_text_in(q->s, &q->u, 1, (struct ui_box){ 0, ui_m.status_h, W - 1, H - 1 - ui_m.now_h }, UI_CENTRE, s, q->u.ty->hero,
                    q->u.t->text, q->u.t->bg);
    return running ? 100u - ms % 100u : UI_WAKE_NEVER;
}
static int sw_event(struct ui_pages *q, void *ctx, enum ui_ev ev, int arg, uint32_t t)
{
    (void)ctx;
    if (arg) return 1;
    if (ev == UI_EV_OK) { running = !running; since = t; return 1; }
    if (ev == UI_EV_RIGHT) { ui_pages_push(q, &settings); return 1; }
    if (ev == UI_EV_DOWN) { ui_pages_push(q, &list); return 1; }
    return 0;
}
static int sw_hints(struct ui_pages *q, void *ctx, struct ui_hint h[UI_HINTS])
{
    (void)q; (void)ctx;
    h[0] = (struct ui_hint){ "A", running ? "Stop" : "Start" };
    h[1] = (struct ui_hint){ "Right", "Settings" };
    return running ? 1 : 2;
}
static const struct ui_page stopwatch = { .build = sw_build, .event = sw_event, .hints = sw_hints };

static void v_light(void *ctx, char *b, unsigned n) { (void)ctx; snprintf(b, n, "%d %%", light); }
static void c_light(void *ctx, int d) { (void)ctx; light += 10 * d; light = light < 10 ? 10 : light > 100 ? 100 : light; }
static void v_wrap(void *ctx, char *b, unsigned n) { (void)ctx; snprintf(b, n, "%s", wrap ? "On" : "Off"); }
static void c_wrap(void *ctx, int d) { (void)ctx; (void)d; wrap = !wrap; }
static const struct ui_popup sure = { "Reset the laps?", "They can't be brought back", "A", "Reset" };
static void a_reset(struct ui_pages *q, void *ctx) { (void)ctx; ui_pages_popup(q, &sure); }
static const struct ui_row rows[] = {
    { "Backlight", v_light, c_light, 0, 0 }, { "Sound", v_wrap, c_wrap, 0, 0 }, { "Laps", 0, 0, &list, 0 },
    { "Reset the laps", 0, 0, 0, a_reset },
};
static int set_event(struct ui_pages *q, void *ctx, enum ui_ev ev, int arg, uint32_t t)
{
    (void)ctx; (void)arg; (void)t;
    if (!q->popup) return 0;
    if (ev == UI_EV_OK) { resets++; ui_pages_popup(q, 0); }
    return 1;
}
static int set_hints(struct ui_pages *q, void *ctx, struct ui_hint h[UI_HINTS])
{
    (void)ctx;
    h[0] = (struct ui_hint){ "B", q->popup ? "Keep them" : "Back" };
    h[1] = (struct ui_hint){ "A", q->at[q->depth].sel < 2 ? "Change" : "Open" };
    return q->popup ? 1 : 2;
}
static const struct ui_page settings = { .title = "Settings", .rows = rows, .nrows = 4, .event = set_event, .hints = set_hints };

static int l_count(void *ctx) { (void)ctx; return items; }
static void l_item(void *ctx, int i, struct ui_item *it, char label[64], char value[24])
{
    (void)ctx; (void)it;
    snprintf(label, 64, "Lap %d", i + 1);
    snprintf(value, 24, "00:%02d.%d", 10 + i, i % 10);
}
static void l_open(struct ui_pages *q, void *ctx, int i) { (void)q; (void)ctx; opened = i; }
static const struct ui_page list = { .title = "Laps", .count = l_count, .item = l_item, .open = l_open };

/* draws; returns the pixels sent */
static int step(void)
{
    memcpy(before, fb, sizeof fb);
    int n = ui_pages_draw(&p, now), px = 0;
    static uint8_t in[W * H];
    memset(in, 0, sizeof in);
    for (int i = 0; i < n; i++) {
        struct ui_box b = sc.rect[i];
        px += (b.x1 - b.x0 + 1) * (b.y1 - b.y0 + 1);
        for (int y = b.y0; y <= b.y1; y++) memset(&in[y * W + b.x0], 1, (size_t)(b.x1 - b.x0 + 1));
    }
    int out = 0;
    for (int x = 0; x < W * H; x++) {            /* (the frame buffer's columns, right to left) */
        int col = W - 1 - x / H, row = x % H;
        out += fb[x] != before[x] && !in[row * W + col];
    }
    CHECK(out == 0);
    /* from nothing */
    p2 = p;
    p2.s = &sc2;
    ui_on_display(&p2.u, &p2.c, full, p.u.t, style);
    p2.dirty = 1;
    ui_scene_init(&sc2, &(struct ui_scene_cost)UI_SCENE_COST_AP30);
    memset(full, 0x5A, sizeof full);
    ui_pages_draw(&p2, now);
    if (!p.off) CHECK(!memcmp(fb, full, sizeof fb));
    return px;
}
static int key(enum ui_ev ev) { ui_pages_event(&p, ev, 0, now); CHECK(ui_pages_wait(&p, now) == 0); return step(); }
static void shot(const char *name)
{
    const char *d = getenv("UI_SHOTS");
    char f[256];
    if (!d || style) return;
    snprintf(f, sizeof f, "%s/%s_%d.ppm", d, name, theme);
    FILE *o = fopen(f, "wb");
    if (!o) return;
    fprintf(o, "P6 %d %d 255\n", W, H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint16_t v = fb[(W - 1 - x) * H + y];
            fputc((v >> 11) * 255 / 31, o); fputc((v >> 5 & 63) * 255 / 63, o); fputc((v & 31) * 255 / 31, o);
        }
    fclose(o);
}

static void run(void)
{
    now = 1000u; running = 0; light = 60; opened = -1; resets = 0; items = 40;
    ui_scene_init(&sc, &(struct ui_scene_cost)UI_SCENE_COST_AP30);
    ui_pages_init(&p, &sc, fb, &ui_themes[theme], style, 1, &stopwatch);
    ui_pages_battery(&p, 72);
    CHECK(step() == W * H && ui_pages_wait(&p, now) == UI_WAKE_NEVER && step() == 0);
    shot("start");
    key(UI_EV_BACK);                             /* the first page stays */
    CHECK(p.depth == 0);
    key(UI_EV_OK);
    CHECK(running && ui_pages_wait(&p, now) == 100u && ui_pages_wait(&p, now + 60u) == 40u);
    for (int i = 0; i < 25; i++) {               /* tenths: a few glyphs each */
        now += 99u;
        CHECK(ui_pages_draw(&p, now) == 0);
        now += 1u;
        int px = step();
        CHECK(px > 0 && px < 6000);
    }
    now += 1234u;
    step();
    CHECK(ui_pages_wait(&p, now) == 66u);
    shot("run");
    ui_pages_screen(&p, 0);                      /* dark: nothing drawn, nothing to wait for */
    now += 5000u;
    CHECK(ui_pages_wait(&p, now) == UI_WAKE_NEVER && ui_pages_draw(&p, now) == 0);
    ui_pages_screen(&p, 1);
    CHECK(step() > 0);
    key(UI_EV_OK);
    CHECK(ui_pages_wait(&p, now) == UI_WAKE_NEVER);

    key(UI_EV_RIGHT);
    CHECK(p.depth == 1 && p.at[1].page == &settings);
    shot("settings");
    int part = key(UI_EV_RIGHT);
    CHECK(light == 70 && part < W * H / 4);
    key(UI_EV_LEFT); key(UI_EV_LEFT);
    CHECK(light == 50);
    key(UI_EV_UP);                               /* wraps to the last row */
    CHECK(p.at[1].sel == 3);
    key(UI_EV_LEFT);
    CHECK(!p.popup);
    key(UI_EV_OK);
    CHECK(p.popup == &sure);
    shot("popup");
    key(UI_EV_DOWN);
    CHECK(p.at[1].sel == 3 && p.popup);
    key(UI_EV_BACK);
    CHECK(!p.popup && !resets && p.depth == 1);
    key(UI_EV_OK); key(UI_EV_OK);
    CHECK(!p.popup && resets == 1);
    key(UI_EV_UP);
    key(UI_EV_OK);
    CHECK(p.depth == 2 && p.at[2].page == &list);
    shot("list");
    int rowsv = ui_list_rows_visible(&p.u, 1);
    for (int i = 0; i < rowsv + 2; i++) { now += 50u; key(UI_EV_DOWN); }
    CHECK(p.at[2].sel == rowsv + 2 && p.at[2].first == 3);
    now += 1000u;                                /* held: rows, then pages, which stop at the end */
    key(UI_EV_DOWN);
    for (int i = 1; i <= 40; i++) {
        now += 120u;
        ui_pages_event(&p, UI_EV_DOWN, 1, now);
        step();
        if (i == 9) CHECK(p.at[2].sel == rowsv + 3 + 9);
        if (i == 10) CHECK(p.at[2].sel == 2 * rowsv + 3 + 9);
    }
    CHECK(p.at[2].sel == items - 1);
    ui_pages_event(&p, UI_EV_WHEEL, 2, now);
    step();
    CHECK(p.at[2].sel == items - 3);
    key(UI_EV_OK);
    CHECK(opened == items - 3);
    items = 3;                                   /* the list became shorter, then empty */
    ui_pages_changed(&p); step();
    CHECK(p.at[2].sel == 2 && p.at[2].first == 0);
    items = 0;
    ui_pages_changed(&p); step();
    key(UI_EV_OK); key(UI_EV_DOWN);
    CHECK(opened == 37);
    for (int i = 0; i < 9; i++) ui_pages_push(&p, &list);    /* deeper than the stack: no overflow */
    CHECK(p.depth == UI_PAGES_DEPTH - 1);
    while (p.depth > 1) ui_pages_back(&p);
    step();
    CHECK(p.at[1].page == &settings && p.at[1].sel == 2);    /* its row was kept */
    ui_pages_battery(&p, 71);
    ui_pages_theme(&p, &ui_themes[(theme + 1) % ui_tab->nthemes], style, 2);
    CHECK(step() == W * H);
    key(UI_EV_BACK);
    CHECK(p.depth == 0);
    now = 0xFFFFFFF0u;                           /* the clock wraps */
    key(UI_EV_OK);
    CHECK(ui_pages_wait(&p, now + 40u) == 60u && ui_pages_wait(&p, now + 100u) == 0u);
}

static void numbers(void)
{
    char b[8];
    CHECK(ui_put_num(b, 8, ui_put(b, 8, 0, "Lap "), 7, 1) == 5 && !strcmp(b, "Lap 7"));
    CHECK(ui_put_num(b, 8, 0, 5, 2) == 2 && !strcmp(b, "05"));
    CHECK(ui_put_num(b, 8, 0, 0, 1) == 1 && !strcmp(b, "0"));
    CHECK(ui_put_num(b, 8, 0, 123, 2) == 3 && !strcmp(b, "123"));
    CHECK(ui_put_num(b, 8, 0, 4294967295u, 1) == 7 && !strcmp(b, "4294967"));    /* cut at the buffer's end */
    CHECK(ui_put(b, 8, 7, "x") == 7 && !strcmp(b, "4294967"));
    char d[16];
    CHECK(ui_put_num(d, 16, 0, 1, 40) == 11 && !strcmp(d, "00000000001"));
}

int main(void)
{
    numbers();
#if defined(LEAN)
    CHECK(UI_SCENE_NODES == 24 && UI_SCENE_ARENA == 1024 && sizeof(struct ui_scene) < 4096u + 1024u);
#else
    CHECK(UI_SCENE_NODES == 48 && UI_SCENE_ARENA == 1536);
#endif
    for (theme = 0; theme < ui_tab->nthemes; theme++)
        for (style = 0; style < 2; style++) run();
    if (fails) return 1;
    fprintf(stderr, "ok ui pages: %d checks\n", checks);
    return 0;
}
