/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's Bluetooth page (products/ap30-player/ui/ui_bt.c) in the shell and the look, on the host, over a made-up system
 * page: what each state shows and what OK asks for; that the selected row stays with what it stands for while devices
 * come; the way in from the song's options and back; then random states and keys, where a screen drawn in parts must be the
 * same as one drawn whole.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui_bt.h"
#include "munix/svc_bt.h"
#include "munix/svc_settings.h"
#include "munix/ui_look_scene.h"
#include "munix/ui_shell_view.h"

#define W 296
#define H 240
static int fails, checks;
#define CHECK(x) do { checks++; if (!(x) && fails++ < 20) printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } while (0)

/* ---- the system ---- */
static struct bts_status pg;
static uint32_t asked, arg;                      /* the last request */
static int kept = -1;                            /* SETK_BT_AUTO, -1: never set */
int32_t app_req(uint32_t cap, sys_msg *m)
{
    uint32_t what = m->w[0];
    if (cap == APP_CAP_SETTINGS) {
        CHECK(m->w[1] == SETK_BT_AUTO);
        uint8_t *v = (uint8_t *)(uintptr_t)m->w[2];
        if (what == SET_PUT) { CHECK(m->w[3] == 1); kept = *v; }
        else { m->w[1] = kept >= 0; if (kept >= 0) *v = (uint8_t)kept; }
        return APP_OK;
    }
    if (what == BTS_STATUS) {
        m->w[1] = (uint32_t)(uintptr_t)&pg;
        m->w[2] = sizeof pg;
        m->w[3] = BTS_STATUS_VERSION;
        return APP_OK;
    }
    asked = what;
    arg = m->w[1];
    return APP_OK;
}
int app_page_read(const volatile void *page, void *out, uint32_t size) { memcpy(out, (const void *)page, size); return 1; }

/* ---- the player ---- */
static uint16_t px[W * H], whole[W * H];
static struct ui_canvas c, cw;
static struct ui_scene s, f;
static struct ui_shell sh;
static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;
static uint32_t ms = 1000;
static struct ui_now now = { .title = "Paper Boats", .artist = "The Lanterns", .next = "Low Water", .album = "Paper Boats", .track = 3,
                             .tracks = 12, .elapsed = 72, .length = 200, .playing = 1, .battery = 69, .volume = UI_VOL_ON | 41,
                             .format = "FLAC 44.1 / 16" };
static int f_n(void *x) { (void)x; return 3; }
static void f_item(void *x, int i, struct ui_item *it, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)x; (void)it; (void)vs;
    snprintf(l, ls, "Folder %d", i);
    v[0] = 0;
}
static int track(void *x, int row, int go) { (void)x; (void)go; return row != UI_TRK_REPEAT; }
static const struct ui_shell_ops ops = { .folder_count = f_n, .folder_item = f_item, .track = track, .bt = &bt_page_ops };

static struct ui_shell_view view;
static void draw(void)                           /* in parts, and whole beside it */
{
    struct ui_shell b = sh;
    int d = sh.dirty != 0;
    if (!d) return;
    (void)ui_shell_view(&b, &view);
    b = sh;
    (void)ui_shell_draw_scene(&sh, &s);
    CHECK(!s.overflow);
    b.c = b.u.c = &cw;
    b.dirty = UI_DIRTY_ALL;
    memset(whole, 0x55, sizeof whole);
    ui_scene_init(&f, &cost);
    (void)ui_shell_draw_scene(&b, &f);
    CHECK(!memcmp(px, whole, sizeof px));
}
static void news(void)                           /* as the app does */
{
    int open = sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_BT, row = sh.sel[UI_SCR_SETTINGS];
    if (bt_news(&row)) {
        now.out = bt_out();
        sh.soon = (uint8_t)bt_soon();
        now.note[0] = 0;
        (void)bt_lost(now.note);
        for (int i = 1; i < 3 && now.note[0]; i++) CHECK(ui_text_width(sh.u.ty->caption, now.note[i]) <= W - 2 * LK_EDGE);     /* said whole */
        ui_shell_event(&sh, UI_EV_STATE, 0, ms);
        if (open) ui_shell_page_row(&sh, row);
    }
    draw();
}
static void key(unsigned k)
{
    ms += 300;
    asked = arg = 0;
    ui_shell_key(&sh, k, 1u, ms);
    ui_shell_key(&sh, k, 4u, ms + 50u);
    draw();
}
static void state(unsigned st, unsigned fail) { pg.state = (uint8_t)st; pg.fail = (uint8_t)fail; pg.c_state++; news(); }
static void add(unsigned id, const char *name, unsigned fl)
{
    struct bts_row *r = &pg.row[pg.n++];
    memset(r, 0, sizeof *r);
    r->id = (uint8_t)id;
    r->flags = (uint8_t)fl;
    snprintf(r->name, sizeof r->name, "%s", name);
    pg.c_rows++;
    news();
}
/* the selected row: its name, its value, what OK is called; and the first line under the list */
static int is(const char *name, const char *val, const char *act, const char *help)
{
    const struct ui_item *it = &view.it[view.sel - view.first];
    int ok = !strcmp(it->label, name) && !strcmp(it->value ? it->value : "", val) &&
             !strcmp(view.page_act ? view.page_act : "", act) && !strncmp(view.page_help[0], help, strlen(help));
    if (!ok) printf("  shown: %s | %s | %s | %s\n", it->label, it->value ? it->value : "", view.page_act ? view.page_act : "", view.page_help[0]);
    return ok;
}
static void start(int th)
{
    struct ui_prefs p;
    ui_prefs_defaults(&p);
    p.theme = ui_themes[th].id;
    ui_canvas_rows(&c, px, W, H, W);
    ui_canvas_rows(&cw, whole, W, H, W);
    memset(&pg, 0, sizeof pg);
    now.out = 0;
    now.note[0] = 0;
    CHECK(bt_init());
    ui_shell_init(&sh, &c, 0, 0, &p, &ops, &now);
    ui_scene_init(&s, &cost);
    sh.dirty = UI_DIRTY_ALL;
    draw();
}

