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

static struct ui_now now = { .title = "Paper Boats", .artist = "The Lanterns", .next = "Low Water", .album = "Paper Boats", .track = 3,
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
    if (t->over == 1) lk_sc_volume(x, &u, t->vol, now.out);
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
        case 7: now.playing = rand() % 3 - 1; now.title = titles[rand() % 4]; now.track = (unsigned)rand() % 13u;
                now.out = rand() % 2 ? 0 : rand() % 2 ? "Bay Speaker" : "A Speaker With A Long Name Inside";
                now.note[0] = rand() % 3 ? 0 : "Connection lost"; now.note[1] = "Bay Speaker is off or too far away."; now.note[2] = "Play goes on by cable."; break;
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
static int lib_left;                             /* a list was open when the home was asked for */
static int lib_in, lib_kana, sorted, lib_none, lib_done;     /* lib_none: no lists, 1 to 3 */
#define NAMES 60
static int more_on, more;                        /* its rows have a panel with more about them; 1 + the row it is open for */
static const char *more_name(int i) { static char n[8][24]; snprintf(n[i % 8], sizeof n[0], "Name %d", i - 1); return n[i % 8]; }
static int letter_of(int name) { return name < 2 ? 0 : name < 50 ? 1 + name / 2 : name < 58 && lib_kana ? 27 + name % 8 / 4 * 5 : 37; }
static const uint32_t *lletters(void *x, int *names, int *off, const char **unit)
{
    (void)x;
    if (lib_in != 1 || !sorted || more_on) return 0;
    for (int k = 0, n = 0; k < UI_LETTERS; before[k++] = (uint32_t)n) while (n < NAMES && letter_of(n) < k) n++;
    *names = NAMES;
    *off = 1;
    *unit = "song";
    return before;
}
/* the search, as the letters see it: what was typed, and fewer finds with each letter */
static char typed[32];
static int find_no;                              /* this image has none */
static int finds_n(void) { int k = (int)strlen(typed); return !k ? 0 : typed[0] == 'Q' ? 0 : 40 >> k; }
static int lfind(void *x, unsigned op, int row, const char **text)
{
    size_t k = strlen(typed);
    (void)x; (void)row;
    *text = typed;
    if (op == UI_FIND_SHOWS) return lib_in == 2 ? 2 : 0;
    if (op == UI_FIND_CAN) return !find_no && !lib_in && !lib_none;
    if (op == UI_FIND_OPEN) { lib_in = 2; lib_left = 0; typed[0] = 0; return 1; }
    if (op == UI_FIND_ERASE) {
        if (!k) return 0;
        while (k && (typed[--k] & 0xC0) == 0x80) { }
        typed[k] = 0;
    } else if (op < 0x80u && k < 31u) { typed[k] = (char)op; typed[k + 1] = 0; }
    else if (op >= 0x800u && k < 29u) { typed[k] = (char)(0xE0u | op >> 12); typed[k + 1] = (char)(0x80u | (op >> 6 & 63u)); typed[k + 2] = (char)(0x80u | (op & 63u)); typed[k + 3] = 0; }
    return 1;
}
/* a font with the kana, each drawn as an H */
static int kana_font;
static int kana_glyph(void *x, const struct ui_font *f, uint32_t cp, const struct ui_font **as, const struct ui_glyph **g)
{
    (void)x;
    if (!kana_font || cp < 0x3040u || cp > 0x30FFu || ui_is_stored(f, &f->glyph['H' - 0x20])) return 0;
    *as = f;
    *g = &f->glyph['H' - 0x20];
    return 1;
}
static const struct ui_font_ext kana_ext = { kana_glyph, 0, 0 };
static const char *ltitle(void *x) { (void)x; return more ? more_name(more - 1) : lib_in == 2 ? "Search: words" : lib_in ? "Songs" : "Home"; }
static int lcount(void *x) { (void)x; return more ? 6 : lib_in == 2 ? finds_n() : lib_in ? NAMES + 1 : lib_none ? 2 : 4; }
static void litem(void *x, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)x;
    it->enabled = (uint8_t)(UI_ITEM_ON | UI_ITEM_YIELD);
    snprintf(l, ls, "%s %d", lib_in ? "Name" : "List", i - lib_in);
    if (vs) snprintf(v, vs, "%s", i % 3 ? "The Lanterns" : "");
}
static int lopen(void *x, int i)
{
    (void)x;
    if (lib_in) { more = 0; return 2; }
    if (i >= lcount(0) - 2) return i == lcount(0) - 2 ? 4 : 5;
    lib_in = 1;
    lib_left = 0;
    return 1;
}
static int lup(void *x) { int r = more; (void)x; if (!lib_in) return 0; if (more) { more = 0; return r; } lib_in = 0; return 1; }
static const char *lempty(void *x) { (void)x; return "No music here"; }
static int lmsg(void *x, const char *t[3])
{
    static const char *const say[3][2] = { { "Looking for your music", "You can play from Folders." },
                                           { "Waiting for the music to pause", "742 of 4,010 songs" }, { "", "" } };
    (void)x;
    if (lib_in || !lib_none) return 0;
    t[0] = say[lib_none - 1][0]; t[1] = say[lib_none - 1][1]; t[2] = 0;
    return 1;
}
static int lhome(void *x, int go)
{
    (void)x;
    if (go == 2) { int r = lib_left && !lib_in; if (r) lib_in = lib_left; lib_left = 0; return r; }
    if (!lib_in) return 0;
    if (go) { lib_left = lib_in; lib_in = 0; more = 0; }
    return 1;
}
static int ldone(void *x) { (void)x; return !lib_in && lib_none == 2 ? lib_done : -1; }
static int lagain(void *x, int go, char *v, unsigned vs) { (void)x; if (vs) snprintf(v, vs, "%d of 4,010", lib_done); (void)go; return lib_done & 1; }
static int lwaits(void *x) { (void)x; return !lib_in && lib_none == 2; }
static int lhelp(void *x, int i, const char *t[2])
{
    (void)x;
    if (!more_on || lib_in != 1) return 0;
    t[0] = i % 3 ? "What the chosen row is for" : "In two lines,";
    t[1] = i % 3 ? "" : "one below the other.";
    return 1;
}
static int lside(void *x, int i, int go, const char **name)
{
    (void)x;
    if (!more_on || lib_in != 1 || i < 0 || i > NAMES || (!go && !more) || (go && i % 5 == 4)) return 0;
    if (go > 1) more = i + 1;
    if (!go) *name = more_name(i);
    return 1 + (i == more - 1);
}
static const struct ui_lib_ops lib = { 0, ltitle, lcount, litem, lopen, lup, lletters, lempty, lmsg, 0, lhome, ldone, lwaits, lagain, lhelp, lfind, lside };
static const struct ui_shell_ops ops = { .lib = &lib, .folder_count = fcount, .folder_item = fitem, .folder_open = fopen_, .folder_up = fup, .play_pause = pp };

