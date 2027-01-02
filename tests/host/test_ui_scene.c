/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ui/scene against full redraws (tools/tests/test_ui_scene_host.py). One shell, one script of
 * events (navigation, playback seconds, play / pause, battery, settings, every theme and both layouts); after every
 * step the same state is drawn three ways on three canvases:
 *   A  ui_shell_draw (the whole screen on every change: an image without the player's ui/scenes; until UI backlog C-8 it was the
 *      hand-written partial redraws)
 *   B  ui_shell_draw_scene (rebuild, diff, paint the damage)
 *   R  a full redraw
 * A and B must both equal R, and B must not change a pixel outside the rectangles it reports. Per kind of step it
 * counts the pixels each path sends to the panel, the rectangles, and the pixels that really changed (the lower
 * bound), and prints the estimated flush time of each with the AP30 cost model (20 us + 65 ns per pixel).
 */
#define _POSIX_C_SOURCE 199309L
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "munix/ui_shell.h"
#include "munix/ui_shell_settings.h"
#include "munix/ui_scene.h"
#include "munix/ui_theme_gen.h"

#define W 296
#define H 240
static uint16_t fa[W * H], fb[W * H], fr[W * H], before[W * H], fc[W * H];
static uint8_t inset[62];
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* a fake library, as test_ui_shell.c */
static int depth, played = -1, plays, skips, vol;
static const char *ftitle(void *c) { (void)c; return depth ? "Ambient" : "MUSIC"; }
static int fcount(void *c) { (void)c; return depth ? 20 : 3; }
static void fitem(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    if (!depth) {
        it->icon = UI_ICON_FOLDER;
        snprintf(l, ls, "Folder %d", i + 1);
    } else {
        it->icon = UI_ICON_NOTE;
        snprintf(l, ls, "%02d Track number %d", i + 1, i + 1);
        snprintf(v, vs, "%d:%02d", 3 + i % 4, (i * 7) % 60);
    }
}
static int fopen_(void *c, int i) { (void)c; if (!depth) { depth = 1; return 1; } played = i; return 2; }
static int fup(void *c) { (void)c; if (depth) { depth = 0; return 1; } return 0; }
static struct ui_now now;
static void pp(void *c) { (void)c; plays++; now.playing ^= 1; }
static void skip(void *c, int d) { (void)c; skips += d; }
static void volume(void *c, int d) { (void)c; vol += d; }
static void prefs_keep(void *c, const struct ui_prefs *p);
static const struct ui_shell_ops ops = { 0, ftitle, fcount, fitem, fopen_, fup, pp, skip, volume, prefs_keep, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

static uint8_t disk[64 * 512];
static int rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; memcpy(b, disk + lba * 512u, n * 512u); return 0; }
static int wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; memcpy(disk + lba * 512u, b, n * 512u); return 0; }
static const struct cfg_io io = { 0, rd, wr };
static struct cfg_store st;
static struct settings set;
static void prefs_keep(void *c, const struct ui_prefs *p) { (void)c; ui_prefs_keep(&set, p, 0); }

static struct ui_canvas ca, cb, cr, cc;
static struct ui_shell sh;
static struct ui_scene scene, scene_c;           /* scene_c: the same, on a canvas of the AP30's column order */
static const struct ui_scene_cost ap30 = UI_SCENE_COST_AP30;

enum { NAV, TICK, STATE, SCREEN, KINDS };
static const char *kind_name[KINDS] = { "navigation", "playback second", "play/pause, battery", "screen change" };
static struct { uint64_t steps, a_px, a_rects, b_px, b_rects, real_px, b_painted, a_fc, a_fp, b_fc, b_fp, kept;
                double a_us, b_us, a_t, b_t; } m[KINDS];
#if defined(UI_FILL_STATS)
extern unsigned long long ui_fill_calls, ui_fill_px, ui_run_calls, ui_run_px;
static uint16_t fh[W * H];
static struct ui_canvas ch;
static unsigned long long col_full[2][KINDS], col_scene[2][KINDS];   /* runs on the column canvas: calls, px */
#define FILLS(c, p) ((c) = ui_fill_calls, (p) = ui_fill_px)
#else
#define FILLS(c, p) ((c) = 0, (p) = 0)
#endif

