/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's own look (products/ap30-player/ui/look) on the host: random steps through its screens and then through
 * the shell with random keys, in every theme of the player. After each step the screen, where only what changed was
 * drawn, must be the same as one drawn whole; nothing may be drawn outside what is reported; and a second that passes
 * or a detent of the volume must stay cheap.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "munix/ui_look_scene.h"
#include "munix/ui_shell_view.h"

#define W 296
#define H 240
static uint16_t px[W * H], old[W * H], whole[W * H];
static struct ui u;
static struct ui_canvas c;
static struct ui_scene s, f;
static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
static int fails;
#define CHECK(x) do { if (!(x)) { if (fails++ < 10) printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static struct ui_now now = { .title = "Paper Boats", .artist = "The Lanterns", .album = "Paper Boats", .track = 3,
                             .tracks = 12, .elapsed = 72, .length = 200, .playing = 1, .battery = 69,
                             .volume = UI_VOL_ON | 41, .format = "FLAC 44.1 / 16" };
static struct ui_item item[40];
static char label[40][32];
static const char *const titles[4] = { "Paper Boats", "A Very Long Name For A Song That Never Ends Tonight", "Averyveryverylongsinglewordtitle",
                                       "\xe5\xa4\x9c\xe3\x81\xae\xe6\xb8\xaf\xe3\x81\xae\xe7\x81\xaf\xe3\x82\x8a\xe3\x81\xa8\xe9\xa2\xa8\xe3\x81\xae\xe6\xad\x8c\xe3\x81\xae" };

struct st { int scr, first, sel, over; unsigned vol; };     /* over: 0 none, 1 the volume, 2 a note, 3 a letter */
static void build(struct ui_scene *x, const struct st *t)
{
    static const struct lk_hint two[] = { { LK_A, "OPEN" }, { LK_B, "BACK" } }, one[] = { { LK_B, "STAY PAUSED" } };
    const struct lk_hint *h = t->over == 2 ? one : two;
    ui_scene_begin(x, (uint32_t)t->scr + 1u);
    if (t->scr == 1) lk_sc_list(x, &u, item + t->first, LK_LIST_ROWS, t->sel - t->first, t->first, 1, &now);
    else if (t->scr == 2) lk_sc_msg(x, &u, "Can't play", "No storage could be read", "Restart the player. If it stays, check its storage on a computer");
    else lk_sc_song(x, &u, &now);
    lk_sc_bands(x, &u, "Paper Boats", &now, h, t->over == 2 ? 1 : 2);
    if (t->over == 1) lk_sc_volume(x, &u, t->vol);
    if (t->over == 2) lk_sc_note(x, &u, "Music plays in 5 s", t->vol & 1u ? "USB mutes sound briefly" : 0);
    if (t->over == 3) {
        int k[UI_NEAR], n = 1 + (int)(t->vol % UI_NEAR);
        for (int i = 0; i < n; i++) k[i] = i * 4 + (int)(t->vol % 10u);
        lk_sc_letters(x, &u, k, n, (int)(t->vol >> 3) % n);
    }
}

static void outside(const struct ui_box *r, int n)     /* every pixel that changed lies in a reported rectangle */
{
    for (int i = 0; i < W * H; i++) {
        if (px[i] == old[i]) continue;
        int in = 0;
        for (int k = 0; k < n; k++) in |= i % W >= r[k].x0 && i % W <= r[k].x1 && i / W >= r[k].y0 && i / W <= r[k].y1;
        if (!in) { CHECK(!"drawn outside the reported rectangles"); return; }
    }
}

static uint32_t step(const struct st *t)
{
    memcpy(old, px, sizeof px);
    build(&s, t);
    CHECK(!s.overflow);
    int n = ui_scene_commit(&s, &u);
    outside(s.rect, n);
    struct ui_canvas keep = c;
    ui_canvas_rows(&c, whole, W, H, W);
    memset(whole, 0x55, sizeof whole);
    ui_scene_init(&f, &cost);
    build(&f, t);
    (void)ui_scene_commit(&f, &u);
    c = keep;
    CHECK(!memcmp(px, whole, sizeof px));
    return s.st_px;
}