/* what the look promises of every screen: its four shades and no other colour; under the glass's round corners only areas
   that run on, no letter or sign; at most one row chosen */
static void promises(const struct ui_theme *t)
{
    const uint16_t ok[4] = { lk_ground(t), lk_light(t), lk_mid(t), lk_ink(t) };
    int other = 0, hidden = 0, bars = 0;
    for (int y = 0; y < H; y++) {
        int d = y < H - 1 - y ? y : H - 1 - y, in = 0;
        while (d < 60 && (60 - in) * (60 - in) + (60 - d) * (60 - d) > 3600) in++;
        for (int x = 0; x < W; x++) {
            uint16_t v = px[y * W + x];
            other += v != ok[0] && v != ok[1] && v != ok[2] && v != ok[3];
            if (x < in && !(y >= 184 && y <= 190))       /* (the progress goes from edge to edge) */
                hidden += v != px[y * W] || px[y * W + W - 1 - x] != px[y * W + W - 1];
        }
    }
    for (int y = LK_BAND; y < H - LK_BAND; y += LK_ROW) bars += px[(y + 2) * W + W - 1] == ok[3] && px[(y + 22) * W + W - 1] == ok[3];
    if (other || hidden || bars > 1) fprintf(stderr, "  %d pixels of another colour, %d under the corners, %d rows chosen\n", other, hidden, bars);
    CHECK(!other && !hidden && bars <= 1);
}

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
    for (int i = 0; i < 2000 && fails < 10; i++) {
        unsigned key = 1u + (unsigned)rand() % UI_KEYS;
        ms += 200;
        if (rand() % 80 == 0) {                  /* straight to a setting with a sheet or a screen of its own */
            static const uint8_t to[3] = { UI_SET_BACKLIGHT, UI_SET_VLIMIT, UI_SET_EQ };
            int want = to[rand() % 3], row = 0;
            while (a.scr == UI_SCR_TRACK) ui_shell_event(&a, UI_EV_BACK, 0, ms);
            a.scr = UI_SCR_SETTINGS; a.sub = 0; a.adj = 0; a.az = 0; a.grp = want == UI_SET_BACKLIGHT ? 2 : 1;
            while (row < 7 && ui_shell_setting_at(&a, row) != want) row++;
            a.sel[UI_SCR_SETTINGS] = row; a.first[UI_SCR_SETTINGS] = 0;
            key = UI_KEY_A;
        }
        if (a.az && key >= UI_KEY_A && rand() % 3) key = 1u + (unsigned)rand() % 4u;     /* (stay in A-Z for a while) */
        if (a.find && rand() % 8 == 0) { a.find = 1 + 28; key = UI_KEY_A; }     /* (the key to the kana) */
        else if (a.find && key >= UI_KEY_A && rand() % 4) key = rand() % 3 ? UI_KEY_A : 1u + (unsigned)rand() % 4u;
        seen |= (a.find ? a.find > UI_FIND_KANA ? 16 | 32 : 16 : 0) | (a.az ? 1 : 0) | (a.letter ? 2 : 0) | (a.adj ? 4 : 0) | (a.sub == UI_SUB_EQB ? 8 : 0) | (more ? 64 : 0);
        if (rand() % 25 == 0) {                  /* the lists come and go, a reading goes on, the song too */
            if (!lib_in) lib_none = rand() % 2 ? 1 + rand() % 3 : 0;
            lib_done = rand() % 1001;
            (void)ui_shell_waits(&a, (uint32_t)rand());
            now.playing = rand() % 5 - 1 > 0 ? 1 : rand() % 2 - 1;
            ui_shell_lib_row(&a, 0);
        }
        if (rand() % 60 == 0) { kana_font ^= 1; ui_font_changed(); a.dirty = UI_DIRTY_ALL; }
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
        if (k) promises(a.u.t);              /* (the walk changes the colours too) */
        b = a;                                   /* the same state, drawn whole */
        b.c = b.u.c = &cb;
        b.dirty = UI_DIRTY_ALL;
        memset(whole, 0x55, sizeof whole);
        ui_scene_init(&f, &cost);
        (void)ui_shell_draw_scene(&b, &f);
        if (memcmp(px, whole, sizeof px)) printf("step %d key %u scr %d sub %d drawn %d\n", i, key, a.scr, a.sub, k);
        CHECK(!memcmp(px, whole, sizeof px));
    }
    int all = more_on ? 124 : 63;                /* (no letters where the rows have a panel) */
    if ((seen & all) != all) printf("seen %d\n", seen);
    CHECK((seen & all) == all);                           /* (it went through them all) */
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
    KEY(UI_KEY_LEFT); ui_shell_event(&a, UI_EV_NOW, 0, 1000); ui_shell_event(&a, UI_EV_NOW, 0, 1000); CHECK(!a.az && a.scr == UI_SCR_LIB && lib_in && *sel == 1 + 22);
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
static struct lk_pack pk;
static struct lk_packer pr;
static uint16_t pr_line[LK_PACK_LINE];
static uint16_t pic[LK_COVER][LK_COVER];
static void pack(int w, int h)
{
    lk_pack_start(&pr, &pk, pr_line, w, h);
    for (int y = 0; y < h; y++) CHECK(lk_pack_row(&pr, (uint32_t)y, pic[y < LK_COVER ? y : 0], (uint32_t)(w < LK_COVER ? w : LK_COVER)) == 0);
    lk_pack_end(&pr);
}
static int apart(uint16_t a, uint16_t b, int sh, int m) { return abs((a >> sh & m) - (b >> sh & m)); }
static void cover(void)
{
    uint16_t *at = &px[32 * W + 16];
    ui_canvas_rows(&c, px, W, H, W);
    ui_init(&u, &c, &ui_themes[0], -1, 0, 0);
    memset(px, 0, sizeof px);
    for (int y = 0; y < LK_COVER; y++) for (int x = 0; x < LK_COVER; x++) pic[y][x] = x < 56 ? 0x0000 : 0xFFFF;
    pack(LK_COVER, LK_COVER);
    lk_cover(&u, 16, 32, &pk, 0);
    CHECK(at[0] == u.t->p4[0] && at[111] == u.t->p4[3] && at[111 * W + 111] == u.t->p4[3]);     /* black and white: the end shades */
    CHECK(!at[-1] && !at[112] && !at[-W] && !at[112 * W]);      /* only in its box */
    lk_cover(&u, 16, 32, &pk, 1);                /* two colours of its own: as they are */
    for (int y = 0; y < LK_COVER; y++) CHECK(!memcmp(&at[y * W], pic[y], sizeof pic[y]));
    for (int y = 0; y < LK_COVER; y++) for (int x = 0; x < LK_COVER; x++) pic[y][x] = (uint16_t)(x / 4 << 11 | y / 2 << 5 | (31 - x / 4));
    pack(LK_COVER, LK_COVER);                    /* a picture that changes slowly: next to nothing lost */
    lk_cover(&u, 16, 32, &pk, 1);
    for (int y = 0; y < LK_COVER; y++) for (int x = 0; x < LK_COVER; x++) {
        uint16_t v = at[y * W + x], o = pic[y][x];
        CHECK(apart(v, o, 11, 31) <= 1 && apart(v, o, 5, 63) <= 1 && apart(v, o, 0, 31) <= 1);
    }
    memcpy(old, px, sizeof px);                  /* a part of it: the same pixels, and nothing outside */
    memset(px, 0, sizeof px);
    c.cx0 = 21; c.cx1 = 50; c.cy0 = 39; c.cy1 = 77;
    lk_cover(&u, 16, 32, &pk, 1);
    c.cx0 = c.cy0 = 0; c.cx1 = W - 1; c.cy1 = H - 1;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++)
        CHECK(px[y * W + x] == (x >= 21 && x <= 50 && y >= 39 && y <= 77 ? old[y * W + x] : 0));
    for (int y = 0; y < LK_COVER; y++) for (int x = 0; x < LK_COVER; x++) pic[y][x] = (uint16_t)((8 + x % 3) << 11 | 18 << 5 | 9);
    pack(LK_COVER, LK_COVER);                    /* a plain picture: only shades of the theme */
    lk_cover(&u, 16, 32, &pk, 0);
    for (int i = 0; i < 112; i++) CHECK(at[i] == u.t->p4[0] || at[i] == u.t->p4[1] || at[i] == u.t->p4[2] || at[i] == u.t->p4[3]);
    for (int w = 1; w <= LK_COVER; w += 37) for (int h = 1; h <= LK_COVER; h += 37) {    /* small ones: in the middle of the box */
        memset(px, 0, sizeof px);
        for (int y = 0; y < LK_COVER; y++) for (int x = 0; x < LK_COVER; x++) pic[y][x] = 0xF800;
        pack(w, h);
        lk_cover(&u, 16, 32, &pk, 1);
        int red = 0, box = 0;
        for (int i = 0; i < W * H; i++) { red += px[i] == 0xF800; box += px[i] != 0; }
        CHECK(red == w * h && box == LK_COVER * LK_COVER);
    }
    pack(300, 200);                              /* larger than the box: what fits */
    CHECK(pk.w == LK_COVER && pk.h == LK_COVER);
}