static uint64_t box_px(const struct ui_box *b) { return (uint64_t)(b->x1 - b->x0 + 1) * (uint64_t)(b->y1 - b->y0 + 1); }
static double flush_us(const struct ui_box *b, int n)
{
    double us = 0;
    for (int i = 0; i < n; i++) us += ap30.rect_ns / 1000.0 + ap30.px_ns * (double)box_px(&b[i]) / 1000.0;
    return us;
}
static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static int moves;                                        /* steps the scene moved pixels instead of repainting */
static uint64_t frames = 0xCBF29CE484222325ull;          /* FNV-1a of every frame drawn by the scene */
static void step(int kind)
{
    struct ui_shell sb = sh, ref = sh, sc = sh;
    sb.c = &cb; sb.u.c = &cb;
    ref.c = &cr; ref.u.c = &cr;
    ref.dirty = UI_DIRTY_ALL;
    unsigned long long fc0, fp0, fc1, fp1, fc2, fp2;
#if defined(UI_FILL_STATS)
    struct ui_shell full_before = sh;
#endif
    FILLS(fc0, fp0);
    double t0 = now_s();
    ui_shell_draw(&sh);
    double t1 = now_s();
    FILLS(fc1, fp1);
    memcpy(before, fb, sizeof fb);
    ui_shell_draw_scene(&sb, &scene);
    double t2 = now_s();
    FILLS(fc2, fp2);
    m[kind].a_fc += fc1 - fc0; m[kind].a_fp += fp1 - fp0; m[kind].b_fc += fc2 - fc1; m[kind].b_fp += fp2 - fp1;
    moves += scene.scroll_dy != 0;
    ui_shell_draw(&ref);
                                                 /* the column-order canvas (the AP30 frame buffer's layout): the
                                                    scroll's moves per column */
    sc.c = &cc; sc.u.c = &cc;
#if defined(UI_FILL_STATS)
    unsigned long long r0 = ui_run_calls, p0 = ui_run_px;
#endif
    ui_shell_draw_scene(&sc, &scene_c);
#if defined(UI_FILL_STATS)
    col_scene[0][kind] += ui_run_calls - r0; col_scene[1][kind] += ui_run_px - p0;
    {
        struct ui_shell sh2 = full_before;        /* path A on a column canvas, from the same state */
        sh2.c = &ch; sh2.u.c = &ch;
        r0 = ui_run_calls; p0 = ui_run_px;
        ui_shell_draw(&sh2);
        col_full[0][kind] += ui_run_calls - r0; col_full[1][kind] += ui_run_px - p0;
    }
#endif
    int col_same = 1;
    for (int y = 0; y < H && col_same; y++)
        for (int x = 0; x < W; x++)
            if (fc[(W - 1 - x) * H + y] != fr[y * W + x]) { col_same = 0; break; }
    CHECK(col_same);
    if (!col_same && fails < 3) fprintf(stderr, "  column canvas differs: step %llu, kind %d, screen %d\n",
                                         (unsigned long long)m[kind].steps, kind, sh.scr);
    m[kind].steps++;
    m[kind].a_t += t1 - t0;
    m[kind].b_t += t2 - t1;
    for (int k = 0; k < sh.ndrawn; k++) m[kind].a_px += box_px(&sh.drawn[k]);
    m[kind].a_rects += (uint64_t)sh.ndrawn;
    m[kind].a_us += flush_us(sh.drawn, sh.ndrawn);
    for (int k = 0; k < sb.ndrawn; k++) m[kind].b_px += box_px(&sb.drawn[k]);
    m[kind].b_rects += (uint64_t)sb.ndrawn;
    m[kind].b_us += flush_us(sb.drawn, sb.ndrawn);
    m[kind].b_painted += scene.st_painted;
    m[kind].kept += scene.st_kept;
    int outside = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int k = y * W + x;
            if (fb[k] != before[k]) {
                m[kind].real_px++;
                int in = 0;
                for (int r = 0; r < sb.ndrawn && !in; r++)
                    in = x >= sb.drawn[r].x0 && x <= sb.drawn[r].x1 && y >= sb.drawn[r].y0 && y <= sb.drawn[r].y1;
                outside += !in;
            }
        }
    CHECK(outside == 0);
    for (int k = 0; k < W * H; k++)                         /* every frame, for the shared-tables build to match */
        frames = (frames ^ fb[k]) * 0x100000001B3ull;
    CHECK(memcmp(fa, fr, sizeof fa) == 0);
    int same = memcmp(fb, fr, sizeof fb) == 0;
    CHECK(same);
    if (!same) {
        for (int k = 0; k < W * H; k++)
            if (fb[k] != fr[k]) {
                fprintf(stderr, "  scene differs first at x %d y %d (screen %d, theme %u, kind %d) %04x vs %04x\n",
                        k % W, k / W, sh.scr, set.v.theme, kind, fb[k], fr[k]);
                break;
            }
    }
    sh.dirty = 0;
}