static void states(void)
{
    sh.scr = UI_SCR_SETTINGS;
    sh.dirty = UI_DIRTY_ALL;
    draw();
    key(UI_KEY_DOWN);
    CHECK(!strcmp(view.it[1].label, "Bluetooth"));
    key(UI_KEY_A);                               /* the page at once, no list with one row before it */
    CHECK(view.page && !strcmp(view.title, "Bluetooth") && view.total == 1 && is("Bluetooth", "Off", "CHANGE", "Play on"));
    key(UI_KEY_A);
    CHECK(asked == BTS_POWER && arg == 1);
    state(BTS_STARTING, 0);
    CHECK(view.total == 1 && is("Bluetooth", "One moment", "", "Play on"));
    key(UI_KEY_A);
    CHECK(!asked);
    state(BTS_OFF, BTS_F_SILENT);
    CHECK(is("Bluetooth", "Off", "CHANGE", "It didn't start."));
    state(BTS_SEARCHING, 0);
    CHECK(view.total == 3 && is("Bluetooth", "On", "CHANGE", "Set your device"));
    key(UI_KEY_DOWN);
    CHECK(is("Looking for devices", "", "", "Set your device"));
    key(UI_KEY_A);
    CHECK(!asked);
    add(7, "Bay Speaker", BTR_FOUND);            /* above the selected row: it stays with the search */
    CHECK(view.total == 4 && is("Looking for devices", "", "", "Set your device"));
    add(9, "", BTR_FOUND);
    CHECK(is("Looking for devices", "", "", "Set your device"));
    pg.searched = 1;
    state(BTS_IDLE, 0);
    CHECK(is("Look for more", "", "START", "Set your device"));
    key(UI_KEY_A);
    CHECK(asked == BTS_SEARCH && arg == 1);
    key(UI_KEY_UP);
    CHECK(is("Unnamed device", "", "USE", "Your music goes"));
    key(UI_KEY_UP);
    key(UI_KEY_A);
    CHECK(asked == BTS_USE && arg == 7);
    pg.row[0].flags |= BTR_IN_USE | BTR_KNOWN;
    state(BTS_CONNECTING, 0);
    CHECK(is("Bay Speaker", "Connecting", "", "Your music goes"));
    key(UI_KEY_A);
    CHECK(!asked);
    key(UI_KEY_DOWN);                            /* another one meanwhile: it can be had */
    CHECK(is("Unnamed device", "", "USE", ""));
    key(UI_KEY_A);
    CHECK(asked == BTS_USE && arg == 9);
    key(UI_KEY_UP);
    pg.row[0].flags &= (uint8_t)~BTR_IN_USE;
    pg.fail_id = 7;
    state(BTS_IDLE, BTS_F_CONNECT);
    CHECK(is("Bay Speaker", "No answer", "USE", "Is it on"));
    pg.fail_id = 0;
    pg.row[0].flags |= BTR_IN_USE;
    state(BTS_CONNECTED, 0);
    CHECK(!now.out && is("Bay Speaker", "Connected", "USE", "Your music goes"));      /* (not heard there yet) */
    pg.heard = 1;
    state(BTS_CONNECTED, 0);
    CHECK(is("Bay Speaker", "Connected", "OPEN", "Your music plays") && now.out && !strcmp(now.out, "Bay Speaker"));
    key(UI_KEY_DOWN); key(UI_KEY_DOWN);
    CHECK(is("Look for more", "", "START", "This disconnects Bay Speaker."));
    key(UI_KEY_UP); key(UI_KEY_UP);
    key(UI_KEY_A);                               /* the device's own page */
    CHECK(!asked && view.total == 2 && !strcmp(view.title, "Bay Speaker") && is("Disconnect", "", "START", "The music pauses."));
    key(UI_KEY_B);
    CHECK(view.total == 5 && is("Bay Speaker", "Connected", "OPEN", ""));
    key(UI_KEY_A); key(UI_KEY_DOWN);
    CHECK(is("Forget this device", "", "START", "To use it again"));
    key(UI_KEY_A);
    CHECK(asked == BTS_FORGET && arg == 7 && view.total == 5);
    state(BTS_LEAVING, 0);                       /* slow to end: its row says so */
    CHECK(is("Bay Speaker", "One moment", "", ""));
    state(BTS_CONNECTED, 0);
    CHECK(is("Bay Speaker", "Connected", "OPEN", ""));
    key(UI_KEY_DOWN);
    key(UI_KEY_A);
    CHECK(asked == BTS_USE && arg == 9);
    pg.heard = 0;
    state(BTS_CONNECTED, 0);                     /* (the sound goes first) */
    state(BTS_LEAVING, 0);                       /* the other one waits for that */
    CHECK(is("Unnamed device", "Connecting", "", ""));
    pg.heard = 1;
    state(BTS_CONNECTED, 0);
    key(UI_KEY_DOWN);
    key(UI_KEY_A);
    CHECK(asked == BTS_SEARCH);
    state(BTS_LEAVING, 0);
    CHECK(is("Look for more", "One moment", "", ""));
    state(BTS_CONNECTED, 0);
    key(UI_KEY_UP); key(UI_KEY_UP);
    key(UI_KEY_A);                               /* (not answered yet: still connected) */
    key(UI_KEY_A);
    CHECK(asked == BTS_DISCONNECT && arg == 7);
    key(UI_KEY_A);
    CHECK(view.total == 2);
    pg.heard = 0;                                /* it goes while its page is open: back in the list, on its row */
    pg.row[0].flags &= (uint8_t)~BTR_IN_USE;
    pg.fail_id = 7;
    state(BTS_IDLE, BTS_F_LOST);
    CHECK(view.total == 5 && is("Bay Speaker", "", "USE", "") && !now.out);
    pg.row[0].flags |= BTR_IN_USE;               /* it connected by itself: silent until it is chosen */
    state(BTS_CONNECTED, BTS_F_LOST);
    CHECK(is("Bay Speaker", "Connected", "USE", "Your music goes") && !now.out);
    key(UI_KEY_DOWN); key(UI_KEY_DOWN);
    CHECK(is("Look for more", "", "START", "This disconnects Bay Speaker.") && !view.page_help[1][0]);
    key(UI_KEY_UP); key(UI_KEY_UP);
    for (int i = 0; i < 2; i++) {                /* (twice does no harm) */
        key(UI_KEY_A);
        CHECK(asked == BTS_USE && arg == 7 && view.total == 5);
    }
    state(BTS_CONNECTED, BTS_F_LOST);
    CHECK(is("Bay Speaker", "One moment", "USE", ""));
    pg.heard = 1;
    state(BTS_CONNECTED, 0);
    CHECK(is("Bay Speaker", "Connected", "OPEN", "Your music plays") && now.out);
    pg.heard = 0;                                /* and by cable again, still connected: no longer on its way */
    state(BTS_CONNECTED, 0);
    CHECK(is("Bay Speaker", "Connected", "USE", "Your music goes"));
    pg.row[0].flags &= (uint8_t)~BTR_IN_USE;
    pg.fail_id = 7;
    state(BTS_IDLE, BTS_F_LOST);
    CHECK(now.note[0] && !strcmp(now.note[1], "Bay Speaker: off or too far."));
    strcpy(pg.row[0].name, "A Speaker With A Very Long Name");
    pg.c_rows++;
    news();
    CHECK(!strcmp(now.note[1], "Your device: off or too far."));
    state(BTS_RESTING, 0);
    CHECK(!now.note[0]);
    for (int i = 0; i < 3; i++) key(UI_KEY_DOWN);
    CHECK(is("Connect by itself", "On", "CHANGE", "After switching on"));
    key(UI_KEY_A);
    CHECK(!kept && is("Connect by itself", "Off", "CHANGE", ""));
    key(UI_KEY_DOWN);
    CHECK(is("Bluetooth", "On, resting", "CHANGE", "Nothing was connected"));
    key(UI_KEY_A);
    CHECK(asked == BTS_POWER && arg == 0);
    pg.n = 0; pg.c_rows++;
    state(BTS_IDLE, 0);
    key(UI_KEY_DOWN);
    CHECK(is("Look for devices", "None found", "START", "Is your device"));
    state(BTS_IDLE, BTS_F_SEARCH);
    CHECK(is("Look for devices", "", "START", "It couldn't look"));
    state(BTS_OFF, 0);                           /* the rows are gone: the switch is selected */
    CHECK(view.total == 1 && is("Bluetooth", "Off", "CHANGE", ""));
    key(UI_KEY_B);
    CHECK(!view.page && !strcmp(view.title, "Settings") && !strcmp(view.it[view.sel].label, "Bluetooth"));
}
/* from the song: its options, the page, and back the same way */
static void from_song(void)
{
    sh.scr = UI_SCR_NOW;
    sh.dirty = UI_DIRTY_ALL;
    draw();
    key(UI_KEY_A);
    for (int i = 0; i < 3; i++) key(UI_KEY_DOWN);
    CHECK(!strcmp(view.it[3].label, "Play on") && !strcmp(view.it[3].value, "Cable"));
    key(UI_KEY_A);
    CHECK(view.page);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_TRACK && view.sel == 3);
    key(UI_KEY_B);
    CHECK(sh.scr == UI_SCR_NOW);
    /* paused, and about to go on by itself: the head says so, nothing else changes */
    static uint16_t was[W * H];
    now.playing = 0;
    sh.dirty = UI_DIRTY_ALL;
    draw();
    memcpy(was, px, sizeof was);
    pg.soon = 1;
    state(pg.state, 0);
    CHECK(memcmp(was, px, LK_BAND * W * sizeof *px) && !memcmp(was + LK_BAND * W, px + LK_BAND * W, (H - LK_BAND) * W * sizeof *px));
    pg.soon = 0;
    state(pg.state, 0);
    CHECK(!memcmp(was, px, sizeof was));
    now.playing = 1;                             /* (it plays: the mark says nothing any more) */
    sh.dirty = UI_DIRTY_ALL;
    draw();
    memcpy(was, px, sizeof was);
    pg.soon = 1;
    state(pg.state, 0);
    CHECK(!memcmp(was, px, sizeof was));
    pg.soon = 0;
    state(pg.state, 0);
}
static void chance(void)
{
    static const char *const names[6] = { "My headphones", "KITCHEN RADIO1", "Bay Speaker", "", "AB-1234XY5", "A Speaker With A Very Long Name" };
    for (int i = 0; i < 4000 && fails < 10; i++) {
        if (rand() % 3) {
            unsigned k = 1u + (unsigned)rand() % UI_KEYS;
            key(k);
            if (asked) CHECK(pg.state != BTS_STARTING && pg.state != BTS_LEAVING);
        } else {
            unsigned st = (unsigned)rand() % 8u;
            if (rand() % 3 == 0) {
                pg.n = (uint8_t)(rand() % (int)(BT_ROWS_MAX + 1u));
                for (int r = 0; r < pg.n; r++) { pg.row[r].id = (uint8_t)(1 + r + rand() % 2 * 100); strcpy(pg.row[r].name, names[rand() % 6]); }
                pg.c_rows++;
            }
            for (int r = 0; r < pg.n; r++) pg.row[r].flags = BTR_FOUND;
            if (pg.n && (st == BTS_CONNECTED || st == BTS_CONNECTING)) pg.row[rand() % pg.n].flags |= BTR_IN_USE;
            pg.heard = st == BTS_CONNECTED;
            pg.searched = rand() % 2;
            pg.soon = rand() % 4 == 0;
            pg.fail_id = pg.n ? pg.row[rand() % pg.n].id : 0;
            state(st, (unsigned)rand() % 5u);
        }
        if (view.page) CHECK(view.sel >= 0 && view.sel < view.total && view.page_help[0] && view.page_help[1]);
        if (rand() % 40 == 0) { sh.scr = rand() % 2 ? UI_SCR_SETTINGS : UI_SCR_NOW; ui_shell_event(&sh, UI_EV_VOLUME, 0, ms); draw(); }
    }
}

int main(void)
{
    srand(5);
    for (unsigned t = 0; t < ui_tab->nthemes; t++) {
        kept = -1;
        start((int)t);
        states();
        from_song();
        chance();
    }
    if (fails) printf("%d of %d FAILED\n", fails, checks);
    else printf("ok %d checks\n", checks);
    return fails != 0;
}