/* an image without a library: the menu is the home, the wheel goes through it and Function answers as everywhere */
static struct ui_item one;
static void one_item(void *x, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)x; (void)i; (void)v; (void)vs;
    it->icon = one.icon; it->enabled = one.enabled;
    snprintf(l, ls, "One");
}
/* A's name in the foot, by the pixels: a screen drawn with it is the one drawn with the expected row */
static void foot_says(struct ui_shell *a, int icon, int enabled, const char *say)
{
    static uint16_t foot[2][24 * W];
    const struct ui_shell_ops *o0 = a->ops;
    struct ui_shell_ops o = *o0;
    o.folder_item = one_item;
    a->ops = &o;
    for (int k = 0; k < 2; k++) {
        one = k ? (struct ui_item){ say[0] == 'P' ? UI_ICON_NOTE : UI_ICON_FOLDER, 1, 0, 0, { 0, 0 } }
                : (struct ui_item){ (uint8_t)icon, (uint8_t)enabled, 0, 0, { 0, 0 } };
        a->dirty = UI_DIRTY_ALL;
        ui_scene_init(&s, &cost);
        ui_shell_draw_scene(a, &s);
        memcpy(foot[k], &px[216 * W], sizeof foot[k]);
    }
    CHECK(!memcmp(foot[0], foot[1], sizeof foot[0]));
    a->ops = o0;
}
static void no_library(void)
{
    static struct ui_shell a;
    struct ui_shell_ops o = ops;
    o.lib = 0;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &o, &now);
    a.scr = UI_SCR_MENU;
    now.playing = 1; now.problem = 0;
    CHECK(ui_shell_scrolls(&a));
    ui_shell_event(&a, UI_EV_WHEEL, 1, 1000); CHECK(a.sel[UI_SCR_MENU] == 3);      /* over the top: the last row */
    ui_shell_event(&a, UI_EV_WHEEL, -2, 2000); CHECK(a.sel[UI_SCR_MENU] == 1);
    ui_shell_event(&a, UI_EV_OK, 0, 3000); CHECK(a.scr == UI_SCR_FOLDERS);
    foot_says(&a, UI_ICON_PLAY, 1, "PLAY");      /* the song that plays; the folder it is in opens */
    foot_says(&a, UI_ICON_PLAY, 1 | UI_ITEM_OPENS, "OPEN");
    ui_shell_event(&a, UI_EV_NOW, 0, 4000); CHECK(a.scr == UI_SCR_MENU);
    ui_shell_event(&a, UI_EV_NOW, 0, 5000); CHECK(a.scr == UI_SCR_FOLDERS);           /* and back */
    depth = 0;
    ui_shell_event(&a, UI_EV_BACK, 0, 5100); CHECK(a.scr == UI_SCR_MENU);
    ui_shell_event(&a, UI_EV_NOW, 0, 5200); CHECK(a.scr == UI_SCR_NOW && !ui_shell_scrolls(&a));     /* home by Back: the song */
    ui_shell_event(&a, UI_EV_NOW, 0, 6000); CHECK(a.scr == UI_SCR_MENU);
    now.playing = -1;                                                               /* no song: nowhere else to go */
    ui_shell_event(&a, UI_EV_NOW, 0, 7000); CHECK(a.scr == UI_SCR_MENU);
}

