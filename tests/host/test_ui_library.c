/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The Library screens (UI backlog L-7) against a stand-in for the library's service: 300 artists and 900 songs with
 * made-up names. Checks the lists opened one from another and the way back, that every row shown is the service's row
 * at that place wherever the list is scrolled, the held key's letters, a change of the lists while one is open, the
 * messages without lists, and that drawing through the scene gives the full redraw's pixels.
 */
#include <stdio.h>
#include <string.h>
#include "munix/svc_library.h"
#include "ui_library.h"

static struct lib_status srv;                    /* the service's page */
static int calls, gone, plays, have = 1;
static struct { struct lib_list l; uint32_t row; } played;
#define ARTISTS 300u
static uint32_t big;                             /* the length of the lists of all albums and all songs, 0: 900 */
static int cant;                                 /* songs 5 to 8 can't be played */
static uint32_t shift;                           /* rows put before all others by a change */
static uint32_t srv_len(const struct lib_list *l)
{
    switch (l->list) {
    case LIB_L_FAVS: return srv.favs;
    case LIB_L_ARTISTS: return ARTISTS + shift - (uint32_t)gone;
    case LIB_L_GENRES: return 12;
    case LIB_L_GENRE_ARTISTS: return 25;
    case LIB_L_PLAYLISTS: return srv.vol[l->volume].playlists;
    case LIB_L_ARTIST_ALBUMS: case LIB_L_GENRE_ALBUMS: return 3;
    case LIB_L_ALBUM_SONGS: return 14;
    case LIB_L_ARTIST_SONGS: return 42;
    default: return big ? big : 900;
    }
}
static int stale_gen(const struct lib_list *l) { return l->gen != (l->list == LIB_L_FAVS ? srv.c_favs : srv.vol[l->volume].c_lists); }
/* artists: number n is "<A..Z> artist n", in order; the row of number n is n + shift (one gone: the later ones move) */
static void srv_row(const struct lib_list *l, uint32_t i, struct lib_row *r)
{
    memset(r, 0, sizeof *r);
    uint32_t n = i;
    r->kind = LIB_R_SONG;
    if (l->list == LIB_L_ARTISTS) {
        r->kind = LIB_R_ARTIST;
        n = i < shift ? 5000u + i : i - shift;
        if (gone && n < 5000u && n >= 40u) n++;  /* number 40 is the one that goes */
        r->songs = 42;
        snprintf(r->text, sizeof r->text, "%c artist %u", (char)(n >= 5000u ? 'A' : 'A' + (int)(n * 26u / ARTISTS)), n);
        if (n == ARTISTS - 1u) { r->flags = LIB_F_UNKNOWN; r->text[0] = 0; }
    } else if (l->list == LIB_L_GENRES || l->list == LIB_L_GENRE_ARTISTS || l->list == LIB_L_PLAYLISTS) {
        r->kind = l->list == LIB_L_GENRES ? LIB_R_GENRE : l->list == LIB_L_PLAYLISTS ? LIB_R_PLAYLIST : LIB_R_ARTIST;
        r->songs = 77;
        snprintf(r->text, sizeof r->text, "Name %u", n);
    } else if (l->list == LIB_L_ALBUMS || l->list == LIB_L_ARTIST_ALBUMS || l->list == LIB_L_GENRE_ALBUMS) {
        r->kind = LIB_R_ALBUM;
        r->year = (uint16_t)(n == 2 ? 0 : 2001u + n);
        r->songs = 14;
        snprintf(r->text, sizeof r->text, "Album %u of %u", n, l->a);
        snprintf(r->text2, sizeof r->text2, "Album artist %u", n);
    } else {
        r->len_s = (uint16_t)(200u + n);
        r->track = (uint16_t)(n + 1u);
        r->disc = 1;
        r->flags = n == 3 ? LIB_F_PLAYING : 0;
        if (n >= 5 && n <= 7 && cant) { r->flags = LIB_F_CANT; r->why = (uint8_t)(n - 4u); }     /* 3: a reason the app doesn't know */
        if (n == 8 && cant) r->flags = LIB_F_MISSING;
        snprintf(r->text, sizeof r->text, "Song %u", n);
        snprintf(r->text2, sizeof r->text2, "Artist %u", n);
    }
    r->num = 1000u + n;
    r->id[0] = 0x10000u * l->list + n + 1u;
    r->id[1] = 7;
}
static int32_t t_rows(const struct lib_list *l, uint32_t f, uint32_t n, struct lib_row *r, uint32_t *len)
{
    calls++;
    if (stale_gen(l)) return SYS_ESTATE;
    *len = srv_len(l);
    uint32_t k = 0;
    while (k < n && f + k < *len) { srv_row(l, f + k, &r[k]); k++; }
    return (int32_t)k;
}
static int32_t t_find(const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row)
{
    if (stale_gen(l)) return SYS_ESTATE;
    *row = LIB_NOROW;
    for (uint32_t k = 0; k <= srv_len(l); k++) {     /* (where it was first, then from the top) */
        struct lib_row r;
        uint32_t i = k ? k - 1u : hint;
        if (i >= srv_len(l)) continue;
        srv_row(l, i, &r);
        if (r.id[0] == id[0] && r.id[1] == id[1]) { *row = i; break; }
    }
    return APP_OK;
}
static int32_t t_letters(const struct lib_list *l, uint32_t first[LIB_LETTERS_N])
{
    if (stale_gen(l)) return SYS_ESTATE;
    if (l->list != LIB_L_ARTISTS) return 0;
    uint32_t len = srv_len(l), i = 0;
    for (unsigned k = 0; k < LIB_LETTERS_N; k++) {
        for (; i < len; i++) {
            struct lib_row r;
            srv_row(l, i, &r);
            unsigned at = r.flags & LIB_F_UNKNOWN ? 37u : (unsigned)(r.text[0] - 'A' + 1);
            if (at >= k) break;
        }
        first[k] = i;
    }
    return LIB_LETTERS_N;
}
static int32_t t_play(const struct lib_list *l, uint32_t row, const struct lib_row *seen)
{
    struct lib_row r;
    if (stale_gen(l)) return SYS_ESTATE;
    srv_row(l, row, &r);
    if (r.id[0] != seen->id[0]) return SYS_ESTATE;
    plays++;
    played.l = *l;
    played.row = row;
    return APP_OK;
}
static int updates;                              /* LIB_UPDATE asked for */
static int32_t t_update(uint32_t v) { updates += v == 0 ? 1 : 100; return APP_OK; }
static const volatile struct lib_status *t_page(void) { return have ? &srv : 0; }
uint64_t sys_call4(uint32_t n, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { (void)n; (void)a; (void)b; (void)c; (void)d; return 0; }
#define lib_status_page t_page
#define lib_rows t_rows
#define lib_find t_find
#define lib_letters t_letters
#define lib_play t_play
#define lib_update t_update
#include "../../products/ap30-player/ui/ui_library.c"

#include "munix/ui_scene.h"
#include "munix/ui_scenes.h"
#include "munix/ui_shell_view.h"
static int fails;
#define CHECK(x) do { if (!(x)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); } } while (0)
#define W 296
#define H 240
static uint16_t pa[W * H], pb[W * H];
static uint8_t inset[62];
static struct ui_now now = { "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78, "FLAC", "",
                             { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 41u, 0, 0, 0, 0 };
static struct ui_lib_ops lops;
static struct ui_shell_ops sops;
static struct ui_shell sh, ref;
static struct ui_canvas ca, cb;
static struct ui_scene sc;
static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
static uint32_t t_ms = 1000;

/* the rows' memory is the app's and shared (a cover, the theme files): with taken it goes to another after every step and
   comes back as rubbish, and each picture must still be the one of the run in which nobody took it */
static struct ul_mem shared;
static int chosen;                               /* songs chosen: the app is told of each one that starts */
void ui_chosen(void) { chosen++; }
struct ul_mem *ul_mem(void) { return &shared; }
static int taken;
static uint32_t pic[4096];
static unsigned npic, npic0;
static void take(void)
{
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < sizeof pa / sizeof pa[0]; i++) h = (h ^ ((const uint16_t *)pa)[i]) * 16777619u;
    CHECK(npic < sizeof pic / sizeof pic[0]);
    if (!taken) pic[npic] = h;
    CHECK(pic[npic] == h);
    npic++;
    if (!taken) return;
    memset(&shared, 0xA5, sizeof shared);
    ul_drop();
}
static void draw(void)                           /* through the scene, against the full redraw */
{
    ui_shell_draw_scene(&sh, &sc);
    ref = sh;
    ref.c = &cb;
    ref.u.c = &cb;
    ref.dirty = UI_DIRTY_ALL;
    ui_shell_draw(&ref);
    CHECK(!memcmp(pa, pb, sizeof pa));
    ul_seen(sh.sel[UI_SCR_LIB]);
    take();                                      /* (as the app: a cover's slice comes after it) */
}
static void key(unsigned k) { ui_shell_key(&sh, k, 1, t_ms); ui_shell_key(&sh, k, 4, t_ms += 50); draw(); }
static void hold(unsigned k, unsigned ms)
{
    ui_shell_key(&sh, k, 1, t_ms);
    for (unsigned t = 0; t < ms; t += 60) { ui_shell_key(&sh, k, 3, t_ms += 60); draw(); }
    ui_shell_key(&sh, k, 4, t_ms);
}
static int SEL(void) { return sh.sel[UI_SCR_LIB]; }
static void row(int i, struct ui_item *it, char *l, char *v)
{
    l[0] = v[0] = 0;
    *it = (struct ui_item){ UI_ICON_NONE, 1, l, 0, { 0, 0 } };
    lops.item(0, i, it, l, 64, v, UI_VAL_MAX);
}
static void news(void)
{
    int r = 0, k = ul_news(&r);
    if (k == 2) ui_shell_lib_row(&sh, r);
    else if (k) sh.dirty = UI_DIRTY_ALL;
    draw();
}

static void run(int theme)
{
    struct ui_item it;
    char l[64], v[UI_VAL_MAX];
    const char *t[3];
    memset(&srv, 0, sizeof srv);
    shift = 0; gone = 0; plays = 0;
    srv.favs = 24;
    srv.c_favs = 3;
    srv.vol[0] = (struct lib_vol){ .c_lists = 5, .state = LIB_ST_READY, .songs = 900, .artists = 300, .albums = 900,
                                   .genres = 12, .playlists = 2 };
    CHECK(ul_init(&lops) == 1);
    sops.lib = &lops;
    struct ui_prefs p;
    ui_prefs_defaults(&p);
    p.theme = (uint8_t)theme;
    ui_canvas_rows(&ca, pa, W, H, W);
    ui_canvas_rows(&cb, pb, W, H, W);
    ui_shell_init(&sh, &ca, inset, 62, &p, &sops, &now);
    ui_scene_init(&sc, &cost);
    draw();
    sh.sel[UI_SCR_MENU] = 2;
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_LIB && !strcmp(lops.title(0), "Library") && lops.count(0) == 7);
    ul_no_favs(1);                               /* (an image without favourites: the lists move up by one) */
    CHECK(lops.count(0) == 6);
    {
        struct ui_item it = { 0 };
        char l[40], v[40];
        lops.item(0, 0, &it, l, sizeof l, v, sizeof v);
        CHECK(!strcmp(l, "Artists"));
    }
    ul_no_favs(0);
    srv.c_favs = 0; srv.vol[0].playlists = 0; srv.c_state++;   /* (a service without favourites, a card without playlists) */
    { int row = 0; (void)ul_news(&row); }
    CHECK(lops.count(0) == 5);
    srv.c_favs = 3; srv.vol[0].playlists = 2; srv.c_state++;
    { int row = 0; (void)ul_news(&row); }
    CHECK(lops.count(0) == 7);
    row(3, &it, l, v);
    CHECK(!strcmp(l, "Songs") && !strcmp(v, "900"));
    srv.vol[1] = srv.vol[0];                     /* both have music: Storage appears, and switches */
    srv.vol[1].songs = 5204;
    srv.c_state++;
    news();
    CHECK(lops.count(0) == 8);
    CHECK(lops.open(0, 6) == 3);
    row(3, &it, l, v);
    CHECK(!strcmp(v, "5,204"));
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Storage") && !strcmp(v, "Internal"));
    CHECK(lops.open(0, 6) == 3);
    srv.vol[1].state = LIB_ST_NONE;
    srv.c_state++;
    news();
    CHECK(lops.count(0) == 7);

    /* artists: every row right wherever the list is, up and down, wrapped and by letters */
    key(UI_KEY_DOWN);
    key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Artists") && lops.count(0) == 300);
    calls = 0;
    for (int i = 0; i < 60; i++) {
        key(UI_KEY_DOWN);
        char want[64];
        snprintf(want, sizeof want, "%c artist %d", 'A' + SEL() * 26 / 300, SEL());
        row(SEL(), &it, l, v);
        CHECK(!strcmp(l, want) && SEL() == i + 1);
    }
    CHECK(calls <= 60 || taken);                          /* (a move reads at most one page) */
    for (int i = 0; i < 61; i++) key(UI_KEY_UP);
    CHECK(SEL() == 299);                         /* (wrapped at the top) */
    row(299, &it, l, v);
    CHECK(!strcmp(l, "Unknown artist"));
    key(UI_KEY_DOWN);
    CHECK(SEL() == 0);
    hold(UI_KEY_DOWN, 1200 + 180 * 3);
    CHECK(sh.letter >= 'A' && sh.letter <= 'Z');
    row(SEL(), &it, l, v);
    CHECK((unsigned)l[0] == sh.letter);
    int at = SEL();
    row(at - 1, &it, l, v);
    CHECK((unsigned)l[0] == sh.letter - 1u);     /* the first of its letter */
    CHECK(ui_shell_time(&sh, t_ms) <= UI_LETTER_SHOW_MS);
    t_ms += UI_LETTER_SHOW_MS;
    ui_shell_time(&sh, t_ms);
    CHECK(!sh.letter);
    draw();
    hold(UI_KEY_DOWN, 9000);                     /* to the end, and it stays there */
    CHECK(SEL() == 299 && sh.letter == 0x2026u);
    hold(UI_KEY_UP, 9000);
    CHECK(SEL() == 0);

    /* an artist, All songs, an album, a song; and the way back to each row */
    for (int i = 0; i < 45; i++) key(UI_KEY_DOWN);
    key(UI_KEY_A);
    CHECK(lops.count(0) == 4 && !strcmp(lops.title(0), "D artist 45"));
    row(0, &it, l, v);
    CHECK(!strcmp(l, "All songs") && !strcmp(v, "42"));
    row(1, &it, l, v);
    CHECK(!strcmp(l, "Album 0 of 1045") && !strcmp(v, "2001"));
    row(3, &it, l, v);
    CHECK(!v[0]);                                /* no year known */
    key(UI_KEY_A);
    CHECK(lops.count(0) == 42);
    row(3, &it, l, v);
    CHECK(it.icon == UI_ICON_PLAY && !strcmp(v, "3:23"));
    key(UI_KEY_B);
    CHECK(SEL() == 0 && lops.count(0) == 4);
    key(UI_KEY_DOWN); key(UI_KEY_DOWN);
    key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Album 1 of 1045"));
    row(4, &it, l, v);
    CHECK(!strcmp(l, "5 Song 4") && it.icon == UI_ICON_NOTE);

    /* songs that can't be played: grey, OK says why until the next key and starts nothing */
    {
        static const char *const why[4] = { "Can't read this format yet", "Rate or channels don't fit", 0, "Moved, or its card is out" };
        int p0 = plays, at = SEL(), c0 = chosen;
        cant = 1;
        srv.vol[0].c_lists++; srv.c_state++;     /* (read again) */
        news();
        while (SEL() < 5) key(UI_KEY_DOWN);
        for (int i = 0; i < 4; i++) {
            row(5 + i, &it, l, v);
            CHECK(!(it.enabled & UI_ITEM_ON) && !strcmp(v, i == 3 ? "Not found" : "Can't play"));
            int f0 = sh.first[UI_SCR_LIB];
            key(UI_KEY_A);
            CHECK(SEL() - sh.first[UI_SCR_LIB] <= ui_shell_rows(&sh) - 3);
            CHECK(sh.scr == UI_SCR_LIB && sh.say && (why[i] ? sh.say_why && !strcmp(sh.say_why, why[i]) : !sh.say_why));
            key(i & 1 ? UI_KEY_B : UI_KEY_A);    /* only closes it */
            CHECK(!sh.say && SEL() == 5 + i && lops.count(0) == 14);
            CHECK(sh.first[UI_SCR_LIB] == f0);   /* the list is back where it was */
            key(UI_KEY_A);
            key(UI_KEY_DOWN);                    /* closes it and moves */
            CHECK(!sh.say && SEL() == 6 + i);
        }
        key(UI_KEY_UP);
        key(UI_KEY_A);
        news();
        CHECK(sh.say);
        cant = 0;
        srv.vol[0].c_lists++; srv.c_state++;     /* other lists: the note goes with its row */
        news();
        CHECK(!sh.say && plays == p0 && chosen == c0);
        while (SEL() > at) key(UI_KEY_UP);
    }

    /* the lists change under the open album: 7 artists before the others; the same album, the same row, the same way */
    key(UI_KEY_DOWN); key(UI_KEY_DOWN);
    shift = 7;
    srv.vol[0].c_lists++;
    news();
    CHECK(sh.scr == UI_SCR_LIB && !strcmp(lops.title(0), "Album 1 of 1045") && SEL() == 2);
    key(UI_KEY_A);
    CHECK(plays == 1 && played.row == 2 && played.l.list == LIB_L_ALBUM_SONGS && sh.scr == UI_SCR_NOW);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 2);
    key(UI_KEY_B);
    CHECK(SEL() == 2 && !strcmp(lops.title(0), "D artist 45"));
    key(UI_KEY_B);
    CHECK(SEL() == 52);
    row(52, &it, l, v);
    CHECK(!strcmp(l, "D artist 45"));
    for (int i = 0; i < 5; i++) key(UI_KEY_UP);  /* number 40 */
    row(SEL(), &it, l, v);
    CHECK(!strcmp(l, "D artist 40"));
    key(UI_KEY_A);
    gone = 1;                                    /* the open artist is gone: its list, at its place */
    srv.vol[0].c_lists++;
    news();
    CHECK(!strcmp(lops.title(0), "Artists") && SEL() == 47);
    row(SEL(), &it, l, v);
    CHECK(!strcmp(l, "D artist 41"));
    key(UI_KEY_B);

    /* songs: from the list of all, with the artist; a genre: its artists under All songs */
    CHECK(SEL() == 1);
    key(UI_KEY_DOWN); key(UI_KEY_DOWN);
    key(UI_KEY_A);
    row(8, &it, l, v);
    CHECK(!strcmp(v, "Artist 8") && (it.enabled & UI_ITEM_YIELD));
    hold(UI_KEY_DOWN, 1500);                     /* (this stand-in has no letters for it: pages) */
    CHECK(!sh.letter && SEL() > 20);
    key(UI_KEY_A);
    CHECK(plays == 2 && played.l.list == LIB_L_SONGS);
    key(UI_KEY_B); key(UI_KEY_B);
    key(UI_KEY_DOWN);
    key(UI_KEY_A); key(UI_KEY_A);
    CHECK(lops.count(0) == 26);
    key(UI_KEY_DOWN); key(UI_KEY_A);
    CHECK(lops.count(0) == 3);                   /* (no list of an artist's songs in one genre: no All songs row) */
    key(UI_KEY_A);
    CHECK(lops.count(0) == 14);
    for (int i = 0; i < 4; i++) key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 4);

    /* no favourites: says so, and OK does nothing */
    srv.favs = 0; srv.c_favs++; srv.c_state++;
    news();
    for (int i = 0; i < 4; i++) key(UI_KEY_UP);
    key(UI_KEY_A);
    CHECK(lops.count(0) == 0 && !strcmp(lops.empty(0), "No favourites yet"));
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_LIB && plays == 2);
    key(UI_KEY_B);

    /* a list open when the card goes: the first screen says why, Back still leads out; read again: its progress */
    key(UI_KEY_DOWN); key(UI_KEY_A);
    srv.vol[0].state = LIB_ST_NONE; srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "No microSD card"));
    key(UI_KEY_A); key(UI_KEY_DOWN);
    CHECK(sh.scr == UI_SCR_LIB);
    srv.vol[0].state = LIB_ST_FIRST; srv.vol[0].read = 1240; srv.vol[0].to_read = 5204; srv.c_state++;
    news();
    CHECK(ul_reading() && lops.msg(0, t) && !strcmp(t[1], "1,240 of 5,204 songs"));
    srv.vol[0].read = 1300;                      /* (without an event) */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[1], "1,300 of 5,204 songs"));
    CHECK(!strcmp(t[2], "You can play from Folders meanwhile"));
    srv.vol[0].read = 5204;                      /* all read: what takes the time now is the sorting */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Sorting your music") && !strcmp(t[1], "5,204 songs"));
    srv.vol[0].read = 1300;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Reading your music"));
    srv.vol[0].busy = LIB_B_PAUSE; srv.c_state++;   /* the music plays on: the count stands still, and why */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[1], "1,300 of 5,204 songs") && !strcmp(t[2], "Continues when the music pauses"));
    srv.vol[0].busy = LIB_B_WORKING; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[2], "You can play from Folders meanwhile"));
    srv.vol[0].busy = LIB_B_NO;
    srv.vol[0].state = LIB_ST_FAILED; srv.vol[0].problem = LIB_P_ROOM; srv.vol[0].need_mb = 9; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[1], "Internal storage is full") && !strcmp(t[2], "Needs 9 MB free"));
    updates = 0;
    key(UI_KEY_DOWN); key(UI_KEY_RIGHT);         /* only A tries again */
    CHECK(updates == 0 && sh.scr == UI_SCR_LIB);
    key(UI_KEY_A);
    CHECK(updates == 1 && sh.scr == UI_SCR_LIB);
    CHECK(lops.msg(0, t) == 1 && !strcmp(t[0], "Reading your music"));   /* (at once, before the service begins) */
    key(UI_KEY_A);
    CHECK(updates == 1);
    srv.c_state++;                               /* it failed again */
    news();
    CHECK(lops.msg(0, t) == 2 && !strcmp(t[0], "Can't build the library"));
    for (unsigned q = 0; q <= LIB_P_HOME; q++) {
        srv.vol[0].problem = (uint8_t)q; srv.c_state++;
        news();
        const struct ui_font *f = sh.u.ty->body;
        CHECK(lops.msg(0, t) && ui_text_width(f, t[1]) <= W - 2 * 24 && ui_text_width(f, t[2]) <= W - 2 * 24);
        CHECK(lops.msg(0, t) == (q == LIB_P_HOME ? 3 : 2));
        CHECK(q == LIB_P_LEFT_OUT || (t[2][0] && (q == LIB_P_NONE || t[1][0])));
    }
    updates = 0;
    key(UI_KEY_A);                               /* (the storage itself failed: no "Try again") */
    CHECK(updates == 0);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_MENU);
    srv.vol[0].state = LIB_ST_READY; srv.vol[0].problem = 0; srv.vol[0].c_lists++; srv.c_state++;
    news();
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_LIB && lops.count(0) == 7 && !lops.msg(0, t));
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Read music again") && !v[0] && it.enabled);
    sh.sel[UI_SCR_LIB] = 6;
    key(UI_KEY_A);                               /* asked for; the row stays selected and says how far it is */
    CHECK(updates == 1 && SEL() == 6 && !strcmp(lops.title(0), "Library"));
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Updating") && !v[0] && !it.enabled);   /* (at once, before the service begins) */
    key(UI_KEY_A);
    CHECK(updates == 1);
    srv.vol[0].busy = LIB_B_WORKING; srv.vol[0].read = 3; srv.vol[0].to_read = 10; srv.c_state++;
    news();
    CHECK(lops.count(0) == 7);
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Updating") && !strcmp(v, "3 of 10") && !it.enabled && SEL() == 6);
    key(UI_KEY_A);                               /* (not twice) */
    CHECK(updates == 1);
    srv.vol[0].read = 10;
    news();
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Updating") && !strcmp(v, "Sorting") && !it.enabled);
    srv.vol[0].read = 3;
    srv.vol[0].busy = LIB_B_PAUSE; srv.c_state++;
    news();
    CHECK(lops.count(0) == 7);
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Updating") && !strcmp(v, "When paused") && !it.enabled && !lops.msg(0, t));
    srv.vol[0].busy = LIB_B_NO; srv.c_state++;
    news();
    CHECK(lops.count(0) == 7);
    for (unsigned q = 0; q <= LIB_P_HOME; q++) {  /* it failed: the old lists stay, the row says so */
        srv.vol[0].problem = (uint8_t)q; srv.c_state++;
        news();
        row(6, &it, l, v);
        int ok = q == LIB_P_NONE || q == LIB_P_LEFT_OUT;
        CHECK(!strcmp(l, ok ? "Read music again" : "Read again") && it.enabled && !lops.msg(0, t));
        CHECK(!strcmp(v, ok ? "" : q <= LIB_P_PIECES ? "Storage full" : "Failed"));
    }
    srv.vol[0].problem = LIB_P_NONE; srv.c_state++;
    news();
    sh.sel[UI_SCR_LIB] = 0;
    sh.dirty = UI_DIRTY_ALL;
    draw();
    /* more songs than 16 bits count: the numbers, a list opened from far down, the way back to its row, and after a change */
    big = 470000;
    srv.vol[0].songs = big; srv.vol[0].left_out = 70001; srv.vol[0].c_lists++; srv.c_state++;
    news();
    row(3, &it, l, v);
    CHECK(!strcmp(l, "Songs") && !strcmp(v, "470,000"));
    row(6, &it, l, v);
    CHECK(!strcmp(l, "Only in Folders") && !strcmp(v, "70,001"));
    sh.sel[UI_SCR_LIB] = 2;
    key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Albums") && lops.count(0) == 470000);
    ui_shell_lib_row(&sh, 400000);
    draw();
    row(400000, &it, l, v);
    CHECK(!strcmp(l, "Album 400000 of 0"));
    key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Album 400000 of 0") && lops.count(0) == 14);
    plays = 0;
    key(UI_KEY_A);
    CHECK(plays == 1 && played.l.a == 401000u);
    sh.scr = UI_SCR_LIB; sh.dirty = UI_DIRTY_ALL;   /* (it went to Now playing) */
    srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(!strcmp(lops.title(0), "Album 400000 of 0"));
    key(UI_KEY_B);
    CHECK(SEL() == 400000);
    key(UI_KEY_B);
    big = 0;
    srv.vol[0].songs = 900; srv.vol[0].left_out = 0; srv.vol[0].c_lists++; srv.c_state++;
    news();
    key(UI_KEY_B);
    sops.lib = 0;                                /* an image without the library: the tile leads nowhere */
    ui_shell_set_prefs(&sh, &p);
    draw();
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_MENU);
}

int main(void)
{
    for (int y = 0; y < 62; y++) {
        int x = 0;
        while ((62 - x) * (62 - x) + (62 - y) * (62 - y) > 62 * 62) x++;
        inset[y] = (uint8_t)x;
    }
    have = 0;
    CHECK(ul_init(&lops) == 0);
    have = 1;
    for (int th = 0; th < 4; th++) run(th);
    npic0 = npic;
    npic = 0;
    taken = 1;
    for (int th = 0; th < 4; th++) run(th);
    CHECK(npic == npic0 && npic > 100);
    if (fails) return 1;
    fprintf(stderr, "ok library screens\n");
    return 0;
}
