/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Settings > Theme with theme files (UI backlog S-1 to S-3, S-6), on the host: the shell with the theme files named
 * on the command line, driven by keys through every theme and screen. After each step the scene's frame (only what
 * changed is painted) equals the same screen drawn whole.
 *   t OUT FILE.mthm...            OUT: a directory for each theme's screens as PPM, or - */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/crc32.h"
#include "munix/ui_scene.h"
#include "munix/ui_shell.h"
#include "munix/ui_themefile.h"
#include "munix/ui_theme_gen.h"

#define W 296
#define H 240
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum { FILES = 16 };

static uint16_t fa[W * H], fb[W * H];
static struct ui_canvas ca, cb;
static struct ui_shell sh;
static struct ui_scene sc;
static struct ui_now now;
static uint8_t inset[62];
static const char *out;
static int checks, applied, broken = -1;

static struct { uint32_t b[UI_THM_MAX / 4]; uint32_t n; struct ui_thm t; struct ui_theme th; } file[FILES];
static int nfiles;

static int t_item(void *c, int i, char *l, unsigned ls, uint16_t sw[2])
{
    (void)c;
    if (i >= nfiles) return 0;
    if (!ls) return 1;
    const struct ui_thm_file *f = (const struct ui_thm_file *)file[i].b;
    snprintf(l, ls, "%s", f->name);
    sw[0] = f->col[UI_THC_BG];
    sw[1] = f->col[UI_THC_BOOT_FIELD];
    return 1;
}
static int t_load(void *c, int i)
{
    (void)c;
    if (i == broken || ui_thm_open(&file[i].t, file[i].b, file[i].n, ui_tables_board.columns_rtl, munix_crc32) ||
        ui_thm_theme(&file[i].t, ui_themes, UI_THEMES, &file[i].th)) return 0;
    ui_shell_theme_file(&sh, &file[i].th, &file[i].t);
    return 1;
}
static const char *ftitle(void *c) { (void)c; return "Ambient"; }
static int fcount(void *c) { (void)c; return 9; }
static void fitem(void *c, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    static const char *const n[9] = { "Field Recordings", "Live 2019", "01 Morning Light", "02 Harbour at Dusk",
                                      "03 Paper Boats", "04 Long Weekend", "05 The Quiet Field", "06 Salt and Glass",
                                      "07 Night Ferry" };
    (void)c;
    it->icon = i < 2 ? UI_ICON_FOLDER : i == 2 ? UI_ICON_PLAY : UI_ICON_NOTE;
    snprintf(l, ls, "%s", n[i]);
    snprintf(v, vs, "%s", i < 2 ? "" : "4:05");
}
static int fopen_(void *c, int i) { (void)c; (void)i; return 2; }
static int fup(void *c) { (void)c; return 0; }
static void pp(void *c) { (void)c; }
static void nop(void *c, int d) { (void)c; (void)d; }
static void apply(void *c, const struct ui_prefs *p) { (void)c; (void)p; applied++; }
static const struct ui_shell_ops ops = { 0, ftitle, fcount, fitem, fopen_, fup, pp, nop, nop, apply, 0, t_item, t_load, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

static void step(void)
{
    ui_shell_draw_scene(&sh, &sc);
    struct ui_shell s2 = sh;
    s2.c = s2.u.c = &cb;
    s2.dirty = UI_DIRTY_ALL;
    ui_shell_draw(&s2);
    for (int i = 0; i < W * H; i++)
        if (fa[i] != fb[i]) {
            fprintf(stderr, "x %d y %d (screen %d, sub %d, %s): scene %04x, whole %04x\n", i % W, i / W, sh.scr, sh.sub,
                    sh.ext ? sh.p.theme_file : sh.u.t->name, fa[i], fb[i]);
            exit(1);
        }
    checks++;
}
static void key(enum ui_ev e) { ui_shell_event(&sh, e, 0, 1000); step(); }

static void shot(const char *what)
{
    if (out[0] == '-') return;
    char p[512];
    snprintf(p, sizeof p, "%s/%s_%s.ppm", out, sh.ext ? sh.p.theme_file : sh.u.t->name, what);
    FILE *f = fopen(p, "wb");
    CHECK(f);
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        int y = i / W, d = y < H - 1 - y ? y : H - 1 - y, x = i % W, e = d < 62 ? inset[d] : 0;
        uint16_t v = x < e || x >= W - e ? 0x5AEB : fa[i];
        fputc((v >> 11) * 255 / 31, f);
        fputc((v >> 5 & 63) * 255 / 63, f);
        fputc((v & 31) * 255 / 31, f);
    }
    fclose(f);
}