static uint32_t clock_ms = 1000;                 /* each event 200 ms after the last: no wheel acceleration */
static void ev(enum ui_ev e, int arg) { clock_ms += 200; ui_shell_event(&sh, e, arg, clock_ms); }

/* a font fallback with one glyph (U+3042, a 3 x 3 ring): the font set changing under the same strings (a card with
   the font file pulled or put back) must repaint them, though their code points and places did not change */
static const uint16_t fb_mask[3] = { 0x7u, 0x5u, 0x7u };
static const struct ui_glyph fb_g = { 9, 1, 3, 3, 3, 0 };
static struct { const struct ui_font *of; struct ui_font f; } fb_fonts[8];
static int fb_on;
static void fb_prefetch(void *ctx, const struct ui_font *f, const char *str) { (void)ctx; (void)f; (void)str; }
static int fb_glyph(void *ctx, const struct ui_font *f, uint32_t cp, const struct ui_font **as,
                    const struct ui_glyph **g)
{
    (void)ctx;
    if (!fb_on || cp != 0x3042u) return 0;
    int k = 0;
    while (k < 7 && fb_fonts[k].of && fb_fonts[k].of != f) k++;
    if (fb_fonts[k].of != f) {
        fb_fonts[k].of = f;
        fb_fonts[k].f = *f;
        fb_fonts[k].f.bpp = 1; fb_fonts[k].f.mask_bits = 16; fb_fonts[k].f.columns = 0; fb_fonts[k].f.bits.m16 = fb_mask;
    }
    *as = &fb_fonts[k].f;
    *g = &fb_g;
    return 1;
}
static const struct ui_font_ext fb_ext = { fb_glyph, 0, fb_prefetch };
static void font_set(int on)                     /* as the UI app on a new font set: all dirty */
{
    if (on) { fb_on = 1; ui_font_set_ext(&fb_ext); }   /* a fallback installed */
    else { fb_on = 0; ui_font_changed(); }       /* its glyphs gone behind the same ext (the font file's card out) */
    sh.dirty = UI_DIRTY_ALL;
}

static void ticks(int n) { for (int i = 0; i < n; i++) { now.elapsed++; ev(UI_EV_TICK, 0); step(TICK); } }