/* more about a row, beside the list: the list's names stay where they are, and the list itself is the same picture after it */
static void beside(void)
{
    static struct ui_shell a, q;                 /* (asked what it shows, a shell takes it as drawn: a copy is asked) */
    static uint16_t was[W * H];
    struct ui_shell_view w;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &ops, &now);
    ui_scene_init(&s, &cost);
    lib_in = more_on = 1;
    more = 0;
    a.scr = UI_SCR_LIB;
    a.dirty = UI_DIRTY_ALL;
    for (int i = 0; i < 12; i++) ui_shell_key(&a, UI_KEY_DOWN, 1u, 1000);
    for (int i = 0; i < 2; i++) ui_shell_key(&a, UI_KEY_UP, 1u, 1000);
    int sel = a.sel[UI_SCR_LIB], first = a.first[UI_SCR_LIB];
    q = a;
    CHECK(sel == 10 && first > 0 && first < sel && ui_shell_view(&q, &w) && w.can_side && !w.side_n);
    (void)ui_shell_draw_scene(&a, &s);
    memcpy(was, px, sizeof px);
    ui_shell_key(&a, UI_KEY_LEFT, 1u, 1000);
    q = a;
    CHECK(more == 11 && !a.sel[UI_SCR_LIB] && ui_shell_view(&q, &w) && w.side_n == 6 && w.side_at == sel - first && !w.can_side && w.n == 6);
    (void)ui_shell_draw_scene(&a, &s);
    promises(a.u.t);
    int line = 0, at = LK_BAND + (sel - first) * LK_ROW, off = 0;
    for (int y = LK_BAND; y < LK_BAND + 6 * LK_ROW; y++) line += px[y * W + 134] == lk_ink(a.u.t);
    CHECK(line == 6 * LK_ROW);                   /* the line between them */
    for (int y = LK_BAND; y < LK_BAND + 6 * LK_ROW; y++)
        for (int x = 0; x < 134; x++) {          /* the names: where they were, the one it is about in the ink, the others not */
            uint16_t v = px[y * W + x];
            int chosen = y >= at && y < at + LK_ROW;
            off += v != lk_ground(a.u.t) && v != (chosen ? lk_ink(a.u.t) : lk_mid(a.u.t));
            if (x < 100) off += (v != lk_ground(a.u.t)) != (was[y * W + x] != was[y * W]);
        }
    CHECK(!off);
    ui_shell_key(&a, UI_KEY_DOWN, 1u, 1000);
    ui_shell_key(&a, UI_KEY_B, 1u, 1000);
    CHECK(!more && a.sel[UI_SCR_LIB] == sel && a.first[UI_SCR_LIB] == first);
    (void)ui_shell_draw_scene(&a, &s);
    CHECK(!memcmp(px, was, sizeof px));
    lib_in = more_on = 0;
}