static void screens(int th)
{
    struct st t = { 0, 0, 0, 0, 0 };
    ui_canvas_rows(&c, px, W, H, W);
    ui_init(&u, &c, &ui_themes[th], -1, 0, 0);
    ui_scene_init(&s, &cost);
    now.elapsed = 72;
    now.playing = 1;
    now.title = titles[0];
    (void)step(&t);
    now.elapsed++;
    CHECK(step(&t) < 1000);                      /* a second: digits and a cell */
    t.over = 1;
    t.vol = UI_VOL_ON | 41u | UI_VOL_LIMIT(70);
    (void)step(&t);
    t.vol++;
    CHECK(step(&t) < 3000);                      /* a detent: the number and a cell */
    for (int i = 0; i < 3000 && fails < 10; i++) {
        switch (rand() % 9) {
        case 0: case 1: case 2: t.sel += rand() % 2 ? 1 : -1; break;
        case 3: t.sel += rand() % 21 - 10; break;
        case 4: now.elapsed = (unsigned)rand() % (rand() % 4 ? 201u : 40000u); now.length = rand() % 3 ? 200u : 5000u; break;
        case 5: t.over = rand() % 4; t.vol = UI_VOL_ON | (unsigned)rand() % 101u | UI_VOL_LIMIT(rand() % 101) |
                    (rand() % 4 ? 0u : UI_VOL_MUTED) | (rand() % 4 ? 0u : UI_VOL_REFUSED); break;
        case 6: if (rand() % 4 == 0) t.scr = rand() % 3; break;
        case 7: now.playing = rand() % 3 - 1; now.title = titles[rand() % 4]; now.track = (unsigned)rand() % 13u; break;
        default: u.batt_pct = rand() % 2; now.battery = (unsigned)rand() % 101u; strcpy(u.bar_note, rand() % 3 ? "" : "4 s"); break;
        }
        t.sel = t.sel < 0 ? 0 : t.sel > 39 ? 39 : t.sel;
        if (t.sel < t.first) t.first = t.sel;
        if (t.sel >= t.first + LK_LIST_ROWS) t.first = t.sel - LK_LIST_ROWS + 1;
        (void)step(&t);
    }
}

/* ---- the shell ---- */
static int depth;
static int fcount(void *x) { (void)x; return depth ? 20 : 3; }
static void fitem(void *x, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)x;
    it->icon = depth ? i == 4 ? UI_ICON_PLAY : UI_ICON_NOTE : UI_ICON_FOLDER;
    snprintf(l, ls, "%s %d", depth ? "Song" : "Folder", i + 1);
    if (vs) v[0] = 0;
}
static int fopen_(void *x, int i) { (void)x; (void)i; if (!depth) { depth = 1; return 1; } return 2; }
static int fup(void *x) { (void)x; if (!depth) return 0; depth = 0; return 1; }
static void pp(void *x) { (void)x; now.playing = !now.playing; }
/* a library: "All songs" over 60 names at the letters with[], or without a name at the kana */
static uint32_t before[UI_LETTERS];
static int lib_in, lib_kana, sorted;
#define NAMES 60
static int letter_of(int name) { return name < 2 ? 0 : name < 50 ? 1 + name / 2 : name < 58 && lib_kana ? 27 + name % 8 / 4 * 5 : 37; }
static const uint32_t *lletters(void *x, int *names, int *off, const char **unit)
{
    (void)x;
    if (!lib_in || !sorted) return 0;
    for (int k = 0, n = 0; k < UI_LETTERS; before[k++] = (uint32_t)n) while (n < NAMES && letter_of(n) < k) n++;
    *names = NAMES;
    *off = 1;
    *unit = "song";
    return before;
}
static const char *ltitle(void *x) { (void)x; return lib_in ? "Songs" : "Library"; }
static int lcount(void *x) { (void)x; return lib_in ? NAMES + 1 : 3; }
static void litem(void *x, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)x;
    it->enabled = (uint8_t)(UI_ITEM_ON | UI_ITEM_YIELD);
    snprintf(l, ls, "%s %d", lib_in ? "Name" : "List", i - lib_in);
    if (vs) snprintf(v, vs, "%s", i % 3 ? "The Lanterns" : "");
}
static int lopen(void *x, int i) { (void)x; (void)i; if (lib_in) return 2; lib_in = 1; return 1; }
static int lup(void *x) { (void)x; if (!lib_in) return 0; lib_in = 0; return 1; }
static const char *lempty(void *x) { (void)x; return "No music here"; }
static int lmsg(void *x, const char *t[3]) { (void)x; (void)t; return 0; }
static const struct ui_lib_ops lib = { 0, ltitle, lcount, litem, lopen, lup, lletters, lempty, lmsg, 0 };
static const struct ui_shell_ops ops = { .lib = &lib, .folder_count = fcount, .folder_item = fitem, .folder_open = fopen_, .folder_up = fup, .play_pause = pp };