/* from Settings: to the menu, a folder, Now playing in both layouts and a long title, and back to Settings */
static void tour(void)
{
    int tiles = !sh.u.t->retro;
    CHECK(sh.scr == UI_SCR_SETTINGS && !sh.sub);
    shot("5settings");
    key(UI_EV_BACK);
    CHECK(sh.scr == UI_SCR_MENU);
    if (tiles) { key(UI_EV_UP); key(UI_EV_LEFT); } else { key(UI_EV_DOWN); }
    CHECK(sh.sel[UI_SCR_MENU] == 0);
    shot("1menu");
    if (tiles) key(UI_EV_RIGHT); else key(UI_EV_DOWN);
    shot("1menu_folders");
    key(UI_EV_OK);
    CHECK(sh.scr == UI_SCR_FOLDERS);
    while (sh.sel[UI_SCR_FOLDERS] != 3) key(UI_EV_DOWN);
    shot("2list");
    key(UI_EV_UP);
    shot("2list_playing");
    key(UI_EV_OK);
    CHECK(sh.scr == UI_SCR_NOW);
    shot("3now");
    for (int i = 0; i < 40; i++) { now.elapsed += 5; ui_shell_event(&sh, UI_EV_TICK, 0, 1000); step(); }
    const char *t = now.title;
    now.title = "A Very Long Title That Takes Both Of Its Lines Here";
    ui_shell_event(&sh, UI_EV_TRACK, 0, 1000); step();
    shot("3now_long");
    now.title = t; now.elapsed = 83;
    ui_shell_event(&sh, UI_EV_TRACK, 0, 1000); step();
    struct ui_prefs p = sh.p;
    p.np_layout = 1;
    ui_shell_set_prefs(&sh, &p); step();
    shot("4now_top");
    p.np_layout = 0; p.text_size = 0; p.density = 2;
    ui_shell_set_prefs(&sh, &p); step();
    p.density = 1;
    ui_shell_set_prefs(&sh, &p); step();
    now.volume = UI_VOL_ON | 40u | UI_VOL_LIMIT(81);
    ui_shell_event(&sh, UI_EV_WHEEL, 1, 1000); step();
    shot("6volume");
    (void)ui_shell_time(&sh, 99999); step();
    key(UI_EV_BACK);
    key(UI_EV_BACK);
    CHECK(sh.scr == UI_SCR_MENU && sh.sel[UI_SCR_MENU] == 1);
    if (tiles) { key(UI_EV_LEFT); key(UI_EV_DOWN); key(UI_EV_RIGHT); } else { key(UI_EV_DOWN); key(UI_EV_DOWN); }
    key(UI_EV_OK);
    CHECK(sh.scr == UI_SCR_SETTINGS);
}

