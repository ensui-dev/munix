/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The Library screens (UI backlog L-7) against a stand-in for the library's service: 300 artists and 900 songs with
 * made-up names. Checks the lists opened one from another and the way back, that every row shown is the service's row
 * at that place wherever the list is scrolled, the held key's letters, a change of the lists while one is open, the
 * messages without lists, and that drawing through the scene gives the full redraw's pixels.
 */
#define _GNU_SOURCE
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
/* the apps from the card: ap[] in the order the service finds them */
#include "munix/svc_apps.h"
#include "munix/sys.h"
static struct app_item ap[APPS_MAX], opened, last_app;
static int ap_n, ap_state, ap_lists, last_end, mem_out, mem_no;
static uint32_t ap_unread, ap_left;
static uint32_t pool[APPS_MAX * sizeof(struct app_item) / 4u + 48u * sizeof(struct lib_row) / 4u];   /* (the finds need their own size) */
static int32_t t_apps(struct app_item *it, uint32_t max, uint32_t *left_out, uint32_t *unread)
{
    ap_lists++;
    if (left_out) *left_out = ap_left;
    *unread = ap_unread;
    if (ap_state) { ap_state--; return SYS_ESTATE; }
    int n = ap_n < (int)max ? ap_n : (int)max;
    memcpy(it, ap, (size_t)n * sizeof *it);
    return n;
}
static int open_ans, last_code;
static int32_t t_open(const struct app_item *it) { opened = *it; return open_ans; }
static int32_t t_last(struct app_item *it, int32_t *code) { *code = last_code; int e = last_end; last_end = 0; *it = last_app; return e; }
static void *t_get(uint32_t n, uint32_t how) { (void)how; if (mem_no || n > sizeof pool) return 0; mem_out++; memset(pool, 0xA5, sizeof pool); return pool; }
static int32_t t_put(void *p, uint32_t n) { (void)n; mem_out -= p == (void *)pool; memset(pool, 0x5A, sizeof pool); return 0; }
#define apps_list t_apps
#define apps_open t_open
#define apps_last t_last
/* the search: every name with the text in it, folder by folder; a hundred names a call */
static int no_search, finds;
static int begins(const char *s, const char *t)  /* a word of s begins with t (the names here have letters, digits and spaces) */
{
    for (const char *p = s; (p = strcasestr(p, t)) != 0; p++) if (p == s || p[-1] == ' ') return 1;
    return 0;
}
static int32_t t_search(const struct lib_search *q, uint32_t max, struct lib_row *r, uint32_t *next)
{
    struct lib_row one;
    uint32_t n = 0, at = q->at, look = 100;
    static const struct { uint8_t list, kind; } of[3] = { { LIB_L_ARTISTS, LIB_S_ARTISTS }, { LIB_L_ALBUMS, LIB_S_ALBUMS }, { LIB_L_SONGS, LIB_S_SONGS } };
    if (!q->text[0] || !max || max > LIB_ROWS) return -99;
    if (no_search) return SYS_EINVAL;
    if (q->gen != srv.vol[q->volume].c_lists) return SYS_ESTATE;
    finds++;
    for (; look && n < max; look--, at++) {
        uint32_t i = at;
        int k = 0;
        struct lib_list l = { 0, q->volume, q->gen, 0, 0 };
        for (; k < 3; k++) {
            l.list = of[k].list;
            if (i < srv_len(&l)) break;
            i -= srv_len(&l);
        }
        if (k == 3) { at = LIB_NOROW; break; }
        srv_row(&l, i, &one);
        uint32_t g = q->kinds & (LIB_S_BEGINS | LIB_S_WITHIN);
        if (q->kinds & of[k].kind && strcasestr(one.text, q->text) &&
            (!g || g == (LIB_S_BEGINS | LIB_S_WITHIN) || (g == LIB_S_BEGINS) == begins(one.text, q->text))) r[n++] = one;
    }
    *next = at;
    return (int32_t)n;
}
#define lib_search_rows t_search
#define sys_mem_get t_get
#define sys_mem_put t_put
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
                             { 5, 9, 3, 7 }, 0, 0, UI_VOL_ON | 41u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
static struct ui_lib_ops lops;
static struct ui_shell_ops sops;
static struct ui_shell sh, ref;
static struct ui_canvas ca, cb;
static struct ui_scene sc;
static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
static uint32_t t_ms = 1000;