/* Function: home, and from there back to the place it was pressed at; the playing song's line under the home's rows */
static void function_key(void)
{
    static struct ui_shell a;
    struct ui_shell_view w;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &ops, &now);
    now.playing = 1; now.problem = 0;
    lib_in = lib_none = depth = 0; sorted = 1;
    a.scr = UI_SCR_LIB;
#define EV(e) ui_shell_event(&a, e, 0, 1000)
#define VIEW() (a.dirty = UI_DIRTY_ALL, (void)ui_shell_view(&a, &w))
    EV(UI_EV_OK); CHECK(lib_in);                 /* a list, its 21st row; home; back at that row */
    for (int i = 0; i < 20; i++) EV(UI_EV_DOWN);
    int first = a.first[UI_SCR_LIB];
    EV(UI_EV_NOW); VIEW(); CHECK(w.home && !strcmp(w.fn, "BACK"));
    EV(UI_EV_NOW); VIEW(); CHECK(lib_in && a.sel[UI_SCR_LIB] == 20 && a.first[UI_SCR_LIB] == first);
    EV(UI_EV_OK); CHECK(a.scr == UI_SCR_NOW);    /* the song, home, the song, and Back is still the list */
    EV(UI_EV_NOW); VIEW(); CHECK(w.home && !strcmp(w.fn, "SONG"));
    EV(UI_EV_NOW); CHECK(a.scr == UI_SCR_NOW);
    EV(UI_EV_BACK); CHECK(a.scr == UI_SCR_LIB && lib_in && a.sel[UI_SCR_LIB] == 20);
    EV(UI_EV_BACK); VIEW(); CHECK(w.home && !strcmp(w.fn, "SONG"));      /* home by Back: nothing to return to but the song */
    a.sel[UI_SCR_LIB] = 0;                       /* one up from the first row: the song's line, and OK opens it */
    EV(UI_EV_UP); VIEW(); CHECK(w.on_song && w.total == 4 && w.n == 4 && w.first == 0);
    EV(UI_EV_DOWN); VIEW(); CHECK(!w.on_song && a.sel[UI_SCR_LIB] == 0);
    EV(UI_EV_UP); EV(UI_EV_OK); CHECK(a.scr == UI_SCR_NOW);
    EV(UI_EV_BACK); now.playing = -1; EV(UI_EV_STATE); VIEW(); CHECK(!w.on_song && a.sel[UI_SCR_LIB] == 3 && !w.fn);    /* it ended */
    EV(UI_EV_NOW); CHECK(!lib_in && a.scr == UI_SCR_LIB);
    now.playing = 1;
    for (int i = 0; i < 4; i++) if (a.sel[UI_SCR_LIB] != 3) EV(UI_EV_DOWN);
    EV(UI_EV_OK); CHECK(a.scr == UI_SCR_SETTINGS);                       /* a group in Settings */
    EV(UI_EV_DOWN); EV(UI_EV_OK); EV(UI_EV_DOWN); CHECK(a.grp && a.sel[UI_SCR_SETTINGS] == 1);
    int grp = a.grp;
    EV(UI_EV_NOW); EV(UI_EV_NOW); CHECK(a.scr == UI_SCR_SETTINGS && a.grp == grp && a.sel[UI_SCR_SETTINGS] == 1);
    EV(UI_EV_NOW); a.sel[UI_SCR_LIB] = 0; EV(UI_EV_OK); CHECK(lib_in);  /* on from the home another way: that is the place now */
    EV(UI_EV_BACK); VIEW(); CHECK(!strcmp(w.fn, "SONG"));
}

/* brightness and the highest volume on their sheet; the equaliser's bands and presets */
static struct ui_prefs told;
static void apply(void *x, const struct ui_prefs *p) { (void)x; told = *p; }
static int lit; static uint32_t lit_ms;
static void light(int percent, uint32_t ms, int keep) { lit = percent; lit_ms = ms; if (keep >= 0) told.backlight = (uint8_t)keep; }
/* a brightness below 10 % is only tried; the question after it gives the old one back unless "Keep" is chosen */
static void dim(void)
{
    static struct ui_shell a;
    struct ui_shell_view w;
    struct ui_shell_ops o = ops;
    uint32_t t = 0xFFFFF000u;                    /* (the clock wraps in the middle) */
    o.apply = apply;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &o, &now);
    a.light = light;
#define DEV(e, n) ui_shell_event(&a, e, n, t)
#define OPEN(from) do { a.scr = UI_SCR_SETTINGS; a.sub = a.adj = 0; int hit = 0; for (int g = 1; g <= 5 && !hit; g++) { a.grp = (uint8_t)g; \
        for (int r = 0; r < 7 && !hit; r++) if (ui_shell_setting_at(&a, r) == UI_SET_BACKLIGHT) { a.sel[UI_SCR_SETTINGS] = r; hit = 1; } } \
        CHECK(hit); a.p.backlight = from; told = a.p; lit = -1; DEV(UI_EV_OK, 0); } while (0)
