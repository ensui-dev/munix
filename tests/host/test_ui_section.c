/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * A product's [ui] section (docs/new-firmware.md) as ui/core and the shell see it: built once with one theme, one style,
 * no Large text and the hero size for a clock's characters alone (LEAN), and once without a section. Checks the name,
 * what is left out, that a character that was not made keeps its width and draws the empty box, and that
 * Settings has no row without a choice.
 */
#include <stdio.h>
#include <string.h>
#include "munix/ui_shell.h"

#define W 296
#define H 240
static uint16_t px[W * H];
static int fails;
#define CHECK(x) do { if (!(x)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static int made(const struct ui_font *f, char ch) { return !ui_is_stored(f, &f->glyph[ch - 0x20]); }

static int ink(const struct ui_font *f, const char *s)   /* pixels drawn */
{
    struct ui_canvas c;
    ui_canvas_rows(&c, px, W, H, W);
    memset(px, 0, sizeof px);
    ui_text_bg(&c, 4, 4, s, f, 0xFFFF, 0);
    int n = 0;
    for (int i = 0; i < W * H; i++) n += px[i] != 0;
    return n;
}
static int row_named(struct ui_shell *sh, const char *name)
{
    int n = 0;
    for (int i = 0; ui_shell_setting_at(sh, i) >= 0; i++) n += !strcmp(ui_set_labels[ui_shell_setting_at(sh, i)], name);
    return n;
}

int main(void)
{
    const struct ui_type *t = &ui_themes[0].type[0];
    struct ui_shell sh;
    struct ui_canvas c;
    struct ui_now now;
    static const struct ui_shell_ops ops;
    memset(&now, 0, sizeof now);
    now.playing = -1;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&sh, &c, 0, 0, 0, &ops, &now);
    int all = 0;
    while (ui_shell_setting_at(&sh, all) >= 0) all++;
#if defined(LEAN)
    CHECK(!strcmp(ui_tab->name, "Stopwatch") && ui_tab->nthemes == 1 && !strcmp(ui_themes[0].name, "dark"));
    CHECK(ui_tab->lacks == (UI_LACKS_PIXEL | UI_LACKS_LARGE));
    CHECK(ui_theme_by_id(0) == &ui_themes[0] && ui_theme_by_id(2) == &ui_themes[0]);   /* not in this image */
    CHECK(!memcmp(&ui_themes[0].type[0], &ui_themes[0].type[1], sizeof *t));
    CHECK(!memcmp(&ui_themes[0].type[0], &ui_themes[0].type_large[0], sizeof *t));
    CHECK(ink(t->hero, "12:34.5") > 100 && ink(t->hero, "Stopwatch") > 100);
    for (const char *s = "0123456789:.Stopwatch"; *s; s++) CHECK(made(t->hero, *s));
    CHECK(!made(t->hero, 'Q') && ui_text_width(t->hero, "Q") > 5 && ink(t->hero, "Q") > 0);
    CHECK(!made(t->heading, 'a') && made(t->body, 'Q') && ink(t->body, "Anything else") > 100);
    CHECK(!row_named(&sh, "Theme") && !row_named(&sh, "Font") && !row_named(&sh, "Text size"));
    CHECK(row_named(&sh, "Row size") == 1 && all == UI_SET_ROWS - 8);
#else
    CHECK(!strcmp(ui_tab->name, "MUNIX") && ui_tab->nthemes == 4 && !ui_tab->lacks);
    static const char *const by_id[4] = { "dark", "light", "retro", "retro lcd" };    /* (kept in settings: never renumbered) */
    for (unsigned i = 0; i < 4; i++) CHECK(!strcmp(ui_theme_by_id(i)->name, by_id[i]));
    CHECK(ui_theme_by_id(4) == &ui_themes[0] && ui_theme_by_id(255) == &ui_themes[0]);
    CHECK(made(t->hero, 'Q') && made(t->heading, 'a') && ink(t->hero, "Q") > 50);
    CHECK(row_named(&sh, "Theme") == 1 && row_named(&sh, "Font") == 1 && row_named(&sh, "Text size") == 1);
    CHECK(all == UI_SET_ROWS - 5);               /* (no Power off, no Bluetooth and no library here) */
#endif
    /* every row that is there can be stepped, drawn and left, whatever is missing above it */
    sh.scr = UI_SCR_SETTINGS;
    for (int i = 0; i < all; i++) {
        sh.sel[UI_SCR_SETTINGS] = i;
        ui_shell_event(&sh, UI_EV_RIGHT, 0, 1000u);
        CHECK(ui_shell_draw(&sh));
        if (sh.sub) ui_shell_event(&sh, UI_EV_BACK, 0, 1000u);
        CHECK(sh.scr == UI_SCR_SETTINGS && !sh.sub && sh.sel[UI_SCR_SETTINGS] == i);
    }
    ui_shell_event(&sh, UI_EV_BACK, 0, 1000u);
    CHECK(sh.scr == UI_SCR_MENU);
    if (fails) return 1;
    fprintf(stderr, "ok ui section\n");
    return 0;
}