static void script(void)
{
    struct ui_prefs pr = ui_prefs_from(&set.v);
    ui_shell_init(&sh, &ca, inset, 62, &pr, &ops, &now);
    depth = 0;
    step(SCREEN);                                 /* the menu */
    int tiles = !sh.u.t->retro;                   /* modern: 2 x 2 tiles, the next entry is to the right (L-4) */
    ev(tiles ? UI_EV_RIGHT : UI_EV_DOWN, 0); step(NAV);
    ev(tiles ? UI_EV_LEFT : UI_EV_UP, 0); step(NAV);
    ev(tiles ? UI_EV_RIGHT : UI_EV_DOWN, 0); step(NAV);
    ticks(5);                                     /* the now-playing bar under the menu */
    ev(UI_EV_OK, 0); step(SCREEN);                /* Folders */
    ev(UI_EV_DOWN, 0); step(NAV);
    ev(UI_EV_OK, 0); step(SCREEN);                /* into a folder of 20 */
    for (int i = 0; i < 14; i++) { ev(UI_EV_DOWN, 0); step(NAV); }   /* moves, then scrolls */
    for (int i = 0; i < 4; i++) { ev(UI_EV_UP, 0); step(NAV); }
    for (int i = 0; i < 12; i++) { ev(UI_EV_DOWN, 0); step(NAV); }   /* scrolls to the end and wraps to the top */
    for (int i = 0; i < 6; i++) { ev(UI_EV_UP, 0); step(NAV); }      /* wraps to the end, scrolls up */
    if (sh.p.wheel)                              /* the wheel: several rows a step, both ways */
        for (int k = 0; k < 8; k++) { ev(UI_EV_WHEEL, k & 4 ? 3 : -2); step(NAV); }
    ev(UI_EV_DOWN, 0); ev(UI_EV_DOWN, 0); ev(UI_EV_DOWN, 0); step(NAV);   /* three moves in one draw */
    ticks(10);
    now.battery = now.battery > 10 ? now.battery - 1 : 90;
    ev(UI_EV_BATTERY, 0); step(STATE);
    now.volume = UI_VOL_ON | 40u; ev(UI_EV_VOLUME, 0); step(STATE);       /* the volume (L-9): shown, */
    now.volume = UI_VOL_ON | 9u; ev(UI_EV_VOLUME, 0); step(STATE);        /* narrower, */
    now.volume = UI_VOL_ON | 100u; ev(UI_EV_VOLUME, 0); step(STATE);      /* wider, */
    now.volume |= UI_VOL_MUTED; ev(UI_EV_VOLUME, 0); step(STATE);         /* muted, */
    now.volume = UI_VOL_ON | 81u | UI_VOL_LIMIT(81) | UI_VOL_DB(40); ev(UI_EV_VOLUME, 0); step(STATE);   /* in dB, */
    sh.resume_s = 5; ev(UI_EV_VOLUME, 0); step(STATE);                    /* (a countdown waits under the volume) */
    sh.resume_s = 0;
    now.volume |= UI_VOL_REFUSED; ev(UI_EV_VOLUME, 0); step(STATE);       /* and at the limit (L-14) */
    ev(UI_EV_PLAY, 0); ev(UI_EV_STATE, 0); step(STATE);
    ev(UI_EV_PLAY, 0); ev(UI_EV_STATE, 0); step(STATE);
    ev(UI_EV_OK, 0); step(SCREEN);                /* Now playing */
    ticks(60);
    unsigned keep = now.elapsed;
    now.elapsed = 598; now.length = 900;          /* across 9:59 -> 10:00 (the text gets wider) */
    ev(UI_EV_TICK, 0); step(TICK);
    ticks(3);
    now.elapsed = keep; now.length = 245;
    ev(UI_EV_TICK, 0); step(TICK);
    ev(UI_EV_OK, 0); ev(UI_EV_STATE, 0); step(STATE);
    ev(UI_EV_OK, 0); ev(UI_EV_STATE, 0); step(STATE);
    now.title = "Paper Boats"; now.track = 2;
    ev(UI_EV_TRACK, 0); step(STATE);              /* a new track: its texts and cover */
    const char *title = now.title;
    now.title = "\xe3\x81\x82 Paper Boats";       /* U+3042 first: the same place in both font sets */
    ev(UI_EV_TRACK, 0); step(STATE);
    font_set(1); step(STATE);                     /* the font file appears: the ring instead of the box */
    ticks(2);
    font_set(0); step(STATE);                     /* and goes: the box again */
    now.title = title;
    ev(UI_EV_TRACK, 0); step(STATE);
    ev(UI_EV_BACK, 0); step(SCREEN);
    ev(UI_EV_BACK, 0); step(SCREEN);
    ev(UI_EV_BACK, 0); step(SCREEN);              /* the menu */
    if (tiles) ev(UI_EV_DOWN, 0);                 /* Folders to Settings: the row below (tiles), two down (list) */
    else { ev(UI_EV_DOWN, 0); ev(UI_EV_DOWN, 0); }
    step(NAV);
    ev(UI_EV_OK, 0); step(SCREEN);                /* Settings */
    for (int i = 0; i < 7; i++) { ev(UI_EV_DOWN, 0); step(NAV); }
    for (int i = 0; i < 7; i++) { ev(UI_EV_UP, 0); step(NAV); }
    ev(UI_EV_DOWN, 0); ev(UI_EV_DOWN, 0); ev(UI_EV_DOWN, 0); step(NAV);
    ev(UI_EV_OK, 0); step(STATE);                 /* Now playing layout: a value only */
    ev(UI_EV_BACK, 0); step(SCREEN);
    if (tiles) { ev(UI_EV_UP, 0); ev(UI_EV_LEFT, 0); }   /* Settings to Now playing: up a row, left a column */
    else { ev(UI_EV_UP, 0); ev(UI_EV_UP, 0); ev(UI_EV_UP, 0); }
    step(NAV);
    ev(UI_EV_OK, 0); step(SCREEN);                /* Now playing in the other layout */
    ticks(30);
    struct ui_now was = now;                      /* nothing loaded, then a track whose length is not known yet, and its
                                                     length: on Now playing and in the now-playing bar */
    for (int k = 0; k < 2; k++) {
        now.playing = -1; now.elapsed = now.length = 0;
        ev(UI_EV_STATE, 0); step(STATE);
        now.playing = 0;
        ev(UI_EV_STATE, 0); step(STATE);
        now.playing = was.playing; now.elapsed = was.elapsed; now.length = was.length;
        ev(UI_EV_STATE, 0); step(STATE);
        if (!k) { ev(UI_EV_BACK, 0); step(SCREEN); }
    }
}