#define DOWN5(from) do { OPEN(from); DEV(UI_EV_WHEEL, -((from) - 10) / 5 - 5); CHECK(a.p.backlight == 5 && lit == 5 && told.backlight == from && a.dim); } while (0)
    /* tried, asked after 2 s, no answer: the old one after 15 s, second by second */
    DOWN5(40);
    CHECK(ui_shell_time(&a, t) == UI_DIM_LOOK_MS && !a.asked);
    CHECK(ui_shell_time(&a, t += 1999) == 1 && !a.asked);
    CHECK(ui_shell_time(&a, ++t) == 1000 && a.asked && a.dim_s == 15 && lit == 5 && lit_ms > UI_DIM_ASK_MS);
    VIEW(); CHECK(w.dim == 1 && w.adj && w.adj_level == 5 && !strcmp(w.adj_text, "5 %"));
    CHECK(ui_shell_time(&a, t += 1000) == 1000 && a.dim_s == 14 && a.dirty);
    CHECK(ui_shell_time(&a, t += 13999) == 1 && a.dim_s == 1 && a.asked);
    CHECK(ui_shell_time(&a, ++t) == UI_WAKE_NEVER && !a.asked && !a.dim && !a.adj && a.p.backlight == 40 && told.backlight == 40 && !lit_ms);
    /* OK asks at once; OK again, too early, does nothing; then it takes what is chosen: the old one */
    DOWN5(40); DEV(UI_EV_OK, 0); CHECK(a.asked && a.dim == 1);
    t += 399; DEV(UI_EV_OK, 0); CHECK(a.asked);
    t += 1; DEV(UI_EV_OK, 0); CHECK(!a.asked && a.p.backlight == 40 && told.backlight == 40);
    /* Left, then OK: kept. Right goes back to the old one */
    DOWN5(40); DEV(UI_EV_OK, 0); t += 500; DEV(UI_EV_LEFT, 0); VIEW(); CHECK(w.dim == 2);
    DEV(UI_EV_RIGHT, 0); VIEW(); CHECK(w.dim == 1 && a.p.backlight == 5);
    DEV(UI_EV_LEFT, 0); DEV(UI_EV_OK, 0); CHECK(!a.adj && !a.asked && a.p.backlight == 5 && told.backlight == 5 && !lit_ms);
    CHECK(ui_shell_time(&a, t) == UI_WAKE_NEVER);
    /* from a dim one that was kept: brighter isn't asked about, darker is, and goes back to it */
    OPEN(5); DEV(UI_EV_UP, 0); CHECK(told.backlight == 6 && !a.dim && lit == -1);
    DEV(UI_EV_DOWN, 0); DEV(UI_EV_DOWN, 0); CHECK(a.p.backlight == 4 && a.dim && told.backlight == 5 && lit == 4);
    DEV(UI_EV_BACK, 0); CHECK(a.p.backlight == 5 && told.backlight == 5 && !a.adj);
    /* the lowest is 1, never dark, asked in its own light; Play plays and leaves it; the wheel goes on setting it; bright enough: kept */
    OPEN(40); DEV(UI_EV_WHEEL, -40); CHECK(a.p.backlight == 1 && lit == 1);
    (void)ui_shell_time(&a, t += 2000); VIEW(); CHECK(a.asked && lit == 1 && w.dim == 1 && w.adj_level == 1 && !strcmp(w.adj_text, "1 %"));
    DEV(UI_EV_PLAY, 0); CHECK(a.asked && a.dim);
    DEV(UI_EV_WHEEL, 1); CHECK(!a.asked && a.dim && a.p.backlight == 2 && lit == 2 && told.backlight == 40);
    DEV(UI_EV_WHEEL, 8); CHECK(!a.dim && a.p.backlight == 10 && told.backlight == 10 && !lit_ms && a.adj);
    CHECK(ui_shell_time(&a, t) == UI_WAKE_NEVER);
    /* Function, the song's options, and the screen going off: the old one */
    DOWN5(40); DEV(UI_EV_OK, 0); DEV(UI_EV_NOW, 0); CHECK(a.scr != UI_SCR_SETTINGS && !a.dim && !a.asked && told.backlight == 40 && a.p.backlight == 40);
    DOWN5(40); ui_shell_key(&a, UI_KEY_FN, 1, t); ui_shell_key(&a, UI_KEY_FN, 2, t); CHECK(!a.dim && told.backlight == 40);
    DOWN5(40); DEV(UI_EV_OK, 0); ui_shell_dim_end(&a); CHECK(!a.dim && !a.asked && !a.adj && told.backlight == 40);
#undef DEV
#undef OPEN
#undef DOWN5
}
static void levels(void)
{
    CHECK(!lk_volume_on(0) && lk_volume_on(1) == 1 && lk_volume_on(3) == 1 && lk_volume_on(100) == LK_VOL_CELLS && lk_volume_on(200) == LK_VOL_CELLS);
    static struct ui_shell a;
    struct ui_shell_view w;
    struct ui_shell_ops o = ops;
    o.apply = apply;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &o, &now);
