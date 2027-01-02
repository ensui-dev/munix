/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T23 part 1, inside the player's UI app (products/ap30-player/ui/ui_app.c includes it here; the player has none of it).
 * Launched with the argument "bench" the app first replays T21's script (the same events over the same fake library, in
 * retro and in dark) through the lease, logs the mean draw and flush time per kind of step, shows them, and goes on
 * as the normal UI after A.
 */
static void logb(const struct buf *b) { (void)sys_log(b->s, b->n); }
static int depth_b;
static void put(char *d, unsigned n, const char *a) { scpy(d, n, a); }
static const char *b_title(void *c) { (void)c; return depth_b ? "Ambient" : "MUSIC"; }
static int b_count(void *c) { (void)c; return depth_b ? 20 : 3; }
static void b_item(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    static const char *const fold[3] = { "Ambient", "Jazz Standards", "Live 2019" };
    static const char *const trk[5] = { "Morning Light", "Paper Boats", "Harbour at Dusk", "Salt and Glass", "Ferry" };
    char d[12];
    if (!depth_b) { it->icon = UI_ICON_FOLDER; put(l, ls, fold[i % 3]); return; }
    it->icon = UI_ICON_NOTE;
    char *p = l;
    *p++ = (char)('0' + (i + 1) / 10); *p++ = (char)('0' + (i + 1) % 10); *p++ = ' ';
    put(p, ls - 3, trk[i % 5]);
    put(v, vs, ui_fmt_time(d, 150u + (unsigned)i * 37u % 300u));
}
static int b_open(void *c, int i) { (void)c; (void)i; if (!depth_b) { depth_b = 1; return 1; } return 2; }
static int b_up(void *c) { (void)c; if (depth_b) { depth_b = 0; return 1; } return 0; }
static void b_pp(void *c) { (void)c; now.playing ^= 1; }
static void b_nop(void *c, int d) { (void)c; (void)d; }
static const struct ui_shell_ops bench_ops = { 0, b_title, b_count, b_item, b_open, b_up, b_pp, b_nop, b_nop, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

enum { NAV, TICK, STATE, SCREEN, KINDS };
static const char *const kname[KINDS] = { "NAV", "SECOND", "STATE", "SCREEN" };
struct acc { uint32_t n, draw_us, draw_max, flush_us, call_us, px; };
static struct acc acc[2][KINDS];
static int bt;

static void bstep(int kind)
{
    (void)app_gfx_sync(&lease);
    uint64_t t0 = sys_time_us();
    ui_shell_draw_scene(&sh, &scene);
    uint64_t t1 = sys_time_us();
    struct acc *a = &acc[bt][kind];
    uint32_t us = (uint32_t)(t1 - t0);
    a->n++;
    a->draw_us += us;
    if (us > a->draw_max) a->draw_max = us;
    if (sh.ndrawn) {
        a->px += flush_rects();
        uint64_t t2 = sys_time_us();
        a->call_us += (uint32_t)(t2 - t1);      /* the request: queued, the display task sends it */
        (void)app_gfx_sync(&lease);
        a->flush_us += lease.page->flush_us;    /* the display's own time for it, as T21 measured */
    }
}
static void bev(enum ui_ev e) { ui_shell_event(&sh, e, 0, 1000); }
static void bticks(int n) { for (int i = 0; i < n; i++) { now.elapsed++; bev(UI_EV_TICK); bstep(TICK); } }

static void bench_script(uint8_t theme)
{
    struct ui_prefs p;
    ui_prefs_defaults(&p);
    p.theme = theme;
    ui_shell_init(&sh, &cv, inset, inset_rows, &p, &bench_ops, &now);
    ui_scene_init(&scene, &cost);
    depth_b = 0;
    now = (struct ui_now){ "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
                           "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ off", { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
    bstep(SCREEN);
    for (int i = 0; i < 3; i++) { bev(i & 1 ? UI_EV_UP : UI_EV_DOWN); bstep(NAV); }
    bticks(5);
    bev(UI_EV_OK); bstep(SCREEN);
    bev(UI_EV_DOWN); bstep(NAV);
    bev(UI_EV_OK); bstep(SCREEN);
    for (int i = 0; i < 14; i++) { bev(UI_EV_DOWN); bstep(NAV); }
    for (int i = 0; i < 4; i++) { bev(UI_EV_UP); bstep(NAV); }
    bticks(10);
    now.battery--; bev(UI_EV_BATTERY); bstep(STATE);
    bev(UI_EV_PLAY); bev(UI_EV_STATE); bstep(STATE);
    bev(UI_EV_PLAY); bev(UI_EV_STATE); bstep(STATE);
    bev(UI_EV_OK); bstep(SCREEN);
    bticks(60);
    bev(UI_EV_OK); bev(UI_EV_STATE); bstep(STATE);
    bev(UI_EV_OK); bev(UI_EV_STATE); bstep(STATE);
    now.title = "Paper Boats"; now.track = 2; now.elapsed = 0;
    bev(UI_EV_TRACK); bstep(STATE);
    bev(UI_EV_BACK); bstep(SCREEN);
    bev(UI_EV_BACK); bstep(SCREEN);
    bev(UI_EV_BACK); bstep(SCREEN);
}

static void bench(void)
{
    static const uint8_t themes[2] = { 2, 0 };   /* retro (the AP30 default), dark: as T21 */
    for (bt = 0; bt < 2; bt++)
        bench_script(themes[bt]);
    /* the report: in the log, and on the panel in the UI's own font */
    const struct ui_theme *th = &ui_themes[0];
    const struct ui_font *f = th->type[0].caption;
    (void)app_gfx_sync(&lease);
    ui_fill(&cv, 0, 0, lease.w - 1, lease.h - 1, 0);
    int y = 14;
    ui_text(&cv, 34, y, "T23: the UI app, scene through the lease", f, 0xFFFFu);
    y += 14;
    ui_text(&cv, 34, y, "steps, draw us / max, flush us, call us, px", f, 0xC618u);
    y += 16;
    for (int t = 0; t < 2; t++) {
        ui_text(&cv, 34, y, t ? "dark" : "retro", f, t ? 0x07E0u : 0xFD20u);
        y += 14;
        for (int k = 0; k < KINDS; k++) {
            const struct acc *a = &acc[t][k];
            uint32_t n = a->n ? a->n : 1u;
            struct buf b = { { 0 }, 0 };
            b_str(&b, kname[k]); b_str(&b, " "); b_dec(&b, a->n); b_str(&b, " "); b_dec(&b, a->draw_us / n);
            b_str(&b, "/"); b_dec(&b, a->draw_max); b_str(&b, " "); b_dec(&b, a->flush_us / n); b_str(&b, " ");
            b_dec(&b, a->call_us / n); b_str(&b, " "); b_dec(&b, a->px / n);
            ui_text(&cv, 34, y, b.s, f, 0xFFFFu);
            y += 13;
            struct buf l = { { 0 }, 0 };
            b_str(&l, "T23 "); b_str(&l, t ? "DARK " : "RETRO "); b_str(&l, b.s);
            logb(&l);
        }
        y += 4;
    }
    ui_text(&cv, 34, y + 4, "A: on to the UI", f, 0xC618u);
    (void)app_gfx_flush(0, 0);
    for (;;) {
        struct app_event e;
        while (app_input_get(&e) == 1)
            if (e.key == APP_KEY_A && e.type == APP_IN_PRESS) return;
        (void)app_input_wait(1000u);
    }
}