static void shell(int th)
{
    static struct ui_shell a, b;
    static struct ui_canvas cb;
    struct ui_prefs p;
    uint32_t ms = 1000;
    int seen = 0;
    ui_prefs_defaults(&p);
    p.theme = ui_themes[th].id;
    now.playing = 1;
    now.title = titles[0];
    ui_canvas_rows(&c, px, W, H, W);
    ui_canvas_rows(&cb, whole, W, H, W);
    ui_shell_init(&a, &c, 0, 0, &p, &ops, &now);
    ui_scene_init(&s, &cost);
    a.dirty = UI_DIRTY_ALL;
    (void)ui_shell_draw_scene(&a, &s);
    CHECK(a.u.t == &ui_themes[th]);              /* the theme by its id */
    for (int i = 0; i < 1500 && fails < 10; i++) {
        unsigned key = 1u + (unsigned)rand() % UI_KEYS;
        ms += 200;
        if (a.az && key >= UI_KEY_A && rand() % 3) key = 1u + (unsigned)rand() % 4u;     /* (stay in A-Z for a while) */
        seen |= (a.az ? 1 : 0) | (a.letter ? 2 : 0);
        if (rand() % 50 == 0) { lib_kana ^= 1; ui_shell_lib_row(&a, a.sel[UI_SCR_LIB]); }
        if (rand() % 6 == 0) { a.resume_s = (uint8_t)(rand() % 6); ui_shell_event(&a, UI_EV_STATE, 0, ms); }
        else if (rand() % 8 == 0) { now.volume = UI_VOL_ON | (unsigned)rand() % 101u; ui_shell_event(&a, UI_EV_VOLUME, 0, ms); }
        else if ((key == UI_KEY_UP || key == UI_KEY_DOWN) && rand() % 4 == 0) {          /* held: rows, then letters */
            ui_shell_key(&a, key, 1u, ms);
            for (int k = 0; k < 12; k++) ui_shell_key(&a, key, 3u, ms += 200);
        } else ui_shell_key(&a, key, 1u, ms);
        if (key == UI_KEY_FN) ui_shell_key(&a, key, rand() % 3 ? 4u : 2u, ms);
        ui_shell_event(&a, UI_EV_STATE, 0, ms);  /* (as the owner does once the player answered) */
        (void)ui_shell_time(&a, ms);
        memcpy(old, px, sizeof px);
        int k = ui_shell_draw_scene(&a, &s);
        if (k) outside(a.drawn, a.ndrawn);
        b = a;                                   /* the same state, drawn whole */
        b.c = b.u.c = &cb;
        b.dirty = UI_DIRTY_ALL;
        memset(whole, 0x55, sizeof whole);
        ui_scene_init(&f, &cost);
        (void)ui_shell_draw_scene(&b, &f);
        if (memcmp(px, whole, sizeof px)) printf("step %d key %u scr %d sub %d drawn %d\n", i, key, a.scr, a.sub, k);
        CHECK(!memcmp(px, whole, sizeof px));
    }
    CHECK(seen == 3);                            /* (it went through both) */
}

/* Left opens A-Z at the letter the list is at; the arrows go round the ends and over the gap; OK goes, Back stays */
static void a_to_z(void)
{
    static struct ui_shell a;
    struct ui_shell_view w;
    char b[4];
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &ops, &now);
    lib_in = sorted = lib_kana = 1;
    a.scr = UI_SCR_LIB;
    a.dirty = UI_DIRTY_ALL;
    int *sel = &a.sel[UI_SCR_LIB];