#define ROW(name) do { a.scr = UI_SCR_SETTINGS; a.sub = 0; a.adj = 0; int hit = 0; for (int g = 1; g <= 5 && !hit; g++) { a.grp = (uint8_t)g; \
        for (int r = 0; r < 7 && !hit; r++) if (ui_shell_setting_at(&a, r) == name) { a.sel[UI_SCR_SETTINGS] = r; hit = 1; } } CHECK(hit); } while (0)
    a.p.wheel = 1;
    ROW(UI_SET_BACKLIGHT);
    a.p.backlight = 20;
    EV(UI_EV_OK); VIEW(); CHECK(w.adj && !strcmp(w.adj_text, "20 %") && w.adj_level == 20 && a.p.backlight == 20 && ui_shell_scrolls(&a));
    ui_shell_event(&a, UI_EV_WHEEL, -1, 0); CHECK(told.backlight == 15);
    EV(UI_EV_LEFT); CHECK(told.backlight == 10);
    EV(UI_EV_DOWN); CHECK(told.backlight == 9);  /* one at a time where it is dark */
    ui_shell_event(&a, UI_EV_WHEEL, -20, 0); CHECK(told.backlight == 1);     /* and it stops there: never dark */
    EV(UI_EV_DOWN); CHECK(told.backlight == 1);
    EV(UI_EV_UP); CHECK(told.backlight == 2);
    for (int i = 0; i < 8; i++) EV(UI_EV_RIGHT);
    CHECK(told.backlight == 10);
    ui_shell_event(&a, UI_EV_RIGHT, 1, 0); CHECK(told.backlight == 15);      /* held */
    ui_shell_event(&a, UI_EV_WHEEL, 30, 0); CHECK(told.backlight == 100);
    EV(UI_EV_OK); VIEW(); CHECK(!w.adj && a.scr == UI_SCR_SETTINGS && a.p.backlight == 100);
    EV(UI_EV_LEFT); VIEW(); CHECK(w.adj && told.backlight == 95);            /* straight from the row */
    EV(UI_EV_BACK); CHECK(!a.adj && a.grp);
    EV(UI_EV_OK); EV(UI_EV_NOW); CHECK(!a.adj && a.scr == UI_SCR_LIB);
    ROW(UI_SET_VLIMIT);                          /* past the level it starts with only by a yes */
    a.p.vol_limit = 79;
    EV(UI_EV_OK); ui_shell_event(&a, UI_EV_WHEEL, 9, 0); VIEW(); CHECK(a.p.vol_limit == UI_VOL_LIMIT_ASK && a.asked && strstr(w.adj, "Risk") && !w.adj_text[0] && !strcmp(w.it[a.sel[UI_SCR_SETTINGS] - w.first].value, "81") && !strcmp(w.it[a.sel[UI_SCR_SETTINGS] - w.first].label, "Highest volume"));
    EV(UI_EV_BACK); CHECK(!a.asked && a.adj && a.p.vol_limit == UI_VOL_LIMIT_ASK);
    EV(UI_EV_RIGHT); CHECK(a.asked); EV(UI_EV_OK); CHECK(told.vol_limit == UI_VOL_LIMIT_ASK + 1 && a.adj);
    ROW(UI_SET_EQ);
    a.p.eq = 0; a.p.vol_limit = 81;
    EV(UI_EV_OK); VIEW(); CHECK(w.eq == 1 && !strcmp(w.val[0], "Off") && !strcmp(w.val[1], "0 dB") && !ui_shell_scrolls(&a));
    EV(UI_EV_OK); VIEW(); CHECK(told.eq == 1 && w.eq_g[0] == 5 && !strcmp(w.val[1], "+5 dB"));
    EV(UI_EV_LEFT); EV(UI_EV_UP); VIEW();        /* from the preset: the listener's own, beginning with what it did */
    CHECK(w.eq == 5 && told.eq == UI_EQ_BANDS && told.eq_g[0] == 5 && told.eq_g[4] == 1 && !strcmp(w.val[0], "Your own"));
    for (int i = 0; i < 20; i++) ui_shell_event(&a, UI_EV_DOWN, 1, 0);
    CHECK(told.eq_g[4] == -12);
    for (int i = 0; i < 6; i++) EV(UI_EV_OK);    /* through the presets and back to them */
    CHECK(told.eq == UI_EQ_BANDS && told.eq_g[0] == 5 && told.eq_g[4] == -12);
    EV(UI_EV_BACK); CHECK(!a.sub && ui_shell_setting_at(&a, a.sel[UI_SCR_SETTINGS]) == UI_SET_EQ);
}

/* Settings > System > Loader mode: only with a computer, asked first */
static int ld_pc, ld_n;
static int ld_do(void *x, int go) { (void)x; if (go && ld_pc) ld_n++; return ld_pc; }
static int ab_row(void *x, int i, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)x;
    if (i < 0 || i > 1) return 0;
    if (ls) l[0] = 0;
    if (vs) v[0] = 0;
    return 1;
}
static void loader_row(void)
{
    static struct ui_shell a;
    struct ui_shell_view w;
    struct ui_shell_ops o = ops;
    const char *t[2];
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &o, &now);
    a.scr = UI_SCR_SETTINGS; a.grp = 6; a.sel[UI_SCR_SETTINGS] = 1;
    CHECK(ui_shell_setting_at(&a, 0) == UI_SET_ABOUT && ui_shell_setting_at(&a, 1) < 0);      /* (an owner without it) */
    o.loader = ld_do; o.about = ab_row;
    CHECK(ui_shell_setting_at(&a, 1) == UI_SET_LOADER);
    EV(UI_EV_OK); EV(UI_EV_OK); VIEW();
    CHECK(!ld_n && !a.asked && !w.it[1].enabled && ui_shell_help(&a, t) && strstr(t[0], "computer first"));
    ld_pc = 1;
    VIEW(); CHECK(w.it[1].enabled && ui_shell_help(&a, t) && strstr(t[1], "music stops"));
    EV(UI_EV_OK); VIEW(); CHECK(!ld_n && a.asked && !strcmp(w.val[1], "Press again") && ui_shell_help(&a, t) && strstr(t[0], "hold Power"));
    EV(UI_EV_BACK); CHECK(!ld_n && !a.asked);
    a.scr = UI_SCR_SETTINGS; a.grp = 6; a.sel[UI_SCR_SETTINGS] = 1;
    EV(UI_EV_OK); ld_pc = 0; EV(UI_EV_OK); CHECK(!ld_n);      /* the cable came out in between */
    ld_pc = 1; EV(UI_EV_LEFT); EV(UI_EV_OK); EV(UI_EV_OK); CHECK(ld_n == 1);
    a.sel[UI_SCR_SETTINGS] = 0; EV(UI_EV_OK); CHECK(a.sub == UI_SUB_ABOUT && !ui_shell_help(&a, t));
}