int main(int argc, char **argv)
{
    CHECK(argc >= 4 && argc - 2 <= FILES);       /* two files at least: one theme file after another */
    out = argv[1];
    for (; nfiles < argc - 2; nfiles++) {
        FILE *f = fopen(argv[nfiles + 2], "rb");
        CHECK(f);
        file[nfiles].n = (uint32_t)fread(file[nfiles].b, 1, sizeof file[nfiles].b, f);
        fclose(f);
    }
    for (int y = 0; y < 62; y++) {
        int x = 0;
        while ((62 - x) * (62 - x) + (62 - y) * (62 - y) > 62 * 62) x++;
        inset[y] = (uint8_t)x;
    }
    ui_canvas_rows(&ca, fa, W, H, W);
    ui_canvas_rows(&cb, fb, W, H, W);
    now = (struct ui_now){ "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
                           "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ", { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
    ui_shell_init(&sh, &ca, inset, 62, 0, &ops, &now);
    static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
    ui_scene_init(&sc, &cost);
    step();
    key(UI_EV_DOWN); key(UI_EV_RIGHT);
    key(UI_EV_OK);
    CHECK(sh.scr == UI_SCR_SETTINGS && sh.sel[UI_SCR_SETTINGS] == UI_SET_THEME && !sh.ext);
    int rows = 4 + nfiles;
    for (int i = 0; i < rows; i++) {             /* every theme from the list: used at once, then every screen in it */
        key(UI_EV_OK);
        CHECK(sh.sub == UI_SUB_THEME && sh.sel[UI_SCR_SETTINGS] == (i ? i - 1 : 0));   /* at the one in use */
        if (i) key(UI_EV_DOWN);
        int a0 = applied;
        key(UI_EV_OK);
        CHECK(applied == a0 + 1 && sh.sub == UI_SUB_THEME && sh.sel[UI_SCR_SETTINGS] == i);
        CHECK(i < 4 ? !sh.ext && !sh.p.theme_file[0] && sh.p.theme == i
                    : sh.ext == &file[i - 4].th &&
                      !strcmp(sh.p.theme_file, ((const struct ui_thm_file *)file[i - 4].b)->name) && sh.p.theme == 3);
        shot("0themes");
        key(UI_EV_LEFT);                         /* changes nothing */
        CHECK(applied == a0 + 1);
        key(UI_EV_BACK);
        CHECK(!sh.sub && sh.sel[UI_SCR_SETTINGS] == UI_SET_THEME);
        char v[UI_VAL_MAX];
        ui_shell_setting_value(&sh, UI_SET_THEME, v, sizeof v);
        CHECK(!strcmp(v, i == 0 ? "Dark" : i == 1 ? "Light" : i == 2 ? "Retro" : i == 3 ? "Retro LCD" : sh.p.theme_file));
        tour();
    }
    /* Left / Right on the row step through the same list and around its end */
    key(UI_EV_RIGHT);
    CHECK(!sh.ext && sh.p.theme == 0);
    key(UI_EV_LEFT);
    CHECK(sh.ext == &file[nfiles - 1].th);
    broken = nfiles - 2;                         /* a file that cannot be used: skipped by a step, */
    key(UI_EV_LEFT);
    CHECK(nfiles == 2 ? !sh.ext && sh.p.theme == 3 : sh.ext == &file[nfiles - 3].th);
    key(UI_EV_RIGHT);
    CHECK(sh.ext == &file[nfiles - 1].th);
    key(UI_EV_OK); key(UI_EV_UP);
    int a0 = applied;
    key(UI_EV_OK);                               /* and changes nothing when chosen */
    CHECK(applied == a0 && sh.ext == &file[nfiles - 1].th && sh.theme_bad == rows - 2);
    shot("0themes_damaged");
    int was = nfiles;                            /* the card goes with the list open at its end: a shorter list, */
    nfiles = 0;                                  /* the theme in use not in it */
    ui_shell_themes_changed(&sh); step();
    CHECK(sh.sel[UI_SCR_SETTINGS] == 0 && sh.first[UI_SCR_SETTINGS] == 0 && sh.theme_bad == -1 && sh.ext);
    nfiles = was;                                /* and comes back: at the one in use, in view */
    ui_shell_themes_changed(&sh); step();
    CHECK(sh.sel[UI_SCR_SETTINGS] == rows - 1 && sh.theme_bad == -1);
    CHECK(rows <= 7 || sh.first[UI_SCR_SETTINGS] > 0);
    key(UI_EV_UP);
    broken = -1;
    key(UI_EV_OK);                               /* (put right meanwhile) */
    CHECK(sh.theme_bad == -1 && sh.ext == &file[nfiles - 2].th);
    ui_shell_theme_file(&sh, 0, 0); step();      /* the owner takes it back: the built-in theme, the name kept */
    CHECK(!sh.ext && sh.p.theme_file[0] && !sh.u.thm);
    fprintf(stderr, "ok %d frames, %d themes\n", checks, rows);
    return 0;
}