#define KEY(k) ui_shell_key(&a, k, 1u, 1000)
#define AT(s) CHECK(a.az && !strcmp(ui_az_text(a.az - 1, b), s))
    CHECK(ui_shell_view(&a, &w) && w.can_az && !w.az);
    KEY(UI_KEY_LEFT); AT("#");                   /* from "All songs" */
    KEY(UI_KEY_B); CHECK(!a.az && !*sel && a.scr == UI_SCR_LIB);
    *sel = 1 + 10;
    KEY(UI_KEY_LEFT); AT("F");
    CHECK(ui_shell_view(&a, &w) && w.n == 1 && !strcmp(w.az_count, "2 songs") && !strcmp(w.it[0].label, "Name 10") && w.az_kana);
    KEY(UI_KEY_DOWN); AT("P"); KEY(UI_KEY_DOWN); AT("Z");
    CHECK(ui_shell_view(&a, &w) && !w.n);
    KEY(UI_KEY_A); CHECK(a.az && *sel == 11);    /* no name there: nothing happens */
    KEY(UI_KEY_RIGHT); AT("#"); KEY(UI_KEY_RIGHT); AT("\xe2\x80\xa6"); KEY(UI_KEY_RIGHT); AT("U");
    KEY(UI_KEY_LEFT); KEY(UI_KEY_DOWN); AT("\xe3\x82\x8f"); KEY(UI_KEY_DOWN); AT("J");
    KEY(UI_KEY_UP); KEY(UI_KEY_RIGHT); AT("\xe3\x81\x82");
    KEY(UI_KEY_A); CHECK(!a.az && letter_of(*sel - 1) == 27 && letter_of(*sel - 2) < 27);
    lib_kana = 0;                                /* no kana: three rows */
    *sel = 1 + 2;
    KEY(UI_KEY_LEFT); AT("B"); KEY(UI_KEY_UP); AT("V"); KEY(UI_KEY_DOWN); KEY(UI_KEY_DOWN); AT("L");
    KEY(UI_KEY_A); CHECK(!a.az && *sel == 1 + 22);
    KEY(UI_KEY_LEFT); ui_shell_event(&a, UI_EV_NOW, 0, 1000); ui_shell_event(&a, UI_EV_NOW, 0, 1000); CHECK(!a.az && a.scr == UI_SCR_LIB);
    sorted = 0;                                  /* a list in another order: Left does nothing */
    KEY(UI_KEY_LEFT); CHECK(!a.az && *sel == 1 + 22 && a.scr == UI_SCR_LIB && lib_in);
    a.dirty = UI_DIRTY_ALL;
    CHECK(ui_shell_view(&a, &w) && !w.can_az);
    sorted = 1;
    for (int n = 0; n < NAMES; n++) {            /* the letters round a held key's: seven with names, in order, its own among them */
        *sel = 1 + n;
        a.letter = 'A';
        a.dirty = UI_DIRTY_ALL;
        CHECK(ui_shell_view(&a, &w) && w.near_n == UI_NEAR && w.near[w.near_at] == letter_of(n));
        for (int i = 1; i < w.near_n; i++) CHECK(w.near[i] > w.near[i - 1]);
    }
}

/* ---- covers ---- */
static void cover(void)
{
    static uint16_t in[2][112];
    struct lk_count n;
    struct lk_cover cv;
    ui_canvas_rows(&c, px, W, H, W);
    ui_init(&u, &c, &ui_themes[0], -1, 0, 0);
    memset(px, 0, sizeof px);
    memset(&n, 0, sizeof n);
    for (int i = 0; i < 112; i++) { in[0][i] = i < 56 ? 0x0000 : 0xFFFF; in[1][i] = (uint16_t)((8 + i % 3) << 11 | 18 << 5 | 9); }
    lk_cover_count(&n, 0, in[0], 112);
    lk_cover_start(&u, &cv, 16, 32, 112, 112, 112, &n);
    CHECK(lk_cover_row(&cv, 0, in[0], 112) == 0);
    CHECK(px[32 * W + 16] == u.t->p4[0] && px[32 * W + 127] == u.t->p4[3]);     /* black and white: the end shades */
    CHECK(px[32 * W + 15] == 0 && px[32 * W + 128] == 0 && px[31 * W + 16] == 0);
    memset(&n, 0, sizeof n);                     /* a plain picture: no division by nothing, only shades of the theme */
    lk_cover_count(&n, 0, in[1], 112);
    lk_cover_start(&u, &cv, 16, 32, 112, 112, 112, &n);
    (void)lk_cover_row(&cv, 1, in[1], 112);
    for (int i = 0; i < 112; i++) {
        uint16_t v = px[33 * W + 16 + i];
        CHECK(v == u.t->p4[0] || v == u.t->p4[1] || v == u.t->p4[2] || v == u.t->p4[3]);
    }
    memset(&n, 0, sizeof n);
    lk_cover_start(&u, &cv, 16, 32, 112, 300, 40, &n);      /* wider than its box, and nothing counted */
    (void)lk_cover_row(&cv, 39, in[0], 112);
    (void)lk_cover_row(&cv, 40, in[0], 112);
}

int main(void)
{
    static const char *const t[7] = { "Harbour", "Low Water", "Paper Boats", "Lanterns", "North", "Tin Roof", "Ferry" };
    for (int i = 0; i < 40; i++) {
        snprintf(label[i], sizeof label[i], "%d %s", i + 1, t[i % 7]);
        item[i] = (struct ui_item){ i == 2 ? UI_ICON_PLAY : i % 9 == 8 ? UI_ICON_FOLDER : UI_ICON_NOTE, i % 11 != 10, label[i], i % 5 ? "3:10" : 0, { 0, 0 } };
    }
    srand(7);
    for (int th = 0; th < UI_THEMES; th++) { screens(th); depth = lib_in = 0; sorted = 1; shell(th); }
    a_to_z();
    cover();
    printf(fails ? "%d FAILED\n" : "OK\n", fails);
    return fails != 0;
}