/* the search's letters: every key types what it shows, the arrows, the wide ones, the way to the finds and home */
static void letters_of_search(void)
{
    static struct ui_shell a;
    struct ui_shell_view w;
    struct ui_shell_ops o = { .lib = &lib };
#define PRESS(k) (ui_shell_key(&a, k, 1u, 1000), ui_shell_key(&a, k, 4u, 1050))
#define LOOK() (a.dirty = UI_DIRTY_ALL, ui_shell_view(&a, &w))
    lib_in = lib_none = lib_left = kana_font = 0;
    ui_canvas_rows(&c, px, W, H, W);
    ui_shell_init(&a, &c, 0, 0, 0, &o, &now);
    now.playing = 0;
    PRESS(UI_KEY_LEFT);
    CHECK(a.find == 1 && LOOK() && w.find == 1 && !w.find_text[0] && w.n == 0 && !w.can_find);
    PRESS(UI_KEY_UP); CHECK(a.find == 31);        /* round above, to the 0 */
    PRESS(UI_KEY_DOWN); CHECK(a.find == 1);       /* (nothing found yet: no finds to go to) */
    PRESS(UI_KEY_LEFT); PRESS(UI_KEY_DOWN); PRESS(UI_KEY_DOWN); CHECK(a.find == 29);       /* J, T, and the wide one under it by its second half */
    PRESS(UI_KEY_LEFT); CHECK(a.find == 27);
    PRESS(UI_KEY_LEFT); CHECK(a.find == 26);      /* Z */
    PRESS(UI_KEY_RIGHT); PRESS(UI_KEY_RIGHT); CHECK(a.find == 29);
    PRESS(UI_KEY_A); CHECK(a.find == 29);         /* (no font with them: the key isn't there, and does nothing) */
    kana_font = 1;
    PRESS(UI_KEY_A); CHECK(a.find == 1 + UI_FIND_KANA);
    for (int base = UI_FIND_KANA; base >= 0; base -= UI_FIND_KANA) {
        char seen[90][4];
        int n = 0, wide;
        for (int i = base; i < base + (base ? 50 : 40); i++) {
            unsigned k = ui_find_key(i, &wide);
            if (k <= UI_FIND_OTHER) continue;
            a.find = (uint8_t)(1 + i);
            typed[0] = 0;
            PRESS(UI_KEY_A);
            CHECK(strlen(typed) == (base ? 3u : 1u));
            for (int j = 0; j < n; j++) CHECK(strcmp(seen[j], typed));
            strcpy(seen[n++], typed);
        }
        CHECK(n == (base ? 47 : 37));
    }
    a.find = 1 + UI_FIND_KANA;
    kana_font = 0;                               /* the card with the font goes: back to A */
    CHECK(LOOK() && w.find == 1 && !w.find_kana);
    strcpy(typed, "AB");
    CHECK(LOOK() && w.n == 3);
    a.find = 35;
    PRESS(UI_KEY_DOWN); CHECK(!a.find && LOOK() && w.n > 3 && !strcmp(w.title, "Search: words") && !w.can_find);
    PRESS(UI_KEY_B); CHECK(a.find == 35 && lib_in == 2);
    PRESS(UI_KEY_FN); CHECK(!a.find && !lib_in && LOOK() && w.can_find);
    PRESS(UI_KEY_FN); CHECK(a.find == 35 && lib_in == 2 && !strcmp(typed, "AB"));
    PRESS(UI_KEY_B); PRESS(UI_KEY_B); CHECK(a.find && !typed[0]);
    PRESS(UI_KEY_B); CHECK(!a.find && !lib_in);
    find_no = 1;
    PRESS(UI_KEY_LEFT); CHECK(!a.find && !lib_in && LOOK() && !w.can_find);
    find_no = 0;
}

int main(void)
{
    static const char *const t[7] = { "Harbour", "Low Water", "Paper Boats", "Lanterns", "North", "Tin Roof", "Ferry" };
    for (int i = 0; i < 40; i++) {
        snprintf(label[i], sizeof label[i], "%d %s", i + 1, t[i % 7]);
        item[i] = (struct ui_item){ i == 2 ? UI_ICON_PLAY : i % 9 == 8 ? UI_ICON_FOLDER : UI_ICON_NOTE, i % 11 != 10, label[i], i % 5 ? "3:10" : 0, { 0, 0 } };
    }
    srand(7);
    ui_font_set_ext(&kana_ext);
    for (int th = 0; th < UI_THEMES; th++) { screens(th); depth = lib_in = lib_none = 0; sorted = 1; shell(th); }
    depth = lib_in = lib_none = 0;
    more_on = 1;
    shell(0);
    depth = lib_in = lib_none = more = more_on = 0;
    beside();
    a_to_z();
    letters_of_search();
    no_library();
    function_key();
    dim();
    loader_row();
    levels();
    cover();
    printf(fails ? "%d FAILED\n" : "OK\n", fails);
    return fails != 0;
}