static int chosen;                               /* songs chosen: the app is told of each one that starts */
void ui_chosen(const char *name, int file) { (void)name; (void)file; chosen++; }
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
}
static void key(unsigned k) { ui_shell_key(&sh, k, 1, t_ms); ui_shell_key(&sh, k, 4, t_ms += 50); draw(); }
static void hold(unsigned k, unsigned ms)
{
    ui_shell_key(&sh, k, 1, t_ms);
    for (unsigned t = 0; t < ms; t += 60) { ui_shell_key(&sh, k, 3, t_ms += 60); draw(); }
    ui_shell_key(&sh, k, 4, t_ms);
}
static int is(int i, const char *want)           /* the first screen's row i */
{
    struct ui_item it = { 0 };
    char l[64] = "", v[64] = "";
    lops.item(0, i, &it, l, sizeof l, v, sizeof v);
    return !strcmp(l, want);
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

/* what should be found, and that it is */
static void found_all(const char *text)
{
    struct ui_item it;
    char l[64], v[UI_VAL_MAX];
    int n = 0, more = 0;
    for (int pass = 0; pass < 4 && !(n == 48 && more); pass++) {     /* names, then songs, with a word that begins with it; then the others */
        int top = pass & 1 ? 48 : (n + 49) / 2;
        if (pass == 2 && more) continue;
        for (int k = 0; k < 3; k++) {
            struct lib_list a = { k == 0 ? LIB_L_ARTISTS : k == 1 ? LIB_L_ALBUMS : LIB_L_SONGS, (uint8_t)vol, srv.vol[vol].c_lists, 0, 0 };
            struct lib_row r;
            if ((k == 2) != (pass & 1)) continue;
            for (uint32_t i = 0; text[0] && i < srv_len(&a); i++) {
                srv_row(&a, i, &r);
                if (!strcasestr(r.text, text) || begins(r.text, text) != (pass < 2)) continue;
                if (n == top) { more = 1; break; }
                row(n, &it, l, v);
                CHECK(!strcmp(l, r.text) && !strcmp(v, k == 0 ? "Artist" : k == 1 ? "Album" : r.text2));
                n++;
            }
        }
    }
    CHECK(lops.count(0) == n + more);
    if (more) { row(n, &it, l, v); CHECK(!(it.enabled & 1u) && !strncmp(l, "More", 4)); }
}
static void steps(void)
{
    int k = 0, e;
    while ((e = ul_find_step(1)) == UL_FIND_NEWS && ++k < 400) { sh.dirty = UI_DIRTY_ALL; draw(); }
    CHECK(e == UL_FIND_DONE && k < 400);
}
static const char *typed(void) { const char *t; (void)lops.find(0, UI_FIND_SHOWS, 0, &t); return t; }
static void type(const char *s)                  /* by the keys, from wherever the chosen letter is */
{
    for (; *s; s++) {
        int want = *s == ' ' ? 26 : *s >= 'A' ? *s - 'A' : 30 + *s - '0', k = 0;
        while (sh.find && (sh.find - 1) / 10 != want / 10 && k++ < 9) key((sh.find - 1) / 10 > want / 10 ? UI_KEY_UP : UI_KEY_DOWN);
        while (sh.find && sh.find - 1 != want && k++ < 30) key(UI_KEY_RIGHT);
        CHECK(sh.find - 1 == want);
        key(UI_KEY_A);
    }
}
static void find_run(void)
{
    struct ui_item it;
    char l[64], v[UI_VAL_MAX];
    while (lops.up(0)) { }
    ui_shell_lib_row(&sh, 2);
    no_search = 1;                               /* an image without it: nothing opens, and nothing says so */
    CHECK(ul_init(&lops) == 1);
    key(UI_KEY_LEFT);
    CHECK(!sh.find && !strcmp(lops.title(0), "Home"));
    no_search = 0;
    CHECK(ul_init(&lops) == 1);
    key(UI_KEY_LEFT);
    CHECK(sh.find == 1 && ul_find_step(1) == UL_FIND_DONE && lops.count(0) == 0);
    type("ONG 12");                              /* (anywhere in the name) */
    CHECK(!strcmp(typed(), "ONG 12") && !mem_out);
    steps();
    CHECK(mem_out == 1);
    found_all("ONG 12");
    CHECK(!strcmp(lops.title(0), "Search: ONG 12"));
    key(UI_KEY_A);                               /* (another 2: the old finds stand until the new ones are there) */
    CHECK(ul_find_step(0) == UL_FIND_DONE && !mem_out);      /* the screen goes dark: its memory goes back */
    steps();
    found_all("ONG 122");
    key(UI_KEY_B);
    steps();
    found_all("ONG 12");
    while (sh.find) key(UI_KEY_DOWN);            /* to the finds, and back to the letter it was */
    CHECK(SEL() == 0);
    key(UI_KEY_DOWN);
    key(UI_KEY_B);
    CHECK(sh.find == 33 && !strcmp(typed(), "ONG 12"));
    ui_shell_event(&sh, UI_EV_WHEEL, -1, t_ms);
    CHECK(!sh.find && SEL() == 0);
    key(UI_KEY_DOWN);
    row(1, &it, l, v);
    plays = 0;
    key(UI_KEY_A);                               /* it plays among all songs */
    CHECK(plays == 1 && played.l.list == LIB_L_SONGS && played.row == 120 && !strcmp(l, "Song 120") && sh.scr == UI_SCR_NOW);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && !strcmp(lops.title(0), "Search: ONG 12"));
    steps();
    key(UI_KEY_B);
    type("X");
    steps();
    CHECK(lops.count(0) == 0 && !strcmp(lops.empty(0), "Nothing found"));
    int was = sh.find;
    key(UI_KEY_FN);                              /* home, and back to the letters */
    CHECK(!sh.find && SEL() == 2 && !strcmp(lops.title(0), "Home"));
    key(UI_KEY_FN);
    CHECK(sh.find == was && !strcmp(typed(), "ONG 12X"));
    for (int i = 0; i < 7; i++) key(UI_KEY_B);
    CHECK(sh.find && !typed()[0]);
    key(UI_KEY_B);
    CHECK(!sh.find && SEL() == 2 && !strcmp(lops.title(0), "Home"));
    key(UI_KEY_LEFT);
    type("2");                                   /* some begin with it, others have it further on, more than fit */
    steps();
    found_all("2");
    key(UI_KEY_B);
    type("99");                                  /* few of both: the ones that begin with it come first, and all are there */
    steps();
    found_all("99");
    key(UI_KEY_B);
    key(UI_KEY_B);
    type("ARTIST");                              /* too many: names first, with room for songs, and the last row says so */
    steps();
    found_all("ARTIST");
    while (sh.find) key(UI_KEY_DOWN);
    key(UI_KEY_A);                               /* an artist: its albums, and back to the finds */
    CHECK(top()->l.list == LIB_L_ARTIST_ALBUMS);
    CHECK(ul_find_step(1) == UL_FIND_DONE && !mem_out);
    key(UI_KEY_B);
    steps();
    found_all("ARTIST");
    key(UI_KEY_B);
    shift = 3;                                   /* the lists change: what was typed is looked for again */
    srv.vol[0].c_lists++; srv.c_state++;
    news();
    steps();
    found_all("ARTIST");
    CHECK(sh.find && !strcmp(typed(), "ARTIST"));
    shift = 0;
    srv.vol[0].c_lists++; srv.c_state++;
    news();
    mem_no = 1;                                  /* no memory just now: asked again later */
    (void)ul_find_step(0);
    CHECK(ul_find_step(1) == UL_FIND_LATE);
    sh.dirty = UI_DIRTY_ALL;
    draw();
    mem_no = 0;
    steps();
    found_all("ARTIST");
    for (int i = 0; i < 40; i++) key(UI_KEY_A);  /* the text is full: no more goes in, and none is cut in two */
    CHECK(strlen(typed()) == sizeof(((struct lib_search *)0)->text) - 1u);
    for (int i = 0; i < 3000 && fails < 5; i++) {        /* anything */
        static const uint8_t ks[] = { UI_KEY_UP, UI_KEY_DOWN, UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_A, UI_KEY_B, UI_KEY_A, UI_KEY_B, UI_KEY_FN };
        static unsigned x = 7;
        x = x * 1103515245u + 12345u;
        unsigned q = x >> 16;
        if (q % 5u == 0) { if (ul_find_step(sh.scr == UI_SCR_LIB) == UL_FIND_NEWS) sh.dirty = UI_DIRTY_ALL; draw(); }
        else if (q % 97u == 1u) { srv.vol[0].c_lists++; srv.c_state++; news(); }
        else if (q % 23u == 2u) { if (ui_shell_scrolls(&sh)) ui_shell_event(&sh, UI_EV_WHEEL, q & 64u ? 1 : -1, t_ms); draw(); }
        else key(ks[q / 128u % sizeof ks]);
        news();
        CHECK(SEL() >= 0 && mem_out <= 1);
        if (sh.find && i % 9 == 0) {
            char s[40];
            strcpy(s, typed());
            steps();
            found_all(s);
        }
    }
    (void)ul_find_step(0);
    CHECK(!mem_out);
    if (sh.scr != UI_SCR_LIB) { sh.scr = UI_SCR_LIB; sh.dirty = UI_DIRTY_ALL; }
    sh.find = 0;
    while (lops.up(0)) { }
    ui_shell_lib_row(&sh, 0);
    draw();
}