#if defined(MUNIX_APP)
extern const struct ui_tables ui_tables_board;     /* compiled without MUNIX_APP: the base's copy */
#endif

int main(void)
{
    for (int y = 0; y < 62; y++) {
        int x = 0;
        while ((62 - x) * (62 - x) + (62 - y) * (62 - y) > 62 * 62) x++;
        inset[y] = (uint8_t)x;
    }
#if defined(MUNIX_APP)
    /* the UI built as an app: every table through the shared pointer; refused for another panel or version */
    CHECK(ui_tables_use(&ui_tables_board, UI_TABLES_VERSION, 1, W, H + 1) == -1);
    CHECK(ui_tables_use(&ui_tables_board, UI_TABLES_VERSION + 1u, 1, W, H) == -1);
    CHECK(ui_tables_use(&ui_tables_board, UI_TABLES_VERSION, 0, W, H) == -1);
    CHECK(ui_tables_use(&ui_tables_board, UI_TABLES_VERSION, 1, W, H) == 0);
    CHECK(ui_tab->inset_rows == 62 && memcmp(ui_tab->inset, inset, 62) == 0);   /* the board's corners */
#endif
    ui_canvas_rows(&ca, fa, W, H, W);
    ui_canvas_rows(&cb, fb, W, H, W);
    ui_canvas_rows(&cr, fr, W, H, W);
    ui_canvas_columns_rtl(&cc, fc, W, H);
#if defined(UI_FILL_STATS)
    ui_canvas_columns_rtl(&ch, fh, W, H);
#endif
    now = (struct ui_now){ "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
                           "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ", { 5, 9, 3, 7 },
                           0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
    CHECK(cfg_open(&st, &io, 0, 8, 2) == CFG_FRESH);
    settings_load(&set, &st);
    /* ui_node_rows_scroll works its last row's box out of the first: as ui_list_row_box has it, in every theme and row
       size, in a window and without */
    for (int k = 0; k < ui_tab->nthemes; k++) {
        struct ui v;
        ui_init(&v, &ca, &ui_themes[k], -1, inset, 62);
        for (int z = 0; z < 4; z++) {
            int rh = ui_m.row_h[z], y0, rows, boxed;
            struct ui_box o, in;
            ui_list_place(&v, 1000, rh, &y0, &rows, &o, &in, &boxed);
            CHECK(rows > 1 && boxed == v.t->retro);
            for (int b = 0; b < 2; b++)
                for (int i = 0; i < rows; i++) {
                    struct ui_box a = ui_list_row_box(&v, 0, y0, rh, b ? &in : 0), r = ui_list_row_box(&v, i, y0, rh, b ? &in : 0);
                    CHECK(r.x0 == a.x0 && r.x1 == a.x1 && r.y0 == a.y0 + i * rh && r.y1 == r.y0 + rh - 1);
                }
        }
    }
    ui_scene_init(&scene, &ap30);
    ui_scene_init(&scene_c, &ap30);
    static const unsigned themes[4] = { 2, 3, 0, 1 };     /* retro (the AP30 default), retro lcd, dark, light */
    for (int p = 0; p < 4; p++) {
        set.v.theme = (uint8_t)themes[p];
        set.v.font = p == 2;                              /* dark in the pixel font, light smooth */
        set.v.np_layout = 0;
        set.v.density = (uint8_t)(p % 3);
        set.v.wheel = (uint8_t)(p & 1);          /* the wheel scrolls lists in two of the four passes */
        script();
    }
    printf("%-20s %6s %10s %8s %10s %8s %10s %9s %9s\n", "kind", "steps", "full px", "full us", "scene px",
           "scene us", "changed px", "full ms*", "scene ms*");
    for (int k = 0; k < KINDS; k++) {
        double n = m[k].steps ? (double)m[k].steps : 1.0;
        printf("%-20s %6llu %10.0f %8.0f %10.0f %8.0f %10.0f %9.3f %9.3f\n", kind_name[k],
               (unsigned long long)m[k].steps, (double)m[k].a_px / n, m[k].a_us / n, (double)m[k].b_px / n,
               m[k].b_us / n, (double)m[k].real_px / n, m[k].a_t / n * 1e3, m[k].b_t / n * 1e3);
    }
    printf("(per step; px sent and flush us by the AP30 model; * host CPU time, for the ratio only)\n");
#if defined(UI_FILL_STATS)
    for (int k = 0; k < KINDS; k++)
        if (m[k].steps)
            printf("fills %-20s full %6.1f calls %8.0f px   scene %6.1f calls %8.0f px\n", kind_name[k],
                   (double)m[k].a_fc / (double)m[k].steps, (double)m[k].a_fp / (double)m[k].steps,
                   (double)m[k].b_fc / (double)m[k].steps, (double)m[k].b_fp / (double)m[k].steps);
    for (int k = 0; k < KINDS; k++)
        if (m[k].steps)
            printf("runs (columns) %-20s full %7.0f runs %8.0f px   scene %7.0f runs %8.0f px\n", kind_name[k],
                   (double)col_full[0][k] / (double)m[k].steps, (double)col_full[1][k] / (double)m[k].steps,
                   (double)col_scene[0][k] / (double)m[k].steps, (double)col_scene[1][k] / (double)m[k].steps);
#endif
    printf("scene memory: %zu bytes\n", sizeof scene);
    printf("scroll moves: %d\n", moves);
    printf("memo: %.1f nodes kept per playback second, %.1f per navigation\n",
           (double)m[TICK].kept / (double)(m[TICK].steps ? m[TICK].steps : 1),
           (double)m[NAV].kept / (double)(m[NAV].steps ? m[NAV].steps : 1));
    CHECK(m[TICK].kept >= 4 * m[TICK].steps);    /* a playback second keeps its track's nodes (UI backlog C-4) */
    CHECK(moves >= 40);                          /* the scrolls above moved their rows (UI backlog C-1) */
    printf("frames %016llx\n", (unsigned long long)frames);
    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