/* the apps' row at home, their list, opening one and the way back */
static void apps_run(void)
{
    struct ui_item it;
    char l[64], v[UI_VAL_MAX];
    const char *t[3];
    static const struct { const char *n; uint8_t why; } a[] = {
        { "snake", 0 }, { "Drums", APP_WHY_ASKS }, { "Mines", 0 }, { "Chess", APP_WHY_BIG }, { "Snake", 0 }, { "Abacus", 0 } };
    int r;
    while (lops.up(0)) { }
    ui_shell_lib_row(&sh, 0);
    CHECK(lops.count(0) == 7 && is(6, "Settings"));     /* an image without them: no row */
    ul_apps(1);
    CHECK(lops.count(0) == 8 && is(5, "Folders") && is(6, "Apps") && is(7, "Settings"));
    ap_n = 0;
    ui_shell_lib_row(&sh, 6);
    key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Apps") && lops.count(0) == 0 && lops.msg(0, t) == 1 && !strcmp(t[0], "No apps yet") && mem_out == 1);
    CHECK(!lops.help(0, 0, t));
    key(UI_KEY_A);                               /* nothing to open */
    key(UI_KEY_B);
    CHECK(SEL() == 6 && mem_out == 0 && !strcmp(lops.title(0), "Home"));
    mem_no = 1;
    key(UI_KEY_A);
    CHECK(lops.msg(0, t) == 1 && !strncmp(t[0], "Not enough", 10));
    key(UI_KEY_B);
    mem_no = 0;
    for (unsigned i = 0; i < sizeof a / sizeof a[0]; i++) {
        ap[i] = (struct app_item){ .why = a[i].why, .vol = i == 2, .cluster = 100u + i, .size = 2000, .version = "1.2.0", .perms = MAPP_P_DISPLAY | MAPP_P_INPUT, .how = i == 4 ? APP_ITEM_CONFINED : APP_ITEM_VM };
        strcpy(ap[i].name, a[i].n);
    }
    ap_n = 6;
    ap_state = 1;                                /* (a card moved meanwhile: asked again) */
    key(UI_KEY_A);
    static const char *const order[] = { "Abacus", "Mines", "snake", "Snake", "Chess", "Drums" };
    CHECK(lops.count(0) == 6 && SEL() == 0 && !lops.msg(0, t));
    for (int i = 0; i < 6; i++) {
        row(i, &it, l, v);
        CHECK(!strcmp(l, order[i]) && (it.enabled & 1u) == (i < 4) && !v[0] == (i < 4));
        CHECK(lops.help(0, i, t) == 1 && t[0][0]);
    }
    CHECK(lops.help(0, 0, t) && !strcmp(t[0], "Can't see any of your files.") && strstr(t[1], "back here"));
    app[1].perms |= MAPP_P_DATA;
    CHECK(lops.help(0, 1, t) && !strcmp(t[0], "Sees only what it saves on the card.") && strstr(t[1], "back here"));
    app[1].perms &= ~MAPP_P_DATA;
    /* Left: what the chosen one uses, beside the list */
    const char *nm = 0;
    key(UI_KEY_DOWN);
    key(UI_KEY_LEFT);
    CHECK(!strcmp(lops.title(0), "Mines") && lops.count(0) == 6 && SEL() == 0);
    CHECK(lops.side(0, 0, 0, &nm) == 1 && !strcmp(nm, "Abacus") && lops.side(0, 1, 0, &nm) == 2 && !strcmp(nm, "Mines") && !lops.side(0, 6, 0, &nm));
    static const char *const uses[6][2] = { { "Files", "None" }, { "Screen", "Yes" }, { "Music", "No" }, { "Settings", "No" },
                                            { "Stored on", "Player" }, { "Version", "1.2.0" } };
    for (int i = 0; i < 6; i++) {
        row(i, &it, l, v);
        CHECK(!strcmp(l, uses[i][0]) && !strcmp(v, uses[i][1]) && it.enabled & 1u && lops.help(0, i, t) == 1 && t[0][0]);
    }
    CHECK(!strcmp(t[0], "The app takes up 2 KB."));
    static const struct { const char *ver, *l, *v, *t0, *t1; } vers[] = {    /* whole in the row, or also above the size; none: the size */
        { "1.0.20270102", "Version", "1.0.20270102", "1.0.20270102", "The app takes up 2 KB." },
        { "2027.1.2", "Version", "2027.1.2", "The app takes up 2 KB.", "" }, { "", "Size", "2 KB", "The app takes up 2 KB.", "" },
        { "1234567890.1234567890.12-beta+7", "Version", "1234567890.1234567890.12-beta+7", "1234567890.1234567890.12-beta+7", "The app takes up 2 KB." } };
    for (int i = 0; i < 4; i++) {
        memset(app[1].version, 0, sizeof app[1].version);
        memcpy(app[1].version, vers[i].ver, strlen(vers[i].ver));
        row(5, &it, l, v);
        CHECK(!strcmp(l, vers[i].l) && !strcmp(v, vers[i].v) && lops.help(0, 5, t) == 1 && !strcmp(t[0], vers[i].t0) && !strcmp(t[1], vers[i].t1));
    }
    memcpy(app[1].version, "1.2.0", 6);          /* (as the screen has it) */
    static const struct { uint32_t p; const char *v, *t0, *t1; } scr[] = {   /* the screen and the keys: what it asks for */
        { 0, "No", "It shows nothing.", "" }, { MAPP_P_DISPLAY, "Yes", "It has the whole screen.", "" },
        { MAPP_P_INPUT, "No", "It shows nothing, but it gets", "the keys while it runs." },
        { MAPP_P_DISPLAY | MAPP_P_INPUT, "Yes", "It has the whole screen, and", "the keys while it runs." } };
    for (int i = 0; i < 4; i++) {
        app[1].perms = scr[i].p;
        row(1, &it, l, v);
        CHECK(!strcmp(v, scr[i].v) && lops.help(0, 1, t) == 1 && !strcmp(t[0], scr[i].t0) && !strcmp(t[1], scr[i].t1));
    }
    for (int i = 2; i--;) {                      /* its files: what it keeps itself, or none (as the screen has it) */
        app[1].perms = MAPP_P_DISPLAY | MAPP_P_INPUT | (i ? MAPP_P_DATA : 0u);
        row(0, &it, l, v);
        CHECK(!strcmp(v, i ? "Its own" : "None") && lops.help(0, 0, t) == 1 && !strcmp(t[0], i ? "It sees only what it saved itself," : "It can't see any of your files."));
        CHECK(!strcmp(t[1], i ? "up to 4 KB on your card." : ""));
    }
    key(UI_KEY_LEFT);                            /* (nothing more behind it) */
    key(UI_KEY_UP);
    CHECK(!strcmp(lops.title(0), "Mines") && SEL() == 5);
    key(UI_KEY_B);
    CHECK(!strcmp(lops.title(0), "Apps") && SEL() == 1 && lops.count(0) == 6 && !lops.side(0, 0, 0, &nm));
    ui_shell_lib_row(&sh, 4);                    /* one that can't run has none: the list says why */
    key(UI_KEY_LEFT);
    CHECK(!strcmp(lops.title(0), "Apps") && SEL() == 4);
    ui_shell_lib_row(&sh, 2);                    /* the card changes meanwhile: the list again, at that app */
    key(UI_KEY_LEFT);
    key(UI_KEY_DOWN);
    srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(!strcmp(lops.title(0), "Apps") && SEL() == 2 && lops.count(0) == 6);
    key(UI_KEY_LEFT);                            /* home from there, and back: the list */
    key(UI_KEY_FN);
    CHECK(!strcmp(lops.title(0), "Home") && SEL() == 6 && mem_out == 0);
    key(UI_KEY_FN);
    CHECK(!strcmp(lops.title(0), "Apps") && lops.count(0) == 6);
    ui_shell_lib_row(&sh, 1);                    /* A opens it from there */
    key(UI_KEY_LEFT);
    opened = (struct app_item){ 0 };
    open_ans = SYS_ESTATE;
    key(UI_KEY_DOWN);
    key(UI_KEY_A);
    CHECK(opened.cluster == 102u && !ul_leaving());
    open_ans = APP_OK;
    news();
    CHECK(!strcmp(lops.title(0), "Apps") && SEL() == 1);
    CHECK(lops.help(0, 4, t) && !strcmp(t[0], "It needs more memory"));
    key(UI_KEY_FN);                              /* home, and back to it: its row stays */
    CHECK(!strcmp(lops.title(0), "Home") && SEL() == 6 && mem_out == 0);
    key(UI_KEY_FN);
    CHECK(!strcmp(lops.title(0), "Apps") && mem_out == 1 && lops.count(0) == 6);
    ui_shell_lib_row(&sh, 4);
    opened = (struct app_item){ 0 };
    key(UI_KEY_A);                               /* one that can't run */
    CHECK(!opened.cluster && !ul_leaving() && sh.scr == UI_SCR_LIB);
    ui_shell_lib_row(&sh, 3);
    draw();
    ap[5] = ap[4]; ap[4] = ap[0]; ap[0] = ap[5]; ap_n = 5;       /* the card has others now: the chosen one is found again */
    srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(lops.count(0) == 5 && SEL() == 1 + (app[1].cluster != 104u) && app[SEL()].cluster == 104u);
    open_ans = SYS_ESTATE;                       /* it went at that moment: the list is read again, no app starts */
    r = ap_lists;
    key(UI_KEY_A);
    news();
    CHECK(!ul_leaving() && ap_lists == r + 1);
    open_ans = APP_OK;
    int q = SEL();
    app[q].why = APP_WHY_BARE;                   /* native code without protection: said, and never opened */
    opened = (struct app_item){ 0 };
    row(q, &it, l, v);
    CHECK(!(it.enabled & 1u) && !strcmp(v, "Unprotected") && lops.help(0, q, t) == 1 && strstr(t[0], "protected"));
    key(UI_KEY_A);
    CHECK(!ul_leaving() && !opened.cluster);
    app[q].why = 0;
    key(UI_KEY_A);                               /* any other opens at once, of either kind */
    CHECK(ul_leaving() && opened.cluster == 104u && !(opened.how & APP_ITEM_VM));
    for (int end = APPS_END_LEFT; end <= APPS_END_NOT_STARTED; end++) {     /* started again after it */
        mem_out = 0;
        CHECK(ul_init(&lops) == 1 && !ul_leaving());
        last_app = ap[0];
        last_end = end;
        CHECK(ul_apps_back(&r) == 1 && app_same(&app[r], &last_app) && !strcmp(lops.title(0), "Apps"));
        ui_shell_lib_row(&sh, r);
        draw();
        CHECK(lops.help(0, r, t) && !!strstr(t[0], "had to be stopped") == (end == APPS_END_CRASHED) &&
              !!strstr(t[0], "couldn't be started") == (end == APPS_END_NOT_STARTED));
        CHECK(ul_apps_back(&r) == 0);            /* (said once) */
        key(UI_KEY_B);
        CHECK(SEL() == 6 && mem_out == 0);
    }
    for (int crash = 0; crash < 2; crash++) {    /* what counts is how it ended, not the number: 121 is the VM's reason or the app's own */
        CHECK(ul_init(&lops) == 1);
        last_app = ap[0];
        last_app.how = crash ? APP_ITEM_VM : APP_ITEM_CONFINED;
        last_end = crash ? APPS_END_CRASHED : APPS_END_LEFT;
        last_code = 121;
        CHECK(ul_apps_back(&r) == 1 && lops.help(0, r, t) == 1 && !!strstr(t[0], "had to be stopped") == crash);
        ui_shell_lib_row(&sh, r);
        draw();
        key(UI_KEY_B);
    }
    CHECK(ul_init(&lops) == 1);                  /* read, but its code didn't pass the check: said, without "copy it again" */
    last_app = ap[0];
    last_end = APPS_END_NOT_STARTED;
    last_code = APP_WHY_UNSAFE;
    CHECK(ul_apps_back(&r) == 1 && lops.help(0, r, t) == 1 && strstr(t[0], "safety") && strstr(t[1], "check") && !strstr(t[1], "again"));
    ui_shell_lib_row(&sh, r);
    draw();
    key(UI_KEY_B);
    last_code = 0;
    for (int i = 0; i < (int)APPS_MAX; i++) {    /* as many as fit, and the wheel through all */
        ap[i] = (struct app_item){ .cluster = 100u + (unsigned)i, .size = 2000 };
        snprintf(ap[i].name, sizeof ap[i].name, "App %d", (i * 37) % 64);
    }
    ap_n = APPS_MAX;
    key(UI_KEY_A);
    for (int i = 0; i < 70; i++) key(UI_KEY_DOWN);
    CHECK(lops.count(0) == 64 && SEL() == 6);
    for (int i = 0; i < 20; i++) key(UI_KEY_DOWN);
    int top1 = sh.first[UI_SCR_LIB];             /* beside a list further down, and back: it stands as it did */
    key(UI_KEY_LEFT);
    CHECK(lops.side(0, 26, 0, &nm) == 2 && lops.count(0) == 6 && SEL() == 0);
    key(UI_KEY_B);
    CHECK(SEL() == 26 && sh.first[UI_SCR_LIB] == top1);
    key(UI_KEY_B);
    for (int i = 0; i < 3; i++) {                /* not all of them: a last row says so and why, and nothing opens there */
        ap_left = i == 0 ? 3 : 0;
        ap_unread = i == 0 ? 0 : 1;
        ap_n = i == 2 ? 0 : APPS_MAX;
        key(UI_KEY_A);
        if (i == 2) {
            CHECK(lops.count(0) == 0 && lops.msg(0, t) == 1 && !strcmp(t[0], "No apps found.") && !strcmp(t[1], "Not all files could be read."));
        } else {
            CHECK(lops.count(0) == 65);
            key(UI_KEY_UP);
            row(64, &it, l, v);
            CHECK(SEL() == 64 && !(it.enabled & 1u) && !strcmp(l, "Some may be missing") && lops.help(0, 64, t) == 1 &&
                  !strcmp(t[0], i ? "Not all files could be read." : "The list ends after 64 apps."));
            draw();
            opened = (struct app_item){ 0 };
            key(UI_KEY_A);
            CHECK(!ul_leaving() && !opened.cluster);
            srv.vol[0].c_lists++; srv.c_state++; /* (read anew while that row is selected: the card has changed) */
            news();
            CHECK(lops.count(0) == 65);
        }
        key(UI_KEY_B);
    }
    ap_unread = ap_left = 0;
    ap_n = APPS_MAX;
    ul_apps(0);
    ui_shell_lib_row(&sh, 0);
    CHECK(lops.count(0) == 7);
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
    CHECK(sh.scr == UI_SCR_LIB && !strcmp(lops.title(0), "Home") && lops.count(0) == 7);     /* it is the home */
    CHECK(is(0, "Artists") && is(4, "Playlists") && is(5, "Folders") && is(6, "Settings"));
    row(4, &it, l, v);
    CHECK(!strcmp(v, "3"));                      /* (the favourites among them) */
    ul_no_favs(1);                               /* (an image without favourites) */
    row(4, &it, l, v);
    CHECK(lops.count(0) == 7 && !strcmp(v, "2"));
    ul_no_favs(0);
    srv.c_favs = 0; srv.vol[0].playlists = 0; srv.c_state++;   /* (a service without favourites, a card without playlists) */
    news();
    CHECK(lops.count(0) == 6 && is(4, "Folders"));
    srv.c_favs = 3; srv.vol[0].playlists = 2; srv.c_state++;
    news();
    CHECK(lops.count(0) == 7);
    row(2, &it, l, v);
    CHECK(!strcmp(l, "Songs") && !strcmp(v, "900"));
    srv.vol[0].left_out = 312; srv.c_state++;    /* (songs that didn't fit in the lists: Folders says how many) */
    news();
    row(5, &it, l, v);
    CHECK(!strcmp(v, "312 more"));
    srv.vol[0].left_out = 0; srv.c_state++;
    news();

    /* home and the song: the same key, there and back; Back at home does nothing */
    key(UI_KEY_FN);
    CHECK(sh.scr == UI_SCR_NOW);
    key(UI_KEY_FN);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 0);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 0 && lops.count(0) == 7);
    now.playing = -1;                            /* (nothing loaded: there is no song to go to) */
    sh.dirty = UI_DIRTY_ALL;
    key(UI_KEY_FN);
    CHECK(sh.scr == UI_SCR_LIB);
    now.playing = 1;
    sh.dirty = UI_DIRTY_ALL;
    /* Settings and Folders, and back to their rows; the row for reading again */
    key(UI_KEY_UP);
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_SETTINGS);
    updates = 0;
    for (int i = 0; i < 40 && ui_shell_setting_at(&sh, sh.sel[UI_SCR_SETTINGS]) != UI_SET_READ; i++) key(UI_KEY_DOWN);
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!v[0]);
    key(UI_KEY_LEFT);
    CHECK(!updates);
    key(UI_KEY_A);
    CHECK(updates == 1);
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!strcmp(v, "Starting"));
    key(UI_KEY_A);
    CHECK(updates == 1);
    srv.vol[0].busy = LIB_B_CABLE; srv.c_state++;    /* a computer is connected: it waits for that, and says so */
    news();
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!strcmp(v, "When unplugged"));
    srv.vol[0].busy = LIB_B_WORKING; srv.vol[0].read = srv.vol[0].to_read = 0; srv.c_state++;
    news();
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!strcmp(v, "Looking"));                /* (no bare "0") */
    srv.vol[0].busy = LIB_B_WORKING; srv.vol[0].read = 12; srv.vol[0].to_read = 900; srv.c_state++;
    news();
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!strcmp(v, "12 of 900") && ul_reading(1) && !ul_reading(0));
    srv.vol[0].busy = LIB_B_PAUSE; srv.c_state++;
    news();
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!strcmp(v, "When paused"));
    srv.vol[0].busy = LIB_B_NO; srv.vol[0].problem = LIB_P_ROOM; srv.c_state++;
    news();
    ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
    CHECK(!strcmp(v, "Storage full"));
    srv.vol[0].problem = 0; srv.c_state++;
    news();
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 6);
    key(UI_KEY_UP);
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_FOLDERS);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 5);
    key(UI_KEY_DOWN); key(UI_KEY_DOWN);
    CHECK(SEL() == 0);

    /* artists: every row right wherever the list is, up and down, wrapped and by letters */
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
    CHECK(calls <= 60);                          /* (a move reads at most one page) */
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
    CHECK(ul_song_row(3, 42) == 4 && !ul_song_row(4, 42) && !ul_song_row(3, 12));    /* its row, only when it plays there */
    key(UI_KEY_B);
    CHECK(SEL() == 0 && lops.count(0) == 4 && !ul_song_row(1, 3));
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
    CHECK(SEL() == 0);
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
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 3);

    /* deep in the lists: home, at the row they were opened from */
    key(UI_KEY_A); key(UI_KEY_A);
    CHECK(lops.count(0) == 26);
    key(UI_KEY_FN);
    CHECK(sh.scr == UI_SCR_LIB && !strcmp(lops.title(0), "Home") && SEL() == 3);

    /* the playlists: Favourites first; none yet: says so, and OK does nothing */
    key(UI_KEY_DOWN); key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Playlists") && lops.count(0) == 3);
    row(0, &it, l, v);
    CHECK(!strcmp(l, "Favourites") && !strcmp(v, "24"));
    row(1, &it, l, v);
    CHECK(!strcmp(l, "Name 0"));
    key(UI_KEY_DOWN); key(UI_KEY_A);
    CHECK(!strcmp(lops.title(0), "Name 0") && top()->l.list == LIB_L_PLAYLIST_SONGS && top()->l.a == 1000);
    key(UI_KEY_B);
    CHECK(SEL() == 1);
    srv.vol[0].playlists = 0; srv.vol[0].c_lists++; srv.favs = 0; srv.c_favs++; srv.c_state++;
    news();
    CHECK(lops.count(0) == 1 && SEL() == 0);
    calls = 0;
    key(UI_KEY_A);
    CHECK(calls <= 2 && lops.count(0) == 0 && !strcmp(lops.title(0), "Favourites") && !strcmp(lops.empty(0), "No favourites yet"));
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_LIB && plays == 2);

    /* the card goes: the favourites, both volumes', stay open; behind them the home says why */
    srv.vol[0].state = LIB_ST_NONE; srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(!strcmp(lops.title(0), "Favourites"));
    key(UI_KEY_FN);
    CHECK(lops.msg(0, t) && !strcmp(t[0], "No card.") && lops.count(0) == 2 && is(0, "Folders") && is(1, "Settings"));
    srv.vol[1].state = LIB_ST_EMPTY; srv.c_state++;          /* (it's the card that is missed) */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "No card."));
    /* a card is in all the same: nothing said against it while that isn't sure, then what is the matter */
    {
        static const struct { uint8_t p; const char *t[3], *val; } w[] = {
            { LIB_P_NONE, { "One moment", "", 0 }, "One moment" },
            { LIB_P_SILENT, { "The card doesn't answer.", "Take it out and back in.", 0 }, "No answer" },
            { LIB_P_UNKNOWN, { "Can't read this card.", "Damaged or from another device.", "Nothing on it was changed." }, "Can't read" },
        };
        srv.vol[0].on_card = 1;
        for (unsigned q = 0; q < sizeof w / sizeof w[0]; q++) {
            char val[24] = "";
            srv.vol[0].problem = w[q].p; srv.c_state++;
            news();
            CHECK(lops.msg(0, t) && lops.count(0) == 2 && is(0, "Folders") && is(1, "Settings"));
            for (int i = 0; i < 3; i++) {
                CHECK(!t[i] == !w[q].t[i] && (!t[i] || !strcmp(t[i], w[q].t[i])));
                CHECK(!t[i] || ui_text_width(sh.u.ty->caption, t[i]) <= W - 2 * 16);
            }
            CHECK(!lops.again(0, 0, val, sizeof val) && !strcmp(val, w[q].val));
        }
        srv.vol[0].on_card = 0; srv.vol[0].problem = 0; srv.c_state++;
        news();
        CHECK(lops.msg(0, t) && !strcmp(t[0], "No card."));
    }
    srv.vol[1].state = LIB_ST_NONE; srv.c_state++;
    srv.vol[0].state = LIB_ST_EMPTY;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "No music on this card."));
    srv.vol[0].state = LIB_ST_READY; srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(!lops.msg(0, t) && SEL() == 0 && lops.count(0) == 7);

    /* a list open when the card goes: home, and why; read again: its progress */
    key(UI_KEY_A);
    srv.vol[0].state = LIB_ST_NONE; srv.vol[0].c_lists++; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && SEL() == 0 && lops.done(0) == -1);
    key(UI_KEY_DOWN); key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_SETTINGS);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_LIB && SEL() == 1);
    key(UI_KEY_UP);
    srv.vol[0].state = LIB_ST_USB; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[1], "Unplug the cable to read your music.") && ui_text_width(sh.u.ty->caption, t[1]) <= W - 2 * 16);
    srv.vol[0].state = LIB_ST_FIRST; srv.vol[0].read = srv.vol[0].to_read = 0; srv.c_state++;
    news();
    CHECK(ul_reading(0) && lops.msg(0, t) && !strcmp(t[0], "Looking for your music") && lops.done(0) == -1);
    CHECK(ui_text_width(sh.u.ty->caption, t[1]) <= W - 2 * 16);
    srv.vol[0].read = 214;                       /* counted while the folders are looked through (B-15) */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Looking for your music") && !strcmp(t[1], "214 songs found") && lops.done(0) == -1);
    srv.vol[0].read = 1240; srv.vol[0].to_read = 5204;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Reading your music") && !strcmp(t[1], "1,240 of 5,204 songs") && lops.done(0) == 238);
    srv.vol[0].read = 1300;                      /* (without an event) */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[1], "1,300 of 5,204 songs"));
    srv.vol[0].read = 5204;                      /* all read: what takes the time now is the sorting */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Sorting your music") && !strcmp(t[1], "5,204 songs") && lops.done(0) == 1000);
    srv.vol[0].read = 1300;
    srv.vol[0].busy = LIB_B_PAUSE; srv.c_state++;   /* the music plays on: the count stands still, and why */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Waiting for a pause") && !strcmp(t[1], "1,300 of 5,204 songs"));
    srv.vol[0].busy = LIB_B_NO;
    srv.vol[0].state = LIB_ST_FAILED; srv.vol[0].problem = LIB_P_ROOM; srv.vol[0].need_mb = 9; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "No room for your lists.") && !strcmp(t[1], "They need 9 MB inside the player."));
    CHECK(lops.count(0) == 3 && is(1, "Try again") && SEL() == 0);
    updates = 0;
    key(UI_KEY_DOWN); key(UI_KEY_A);
    CHECK(updates == 1 && sh.scr == UI_SCR_LIB);
    CHECK(lops.msg(0, t) == 1 && !strcmp(t[0], "Looking for your music") && lops.count(0) == 2);   /* (at once, before the service begins) */
    srv.c_state++;                               /* it failed again */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "No room for your lists.") && lops.count(0) == 3);
    for (unsigned q = 0; q <= 2 * LIB_P_READ + 1; q++) {      /* (each about the player's storage, then about the card) */
        srv.vol[0].problem = (uint8_t)(q / 2); srv.vol[0].on_card = q & 1; srv.vol[0].need_mb = 9999; srv.c_state++;
        news();
        CHECK(lops.msg(0, t) && t[0][0] && ui_text_width(sh.u.ty->label, t[0]) <= W - 2 * 16);
        CHECK((q & 1) || !strcmp(t[0], q == 2 * LIB_P_ROOM ? "No room for your lists." : q == 2 * LIB_P_PIECES ? "No room in one piece." : "Your lists can't be saved."));
        CHECK(ui_text_width(sh.u.ty->caption, t[1]) <= W - 2 * 16);
        CHECK(lops.count(0) == (q / 2 == LIB_P_HOME || q / 2 == LIB_P_DAMAGED || q == 2 * LIB_P_EJECT ? 2 : 3)); /* (trying again wouldn't help: no "Try again") */
        CHECK(!(q & 1) || q / 2 == LIB_P_HOME || !strstr(t[1], "player"));
        CHECK((q & 1) || (!strstr(t[0], "omputer") && !strstr(t[1], "omputer")));    /* (it can't repair the player's) */
    }
    CHECK(!strcmp(t[0], "Can't read this card.") && !strcmp(t[1], "Take it out and back in.") && is(1, "Try again"));
    srv.vol[0].problem = LIB_P_DAMAGED; srv.c_state++;
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Damaged folders found.") && !strcmp(t[1], "Repair the card on a computer."));
    srv.vol[0].problem = 200; srv.c_state++;     /* a reason this page doesn't know */
    news();
    CHECK(lops.msg(0, t) && !strcmp(t[0], "Your lists can't be saved.") && !t[1][0]);
    srv.vol[0].on_card = 0;
    srv.vol[0].state = LIB_ST_READY; srv.vol[0].problem = 0; srv.vol[0].c_lists++; srv.c_state++;
    news();
    key(UI_KEY_A);
    CHECK(sh.scr == UI_SCR_LIB && lops.count(0) == 306 && !lops.msg(0, t));
    key(UI_KEY_B);
    for (unsigned q = 0; q <= LIB_P_READ; q++) {  /* a later reading failed: the old lists stay, Settings says so */
        srv.vol[0].problem = (uint8_t)q; srv.c_state++;
        news();
        ui_shell_setting_value(&sh, UI_SET_READ, v, sizeof v);
        CHECK(lops.count(0) == 7 && !lops.msg(0, t));
        CHECK(!strcmp(v, q == LIB_P_NONE || q == LIB_P_LEFT_OUT ? "" : q <= LIB_P_PIECES ? "Storage full" : "Failed"));
    }
    srv.vol[0].problem = LIB_P_NONE; srv.c_state++;
    news();
    /* more songs than 16 bits count: the numbers, a list opened from far down, the way back to its row, and after a change */
    big = 470000;
    srv.vol[0].songs = big; srv.vol[0].left_out = 70001; srv.vol[0].c_lists++; srv.c_state++;
    news();
    row(2, &it, l, v);
    CHECK(!strcmp(l, "Songs") && !strcmp(v, "470,000"));
    row(5, &it, l, v);
    CHECK(!strcmp(l, "Folders") && !strcmp(v, "70,001 more"));
    sh.sel[UI_SCR_LIB] = 1;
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
    find_run();
    apps_run();
    sops.lib = 0;                                /* an image without the library: the menu is its home */
    ui_shell_init(&sh, &ca, inset, 62, &p, &sops, &now);
    ui_scene_init(&sc, &cost);
    draw();
    CHECK(sh.scr == UI_SCR_MENU);
    sh.sel[UI_SCR_MENU] = 2;                     /* (its Library leads nowhere) */
    sh.dirty = UI_DIRTY_ALL;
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
    if (fails) return 1;
    fprintf(stderr, "ok library screens\n");
    return 0;
}
