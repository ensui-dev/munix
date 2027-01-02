/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's ui/shell on the host (tools/tests/test_ui_shell_host.py): navigation through scripted events over a fake folder
 * tree, the settings screen through the settings service, each step drawn through the scene (ui_shell_draw_scene,
 * the UI app's way) and the screen compared with a full redraw of the same state (a clone of the shell drawing with
 * ui_shell_draw on a second canvas): they must be identical.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "munix/ui_shell.h"
#include "../../products/ap30-player/ui/ui_nowmsg.h"
#include "munix/ui_shell_settings.h"
#include "munix/ui_scene.h"
#include "munix/ui_theme_gen.h"

#define W 296
#define H 240
static uint16_t fa[W * H], fb[W * H];
static uint8_t inset[62];
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* the last rows' places: reading the card again is only there with a library, the covers' shades in the player's look */
#define AT_ABOUT (UI_SET_ABOUT - 2)
#define AT_POWER (UI_SET_POWER - 2)
/* a fake library: the root has 3 folders, each folder 20 tracks */
static int root_n = 3, depth, folder, played = -1, plays, skips, vol;
static const char *ftitle(void *c) { (void)c; return depth ? "Ambient" : "MUSIC"; }
static int fcount(void *c) { (void)c; return depth ? 20 : root_n; }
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
static int fopen_(void *c, int i) { (void)c; if (!depth) { depth = 1; folder = i; return 1; } played = i; return 2; }
static int fup(void *c) { (void)c; if (depth) { depth = 0; return 1 + folder; } return 0; }
static struct ui_now now;
static void pp(void *c) { (void)c; plays++; now.playing ^= 1; }
static int stays, stay_can;
static int stay(void *c) { (void)c; stays++; return stay_can; }
static void skip(void *c, int d) { (void)c; skips += d; }
static void volume(void *c, int d) { (void)c; vol += d; }
static unsigned acts, last_act;
static void act(void *c, unsigned a) { (void)c; acts++; last_act = a; }
static void prefs_keep(void *c, const struct ui_prefs *p);
static int about(void *c, int i, char *l, unsigned ls, char *v, unsigned vs)
{
    (void)c;
    if (i < 0 || i > 2) return 0;
    if (ls) snprintf(l, ls, "Row %d", i);
    if (vs) snprintf(v, vs, "%d", 10 * i);
    return 1;
}
static int offs;
static void off(void *c) { (void)c; offs++; }
static uint32_t hdb(uint32_t l) { return 2u * (100u - l) + 1u; }   /* (any table: the shell only shows it) */
static int rep, shown, can_show = 1;             /* the track menu's owner (B-8): the track is row 12 of folder 2 */
static int fav = -1, fav_why;                    /* no favourites at first: the row is not there */
static int track(void *c, int row, int go)
{
    (void)c;
    if (row == UI_TRK_FAV) {
        if (go && fav >= 0 && (!fav_why || fav_why == 4)) fav = !fav;
        return fav < 0 ? -1 : fav == 2 ? UI_FAV_NONE : fav | UI_FAV_WHY(fav_why);
    }
    if (row == UI_TRK_REPEAT) { if (go) rep = (rep + (go > 0 ? 1 : UI_REP_N - 1)) % UI_REP_N; return rep; }
    if (row != UI_TRK_SHOW || !can_show) return 0;
    if (go) { shown++; depth = 1; folder = 2; return 13; }
    return 1;
}
static int song_at;                              /* 1 + the playing song's row in the folder */
static int song_row(void *c, int lib) { (void)c; return lib ? 0 : song_at; }
static const struct ui_shell_ops ops = { 0, ftitle, fcount, fitem, fopen_, fup, pp, skip, volume, prefs_keep, about, 0, 0, off, hdb, act, track, 0, stay, song_row, 0, 0 };

/* settings: a RAM store */
static uint8_t disk[64 * 512];
static int rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; memcpy(b, disk + lba * 512u, n * 512u); return 0; }
static int wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; memcpy(disk + lba * 512u, b, n * 512u); return 0; }
static const struct cfg_io io = { 0, rd, wr };
static struct cfg_store st;
static struct settings set;
static void prefs_keep(void *c, const struct ui_prefs *p) { (void)c; ui_prefs_keep(&set, p, 0); }

static struct ui_canvas ca, cb;
static struct ui_shell sh;
static struct ui_scene scene;
static const struct ui_scene_cost cost = UI_SCENE_COST_AP30;

/* draw what the events left; then the same state drawn whole on the second canvas must give the same pixels */
static uint16_t before[W * H];

/* a cover that counts the scene's paints of it (a decode on the device; the full-redraw reference's don't count) */
static int covers;
static int cover_cb(void *ctx, struct ui *u, int x, int y, int sz)
{
    (void)ctx;
    if (u->c != &cb) covers++;
    ui_fill(u->c, x, y, x + sz - 1, y + sz - 1, 0x4a69);
    return 0;
}

static int step(void)
{
    memcpy(before, fa, sizeof fa);
    int kind = ui_shell_draw_scene(&sh, &scene);
    /* nothing outside the boxes the shell reports may have changed (the display sends only those) */
    int outside = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int in = 0;
            for (int k = 0; k < sh.ndrawn && !in; k++)
                in = x >= sh.drawn[k].x0 && x <= sh.drawn[k].x1 && y >= sh.drawn[k].y0 && y <= sh.drawn[k].y1;
            if (!in && fa[y * W + x] != before[y * W + x])
                outside++;
        }
    CHECK(outside == 0);
    if (outside)
        fprintf(stderr, "  %d pixels changed outside the reported boxes (screen %d, draw %d)\n", outside, sh.scr, kind);
    struct ui_shell ref = sh;
    ref.c = &cb;
    ref.u.c = &cb;
    ref.dirty = UI_DIRTY_ALL;
    ui_shell_draw(&ref);
    CHECK(memcmp(fa, fb, sizeof fa) == 0);
    if (memcmp(fa, fb, sizeof fa)) {
        for (int k = 0; k < W * H; k++)
            if (fa[k] != fb[k]) { fprintf(stderr, "  first difference at x %d y %d (screen %d, draw %d, theme %d, sel %d first %d, partial %u) %04x vs %04x\n", k % W, k / W, sh.scr, kind, set.v.theme, sh.sel[sh.scr], sh.first[sh.scr], sh.partial, fa[k], fb[k]); break; }
    }
    return kind;
}

static uint32_t clock_ms = 1000;                 /* each event 200 ms after the last: no wheel acceleration */
static void ev(enum ui_ev e, int arg) { clock_ms += 200; ui_shell_event(&sh, e, arg, clock_ms); }
/* the main menu's entry i by the keys its layout takes (retro: a list, Down; modern: 2 x 2 tiles, Right / Down,
   UI backlog L-4), each move drawn */
static void menu_go(int i)
{
    for (int k = 0; k < 4 && sh.sel[UI_SCR_MENU] != i; k++) {
        if (sh.u.t->retro) ev(UI_EV_DOWN, 0);
        else ev((sh.sel[UI_SCR_MENU] ^ i) & 1 ? UI_EV_RIGHT : UI_EV_DOWN, 0);
        step();
    }
    CHECK(sh.sel[UI_SCR_MENU] == i);
}

/* a song chosen, and the page that comes for it (ui_nowmsg.h; M-221) */
static void test_pick(void)
{
    static const struct {
        const char *what;
        struct { uint32_t hash, pos, text, skipped; uint16_t track; } was, is;
        int named;
        uint32_t after;
        int want;
    } t[] = {
        { "nothing yet",                    { 7, 9000, 5, 0, 3 }, { 7, 9040, 5, 0, 3 }, 0, 40, NOW_PICK_WAIT },
        { "nothing yet, one skipped before", { 7, 9000, 5, 1, 3 }, { 7, 9040, 5, 1, 3 }, 0, 40, NOW_PICK_WAIT },
        { "the list is being read",         { 7, 9000, 5, 1, 3 }, { 0, 0, 0, 0, 4 },    0, 90, NOW_PICK_WAIT },
        { "it came",                        { 7, 9000, 5, 0, 3 }, { 8, 0, 0, 0, 4 },    0, 90, NOW_PICK_CAME },
        { "it came, one skipped before",    { 7, 9000, 5, 2, 3 }, { 8, 0, 0, 0, 4 },    0, 90, NOW_PICK_CAME },
        { "the first one at all",           { 0, 0, 0, 0, 0 },    { 8, 0, 0, 0, 1 },    0, 90, NOW_PICK_CAME },
        { "the same name elsewhere, tags",  { 7, 0, 5, 0, 3 },    { 7, 0, 6, 0, 4 },    0, 90, NOW_PICK_CAME },
        { "the same name elsewhere",        { 7, 9000, 0, 0, 3 }, { 7, 0, 0, 0, 4 },    0, 90, NOW_PICK_CAME },
        { "only its list took over",        { 7, 9000, 5, 0, 3 }, { 7, 9040, 5, 0, 4 }, 0, 90, NOW_PICK_WAIT },
        { "refused, another plays",         { 7, 9000, 5, 0, 3 }, { 8, 0, 0, 1, 4 },    0, 90, NOW_PICK_REFUSED },
        { "refused, nothing before",        { 0, 0, 0, 0, 0 },    { 8, 0, 0, 3, 1 },    0, 90, NOW_PICK_REFUSED },
        { "refused, the one before again",  { 7, 9000, 0, 0, 3 }, { 7, 0, 0, 1, 3 },    0, 90, NOW_PICK_REFUSED },
        { "refused twice, likewise",        { 7, 9000, 0, 1, 3 }, { 7, 0, 0, 1, 3 },    0, 90, NOW_PICK_REFUSED },
        { "it plays, the next one is bad",  { 7, 9000, 0, 0, 3 }, { 8, 0, 0, 1, 4 },    1, 90, NOW_PICK_CAME },
        { "never begun",                    { 7, 9000, 5, 0, 3 }, { 7, 9000, 5, 0, 3 }, 0, 3001, NOW_PICK_LATE },
        { "nothing can be played",          { 7, 9000, 5, 0, 3 }, { 0, 0, 0, 4, 4 },    0, 3001, NOW_PICK_LATE },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        struct pl_status was = { .file_hash = t[i].was.hash, .pos_ms = t[i].was.pos, .skipped = t[i].was.skipped, .c_track = t[i].was.track };
        struct pl_status is = { .file_hash = t[i].is.hash, .pos_ms = t[i].is.pos, .skipped = t[i].is.skipped, .c_track = t[i].is.track };
        struct now_pick k;
        now_pick_start(&k, &was, t[i].was.text, 0xFFFFFF00u);           /* (the clock wraps on the way) */
        int got = now_pick_step(&k, &is, t[i].is.text, t[i].named, 0xFFFFFF00u + t[i].after);
        if (got != t[i].want) printf("%s: %d\n", t[i].what, got);
        CHECK(got == t[i].want);
    }
}

int main(void)
{
    test_pick();
    for (int y = 0; y < 62; y++) {
        int x = 0;
        while ((62 - x) * (62 - x) + (62 - y) * (62 - y) > 62 * 62) x++;
        inset[y] = (uint8_t)x;
    }
    ui_canvas_rows(&ca, fa, W, H, W);
    ui_canvas_rows(&cb, fb, W, H, W);
    now = (struct ui_now){ "Morning Light", "The Lanterns", "Harbour Songs", 2021, 1, 12, 83, 245, 1, 78,
                           "FLAC \xc2\xb7 44.1 kHz \xc2\xb7 16 bit", "EQ", { 5, 9, 3, 7 },
                           0, 0, UI_VOL_ON | 40u, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0 };
    CHECK(cfg_open(&st, &io, 0, 8, 2) == CFG_FRESH);
    settings_load(&set, &st);
    set.v.theme = 2;                             /* the AP30 product's default: retro */
    for (int pass = 0; pass < 2; pass++) {
        struct ui_prefs pr = ui_prefs_from(&set.v);
        ui_shell_init(&sh, &ca, inset, 62, &pr, &ops, &now);
        ui_scene_init(&scene, &cost);
        depth = 0;
        plays = skips = vol = 0;
        played = -1;
        CHECK(step() == 2 && sh.scr == UI_SCR_MENU);
        menu_go(1);                              /* Folders */
        ev(UI_EV_OK, 0);
        CHECK(step() == 2 && sh.scr == UI_SCR_FOLDERS);
        ev(UI_EV_DOWN, 0);
        CHECK(step() == 1 && sh.sel[UI_SCR_FOLDERS] == 1);       /* two rows */
        ev(UI_EV_OK, 0);                         /* into folder 2 */
        CHECK(step() == 1 && depth == 1 && folder == 1 && sh.sel[UI_SCR_FOLDERS] == 0);   /* the same screen: what differs */
        for (int i = 0; i < 9; i++) {            /* down past the visible rows: the list scrolls */
            ev(UI_EV_DOWN, 0);
            CHECK(step() == 1);
        }
        CHECK(sh.sel[UI_SCR_FOLDERS] == 9 && sh.first[UI_SCR_FOLDERS] > 0);
        ev(UI_EV_UP, 0);
        step();
        ev(UI_EV_UP, 0);                         /* wraps at the top, the list jumps to the end */
        ev(UI_EV_DOWN, 0);
        step();
        ev(UI_EV_TICK, 0);                       /* a second of playback: the now-playing bar */
        now.elapsed++;
        CHECK(step() == 1);
        ev(UI_EV_BATTERY, 0);
        now.battery = 40;
        CHECK(step() <= 1);                      /* (the icon may look the same: then nothing) */
        now.volume = UI_VOL_ON | 39u;            /* the volume in the status bar (L-9; 40 from the start): changed, */
        ev(UI_EV_VOLUME, 0);
        CHECK(step() == 1);
        now.volume = UI_VOL_ON | 41u;            /* changed again, then muted */
        ev(UI_EV_VOLUME, 0);
        CHECK(step() == 1);
        now.volume |= UI_VOL_MUTED;
        ev(UI_EV_VOLUME, 0);
        CHECK(step() == 1);
        ev(UI_EV_VOLUME, 0);
        CHECK(step() == 0);                      /* nothing changed: nothing drawn */
        CHECK(sh.vol_shown);                     /* (the overlay is up since the first change: its time passes) */
        CHECK(ui_shell_time(&sh, clock_ms + UI_VOL_OVERLAY_MS) == UI_WAKE_NEVER && step() == 1);
        for (int n = 5; n >= 0; n--) {           /* the countdown of a pause at a plug-in: each second drawn, then gone */
            sh.resume_s = (uint8_t)n;
            ev(UI_EV_STATE, 0);
            CHECK(step() >= 1);
            ev(UI_EV_STATE, 0);
            CHECK(step() == 0);
        }
        CHECK(!sh.resume_hid);
        {   /* Back ends the countdown, paused, and does nothing else; a system that can't goes on counting: the seconds
               are in the status bar then */
            int s0 = sh.scr, sel0 = sh.sel[sh.scr], pl0 = plays, was = now.playing;
            now.playing = 0;
            for (int can = 0; can < 2; can++) {
                stay_can = can;
                stays = 0;
                sh.resume_s = 5;
                ev(UI_EV_STATE, 0);
                CHECK(ui_shell_popup(&sh) && step() >= 1);
                ev(UI_EV_DOWN, 0);               /* (the other keys work under it) */
                ev(UI_EV_UP, 0);
                CHECK(ui_shell_popup(&sh) && sh.sel[sh.scr] == sel0 && !stays);
                (void)step();
                ev(UI_EV_BACK, 0);
                CHECK(stays == 1 && !ui_shell_popup(&sh) && sh.scr == s0 && sh.sel[sh.scr] == sel0 && plays == pl0);
                CHECK(step() >= 1 && (sh.u.bar_note[0] == 0) == (can == 1));
                for (int n = 4; n > 0; n--) {
                    sh.resume_s = (uint8_t)n;
                    ev(UI_EV_STATE, 0);
                    CHECK(!ui_shell_popup(&sh) && step() == !can);   /* (the status bar alone, or nothing) */
                }
                sh.resume_s = 0;
                ev(UI_EV_STATE, 0);
                CHECK(step() == !can && !sh.resume_hid);
                sh.resume_s = 3;                 /* a song chosen while the output is still mute: counts again */
                ev(UI_EV_STATE, 0);
                CHECK(ui_shell_popup(&sh) && step() >= 1);
                sh.resume_s = 0;
                ev(UI_EV_STATE, 0);
                CHECK(step() >= 1);
            }
            now.playing = was;
            ev(UI_EV_STATE, 0);
            (void)step();
            sh.resume_s = 1;                     /* a song started late in those seconds: too short for a popup */
            ev(UI_EV_STATE, 0);
            CHECK(!ui_shell_popup(&sh));
            (void)step();
            sh.resume_s = 0;
            ev(UI_EV_STATE, 0);
            (void)step();
        }
        ev(UI_EV_PLAY, 0);                       /* Play anywhere: the owner toggles, then STATE */
        ev(UI_EV_STATE, 0);
        CHECK(plays == 1 && step() == 1);
        ev(UI_EV_OK, 0);                         /* play a track: Now playing */
        CHECK(step() == 2 && sh.scr == UI_SCR_NOW && played == 8);
        for (int i = 0; i < 3; i++) {
            now.elapsed++;
            ev(UI_EV_TICK, 0);
            CHECK(step() == 1);                  /* the progress band only */
        }
        ev(UI_EV_OK, 0);                         /* OK on Now playing: play / pause; the owner reports it */
        ev(UI_EV_STATE, 0);
        CHECK(plays == 2 && step() == 1);
        ev(UI_EV_RIGHT, 0);
        CHECK(skips == 1);
        now.cover = cover_cb;                    /* with a cover, which the overlay covers in part */
        covers = 0;
        ev(UI_EV_TRACK, 0);
        CHECK(step() >= 1 && covers == 1);
        covers = 0;
        ev(UI_EV_WHEEL, 3);
        CHECK(vol == 3);
        CHECK(sh.vol_shown && step() == 1);      /* the volume overlay over Now playing (L-9) */
        unsigned v0 = now.volume;
        for (int i = 0; i < 3; i++) {            /* detents, and a mute: the overlay alone, the cover never again */
            now.volume = i == 2 ? v0 | UI_VOL_MUTED : (v0 & ~0xFFu) | ((v0 & 0xFFu) + 1u + (unsigned)i);
            ev(UI_EV_VOLUME, 0);
            ev(UI_EV_WHEEL, 3);
            CHECK(step() == 1);
        }
        CHECK(covers == 0);
        CHECK(ui_shell_time(&sh, clock_ms) != UI_WAKE_NEVER && ui_shell_time(&sh, clock_ms) <= UI_VOL_OVERLAY_MS);
        CHECK(ui_shell_time(&sh, clock_ms + UI_VOL_OVERLAY_MS) == UI_WAKE_NEVER && !sh.vol_shown);
        CHECK(step() == 1 && covers == 1);       /* its time up: the screen without it (the cover under it once) */
        CHECK(ui_shell_time(&sh, clock_ms) == UI_WAKE_NEVER);
        /* turned by the system (the wheel on "Volume only"): no wheel event, and the overlay all the same (M-040) */
        now.volume = (v0 & ~0xFFu) | ((v0 & 0xFFu) + 1u);
        ev(UI_EV_VOLUME, 0);
        CHECK(sh.vol_shown && step() == 1);
        CHECK(ui_shell_time(&sh, clock_ms + UI_VOL_OVERLAY_MS) == UI_WAKE_NEVER && step() == 1);
        /* the owner names the picture (cover_ctx): the next track with the same one keeps it, another one paints it,
           and a decode drawn after the frame reports nothing of its own here (M-039) */
        const char *t0 = now.title;
        now.cover_ctx = &covers;
        ev(UI_EV_TRACK, 0); step();
        covers = 0;
        now.title = "Another song"; now.track++;
        ev(UI_EV_TRACK, 0);
        CHECK(step() == 1 && covers == 0);
        now.cover_ctx = &skips;
        ev(UI_EV_TRACK, 0);
        CHECK(step() == 1 && covers == 1);
        now.title = t0; now.track--;
        now.cover_ctx = 0;
        now.volume = v0;
        now.cover = 0;
        ev(UI_EV_TRACK, 0);
        step();
        now.problem = "No storage could be read";   /* the player failed (L-12): the message instead of the track */
        now.fix = "Restart the player. If it stays, check its storage on a computer";
        ev(UI_EV_STATE, 0);
        CHECK(step() >= 1);
        now.problem = now.fix = 0;               /* and back */
        ev(UI_EV_STATE, 0);
        CHECK(step() >= 1);
        ev(UI_EV_TRACK, 0);
        CHECK(step() == 0);                      /* the same track: nothing differs, nothing drawn */
        int sel0 = sh.sel[UI_SCR_FOLDERS];
        song_at = 17;                            /* another song since: back at that one, in view */
        ev(UI_EV_BACK, 0);
        CHECK(step() == 2 && sh.scr == UI_SCR_FOLDERS && sh.sel[UI_SCR_FOLDERS] == 16 && sh.first[UI_SCR_FOLDERS] <= 16);
        CHECK(sh.sel[UI_SCR_FOLDERS] != sel0);
        ev(UI_EV_NOW, 0);
        step();
        song_at = 0;                             /* it isn't in this list: as it was left */
        ev(UI_EV_BACK, 0);
        CHECK(step() == 2 && sh.scr == UI_SCR_FOLDERS && sh.sel[UI_SCR_FOLDERS] == 16);
        ev(UI_EV_BACK, 0);                       /* up a level */
        step();
        ev(UI_EV_BACK, 0);                       /* at the top: the menu */
        CHECK(step() == 2 && sh.scr == UI_SCR_MENU);
        /* settings: the menu kept its selection (Folders) */
        CHECK(sh.sel[UI_SCR_MENU] == 1);
        menu_go(3);
        ev(UI_EV_OK, 0);
        CHECK(step() == 2 && sh.scr == UI_SCR_SETTINGS);
        unsigned th0 = set.v.theme;
        ev(UI_EV_RIGHT, 0);                      /* the theme: the whole screen in the next theme */
        CHECK(step() == 2 && set.v.theme == (th0 + 1u) % 4u && set.user_dirty);
        ev(UI_EV_DOWN, 0);
        CHECK(step() == 1);
        ev(UI_EV_OK, 0);                         /* font (enabled in a modern theme) */
        step();
        for (int i = UI_SET_FONT; i < UI_SET_BATT; i++) { ev(UI_EV_DOWN, 0); step(); }
        unsigned bp = set.v.batt_pct;
        ev(UI_EV_OK, 0);                         /* the battery percentage (L-10): the status bar changes with it */
        CHECK(step() >= 1 && set.v.batt_pct == !bp && sh.u.batt_pct == !bp);   /* (the scene sends the bar alone) */
        for (int i = UI_SET_BATT; i < UI_SET_SCREEN_OFF; i++) { ev(UI_EV_DOWN, 0); step(); }
        unsigned so = set.v.screen_off_s;
        ev(UI_EV_OK, 0);                         /* screen off: one row */
        CHECK(step() == 1 && set.v.screen_off_s != so);
        ev(UI_EV_UP, 0); step();
        ev(UI_EV_OK, 0);                         /* the wheel: volume only, and back to lists as at first */
        step();
        CHECK(set.v.wheel == 0);
        ev(UI_EV_OK, 0);
        step();
        CHECK(set.v.wheel == 1);
        ev(UI_EV_WHEEL, -2);                     /* in a list: two rows down */
        step();
        CHECK(sh.sel[UI_SCR_SETTINGS] == UI_SET_WHEEL + 2);   /* the wheel moved two rows (wheel -2 = down) */
        ev(UI_EV_UP, 0); ev(UI_EV_UP, 0);
        step();
        for (int i = UI_SET_WHEEL; i > UI_SET_DENSITY; i--) { ev(UI_EV_UP, 0); step(); }
        CHECK(sh.sel[UI_SCR_SETTINGS] == UI_SET_DENSITY);
        ev(UI_EV_OK, 0);                         /* row size: large */
        CHECK(step() == 2 && set.v.density == 2);
        for (int i = UI_SET_DENSITY; i < AT_ABOUT; i++) { ev(UI_EV_DOWN, 0); step(); }
        set.v.wheel = 1;
        set.v.density = 1;
        set.v.theme = 0;                         /* the second pass in dark, smooth */
        set.v.font = 0;
    }
    CHECK(sh.full > 0 && sh.partial > 0);

    /* a held Up / Down (B-2): a row each repeat, then a page each repeat after UI_HOLD_PAGE_MS, stopping at the end;
       the wheel turned fast (detents 30 ms apart) moves 3 rows a detent */
    {
        struct ui_prefs pr = ui_prefs_from(&set.v);
        pr.wheel = 1;
        ui_shell_init(&sh, &ca, inset, 62, &pr, &ops, &now);
        ui_scene_init(&scene, &cost);
        depth = 1;
        step();
        menu_go(1);
        ev(UI_EV_OK, 0); step();                 /* Folders: a folder of 20 */
        CHECK(sh.scr == UI_SCR_FOLDERS);
        int rows = ui_list_rows_visible(&sh.u, sh.p.density);
        uint32_t t = clock_ms + 1000;
        ui_shell_event(&sh, UI_EV_DOWN, 0, t); step();           /* the press */
        CHECK(sh.sel[UI_SCR_FOLDERS] == 1);
        for (int k = 0; k < 6; k++) { t += 120; ui_shell_event(&sh, UI_EV_DOWN, 1, t); step(); }   /* repeats, held */
        CHECK(sh.sel[UI_SCR_FOLDERS] == 7);      /* 720 ms held: still a row each */
        for (int k = 0; k < 4; k++) { t += 120; ui_shell_event(&sh, UI_EV_DOWN, 1, t); step(); }
        CHECK(sh.sel[UI_SCR_FOLDERS] == 7 + 3 + rows);   /* past 1200 ms: a page a repeat */
        for (int k = 0; k < 6; k++) { t += 120; ui_shell_event(&sh, UI_EV_DOWN, 1, t); step(); }
        CHECK(sh.sel[UI_SCR_FOLDERS] == 19);     /* the end, no wrap */
        ui_shell_event(&sh, UI_EV_DOWN, 0, t + 500); step();       /* a new press: a row, and wraps */
        CHECK(sh.sel[UI_SCR_FOLDERS] == 0);
        t += 1000;
        ui_shell_event(&sh, UI_EV_WHEEL, -1, t); step();           /* slow: a row */
        CHECK(sh.sel[UI_SCR_FOLDERS] == 1);
        ui_shell_event(&sh, UI_EV_WHEEL, -1, t + 30); step();      /* fast: 3 rows */
        CHECK(sh.sel[UI_SCR_FOLDERS] == 4);
        ui_shell_event(&sh, UI_EV_WHEEL, -1, t + 100); step();     /* 70 ms: 2 rows */
        CHECK(sh.sel[UI_SCR_FOLDERS] == 6);
        /* Back selects the folder just left, its neighbours in view, at every place in the list (M-032) */
        for (root_n = 1; root_n <= 40; root_n += 13)
            for (int k = 0; k < root_n; k++) {
                depth = 1;
                folder = k;
                sh.sel[UI_SCR_FOLDERS] = 11;
                sh.first[UI_SCR_FOLDERS] = 8;
                ev(UI_EV_BACK, 0);
                int f = sh.first[UI_SCR_FOLDERS];
                CHECK(!depth && sh.scr == UI_SCR_FOLDERS && sh.sel[UI_SCR_FOLDERS] == k);
                CHECK(f >= 0 && f <= k && k < f + rows && (f == 0 || f + rows <= root_n));
                CHECK((k == 0 || f < k) && (k == root_n - 1 || k + 1 < f + rows));
            }
        root_n = 3;
        depth = 1;                               /* a list grown shorter meanwhile: its first row */
        folder = 50;
        ev(UI_EV_BACK, 0);
        CHECK(sh.sel[UI_SCR_FOLDERS] == 0 && sh.first[UI_SCR_FOLDERS] == 0);
        clock_ms = t + 2000;
    }

    /* EQ presets: each one's block is what the store encodes from the fields the glue writes, and matches back */
    for (unsigned i = 0; i < UI_EQ_PRESETS; i++) {
        struct ui_prefs q = ui_prefs_from(&set.v);
        q.eq = (uint8_t)i;
        ui_prefs_keep(&set, &q, 0);
        uint8_t a[96], b[UI_EQ_BLOCK_MAX];
        int n = settings_get_key(&set, SET_K_EQ, a, sizeof a);
        unsigned m = ui_eq_block(i, b, sizeof b);
        CHECK(n >= 2 && m >= 4 && ui_eq_of(&set.v) == i && ui_prefs_from(&set.v).eq == i);
        CHECK(ui_eq_match(a, (unsigned)n) == i);
        if (i) CHECK(n == (int)m && memcmp(a, b, m) == 0);
        else CHECK(a[0] == 0);                   /* off */
    }
    /* bands that are no preset: Custom, kept as they are when the other preferences change */
    {
        struct ui_prefs q = ui_prefs_from(&set.v);
        q.eq = 1;
        ui_prefs_keep(&set, &q, 0);              /* Bass */
        set.v.eq[0].gain_db10 = 15;              /* edited elsewhere */
        q = ui_prefs_from(&set.v);
        CHECK(q.eq == UI_EQ_CUSTOM);
        q.theme ^= 1u;
        ui_prefs_keep(&set, &q, 0);
        CHECK(set.v.eq[0].gain_db10 == 15 && set.v.eq_on == 1);
        uint8_t a[96];
        int n = settings_get_key(&set, SET_K_EQ, a, sizeof a);
        CHECK(n > 0 && ui_eq_match(a, (unsigned)n) == UI_EQ_CUSTOM);
        uint8_t small[4];
        CHECK(ui_eq_block(1, small, sizeof small) == 0 && ui_eq_block(UI_EQ_PRESETS, a, sizeof a) == 0);
    }
    /* the band editor (UI backlog B-1): its block and back, through the store, and the screen */
    {
        const int8_t g[UI_EQ_NB] = { 3, 0, -2, 0, 5 };
        uint8_t b[UI_EQ_BANDS_BLOCK_MAX];
        unsigned n = ui_eq_bands_block(g, b, sizeof b);
        CHECK(n == 4u + 3u * 9u && b[0] == 1 && b[1] == 3 && (int16_t)(b[2] | b[3] << 8) == -50);
        struct ui_prefs q;
        ui_prefs_defaults(&q);
        ui_eq_from_block(b, n, &q);
        CHECK(q.eq == UI_EQ_BANDS && memcmp(q.eq_g, g, sizeof g) == 0);
        const int8_t z[UI_EQ_NB] = { 0 };
        CHECK(ui_eq_bands_block(z, b, sizeof b) == 4u && b[0] == 0);   /* all flat: the EQ off */
        ui_eq_from_block(b, 4u, &q);
        CHECK(q.eq == 0);
        /* through the base glue: the fields the store keeps, encoded as the store encodes them */
        q = ui_prefs_from(&set.v);
        q.eq = UI_EQ_BANDS;
        memcpy(q.eq_g, g, sizeof g);
        ui_prefs_keep(&set, &q, 0);
        CHECK(set.v.eq_on == 1 && set.v.eq_n == 3 && set.v.eq_preamp_db10 == -50 && set.v.eq[2].gain_db10 == 50);
        struct ui_prefs r = ui_prefs_from(&set.v);
        CHECK(r.eq == UI_EQ_BANDS && memcmp(r.eq_g, g, sizeof g) == 0);
        uint8_t kb[96];
        int kn = settings_get_key(&set, SET_K_EQ, kb, sizeof kb);
        n = ui_eq_bands_block(g, b, sizeof b);
        CHECK(kn == (int)n && memcmp(kb, b, n) == 0);
        /* a band the editor does not have: Custom */
        set.v.eq[0].f0 = 61;
        CHECK(ui_prefs_from(&set.v).eq == UI_EQ_CUSTOM);
        /* the screen: Settings, the EQ bands row, a gain up, back */
        struct ui_prefs pr = ui_prefs_from(&set.v);
        ui_shell_init(&sh, &ca, inset, 62, &pr, &ops, &now);
        ui_scene_init(&scene, &cost);
        step();
        menu_go(3);
        ev(UI_EV_OK, 0); step();                 /* Settings */
        CHECK(sh.scr == UI_SCR_SETTINGS);
        for (int i = 0; i < UI_SET_EQB; i++) { ev(UI_EV_DOWN, 0); step(); }
        CHECK(sh.sel[UI_SCR_SETTINGS] == UI_SET_EQB);
        ev(UI_EV_OK, 0);
        CHECK(step() == 1 && sh.sub && sh.sel[UI_SCR_SETTINGS] == 0);
        ev(UI_EV_RIGHT, 0); step();              /* 60 Hz +1 dB: from Custom, the editor starts flat */
        CHECK(sh.p.eq == UI_EQ_BANDS && sh.p.eq_g[0] == 1 && sh.p.eq_g[4] == 0 && set.v.eq_n == 1);
        for (int i = 0; i < 20; i++) { ev(UI_EV_RIGHT, 0); step(); }
        CHECK(sh.p.eq_g[0] == UI_EQ_GAIN_MAX);   /* held at the limit */
        ev(UI_EV_BACK, 0);
        CHECK(step() == 1 && !sh.sub && sh.sel[UI_SCR_SETTINGS] == UI_SET_EQB);
    }
    /* key remaps (UI backlog B-1): the pairs, the guard, the store, the Keys screen */
    {
        struct ui_prefs mp = { 0 };
        uint8_t *m = mp.keymap, b[UI_KEYMAP_BYTES];
        CHECK(ui_keymap_ok(m) && ui_keymap_pairs(&mp, b) == 0);
        m[UI_KEY_PLAY - 1] = UI_KEY_B;           /* Play does Back */
        CHECK(ui_keymap_ok(m) && ui_keymap_pairs(&mp, b) == 2 && b[0] == UI_KEY_PLAY && b[1] == UI_KEY_B);
        m[UI_KEY_B - 1] = UI_ACT_NONE;           /* B does nothing: Back still on Play */
        CHECK(ui_keymap_ok(m));
        m[UI_KEY_PLAY - 1] = 0;                  /* no key left for Back */
        CHECK(!ui_keymap_ok(m));
        const uint8_t bad[4] = { UI_KEY_B, UI_ACT_NONE, 9, 1 };   /* B -> nothing (no Back), a key 9: dropped */
        ui_keymap_from_pairs(bad, 4, &mp);
        CHECK(m[UI_KEY_B - 1] == 0 && m[8 - 1] == 0);
        const uint8_t none[4] = { UI_KEY_FN, UI_ACT_NONE, UI_KEY_PLAY, 23 };   /* (23: no action known here) */
        ui_keymap_from_pairs(none, 4, &mp);
        CHECK(m[UI_KEY_FN - 1] == UI_ACT_NONE && m[UI_KEY_PLAY - 1] == 0);
        CHECK(ui_keymap_pairs(&mp, b) == 2 && b[0] == UI_KEY_FN && b[1] == UI_ACT_NONE);
        const uint8_t sw[4] = { UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_RIGHT, UI_KEY_LEFT };
        ui_keymap_from_pairs(sw, 4, &mp);
        struct ui_prefs q = ui_prefs_from(&set.v);
        for (int k = 0; k < UI_KEYS; k++) q.keymap[k] = m[k];
        CHECK(ui_key_action(&q, UI_KEY_LEFT) == UI_KEY_RIGHT && ui_key_action(&q, UI_KEY_A) == UI_KEY_A);
        ui_prefs_keep(&set, &q, 0);
        CHECK(set.v.nkeymap == 2);
        uint8_t kb[16];
        CHECK(settings_get_key(&set, SET_K_KEYMAP, kb, sizeof kb) == 4 && memcmp(kb, sw, 4) == 0);
        struct ui_prefs r = ui_prefs_from(&set.v);
        CHECK(memcmp(r.keymap, m, UI_KEYS) == 0);
        /* long presses and the player's actions (B-7): the store, equal numbers of key and action among them */
        const uint8_t lp[14] = { UI_KEY_PLAY, UI_ACT_NEXT, 19, UI_ACT_FWD, 20, UI_ACT_BACK, 23, UI_KEY_PLAY,
                                 17, UI_ACT_MUTE, 24, UI_KEY_UP, 22, UI_ACT_NONE };   /* (the last three: not kept) */
        ui_keymap_from_pairs(lp, 14, &q);
        CHECK(q.keymap[UI_KEY_PLAY - 1] == UI_ACT_NEXT && q.keylong[UI_KEY_LEFT - 1] == UI_ACT_FWD &&
              q.keylong[UI_KEY_RIGHT - 1] == UI_ACT_BACK && q.keylong[UI_KEY_FN - 1] == UI_KEY_PLAY &&
              !q.keylong[UI_KEY_UP - 1] && !q.keylong[UI_KEY_PLAY - 1] && !q.keylong[UI_KEY_B - 1]);
        CHECK(ui_keymap_pairs(&q, b) == 8 && memcmp(b, lp, 8) == 0);
        ui_prefs_keep(&set, &q, 0);
        r = ui_prefs_from(&set.v);
        CHECK(memcmp(r.keymap, q.keymap, 8) == 0 && memcmp(r.keylong, q.keylong, 8) == 0);
        for (int k = 0; k < UI_KEYS; k++) { q.keymap[k] = k < 6 ? (uint8_t)((k ^ 1) + 1) : (uint8_t)UI_ACT_MUTE; q.keylong[k] = k < 2 ? 0 : (uint8_t)UI_ACT_NEXT; }
        CHECK(ui_keymap_pairs(&q, b) == 28);     /* all of them: 14 pairs */
        ui_keymap_from_pairs(0, 0, &q);
        ui_prefs_keep(&set, &q, 0);
        /* the keys: 1 pressed, 2 long, 3 repeat, 4 released */
        ui_prefs_defaults(&r);
        r.keylong[UI_KEY_FN - 1] = UI_KEY_PLAY;
        r.keylong[UI_KEY_RIGHT - 1] = UI_ACT_FWD;
        r.keylong[UI_KEY_A - 1] = UI_ACT_MUTE;
        r.keymap[UI_KEY_PLAY - 1] = UI_ACT_NEXT;
        ui_shell_init(&sh, &ca, inset, 62, &r, &ops, &now);
        ui_scene_init(&scene, &cost);
        step();
        int p0 = plays, s0 = skips;
        unsigned a0 = acts;
        ui_shell_key(&sh, UI_KEY_FN, 1, 5000);
        CHECK(sh.scr == UI_SCR_MENU);            /* it waits: */
        ui_shell_key(&sh, UI_KEY_FN, 4, 5100);
        CHECK(sh.scr == UI_SCR_NOW);             /* released early, its short action */
        ui_shell_key(&sh, UI_KEY_FN, 1, 6000); ui_shell_key(&sh, UI_KEY_FN, 2, 6400);
        ui_shell_key(&sh, UI_KEY_FN, 3, 6520); ui_shell_key(&sh, UI_KEY_FN, 4, 6600);
        CHECK(sh.scr == UI_SCR_NOW && plays == p0 + 1);   /* held: the long one, once, and no short one after it */
        ui_shell_key(&sh, UI_KEY_RIGHT, 1, 7000);
        CHECK(skips == s0);
        ui_shell_key(&sh, UI_KEY_RIGHT, 2, 7400); ui_shell_key(&sh, UI_KEY_RIGHT, 3, 7500); ui_shell_key(&sh, UI_KEY_RIGHT, 4, 7600);
        CHECK(skips == s0 && acts == a0 + 1 && last_act == UI_ACT_FWD);
        ui_shell_key(&sh, UI_KEY_LEFT, 1, 8000);
        CHECK(skips == s0 - 1);                  /* no long action: at the press */
        ui_shell_key(&sh, UI_KEY_LEFT, 2, 8400); ui_shell_key(&sh, UI_KEY_LEFT, 4, 8500);
        CHECK(skips == s0 - 1);
        ui_shell_key(&sh, UI_KEY_PLAY, 1, 9000); ui_shell_key(&sh, UI_KEY_PLAY, 4, 9100);
        CHECK(skips == s0 && plays == p0 + 1);   /* Play: Next track */
        ui_shell_key(&sh, UI_KEY_A, 4, 9200); ui_shell_key(&sh, UI_KEY_A, 2, 9300); ui_shell_key(&sh, 9, 1, 9400); ui_shell_key(&sh, 0, 1, 9400);
        CHECK(plays == p0 + 1 && acts == a0 + 1);   /* a press the system took (the screen was off): its rest does nothing */
        sh.scr = UI_SCR_SETTINGS; sh.sub = 0; sh.sel[UI_SCR_SETTINGS] = UI_SET_VLIMIT;
        sh.p.vol_limit = 50;
        ui_shell_key(&sh, UI_KEY_RIGHT, 1, 9500); ui_shell_key(&sh, UI_KEY_RIGHT, 2, 9900); ui_shell_key(&sh, UI_KEY_RIGHT, 3, 9950);
        CHECK(sh.p.vol_limit == 52 && acts == a0 + 1);   /* Max volume: held, it repeats */
        ui_shell_key(&sh, UI_KEY_RIGHT, 4, 9960);
        sh.asked = UI_SET_VLIMIT;
        ui_shell_key(&sh, UI_KEY_A, 1, 9970); ui_shell_key(&sh, UI_KEY_A, 2, 10370); ui_shell_key(&sh, UI_KEY_A, 4, 10400);
        CHECK(!sh.asked && last_act == UI_ACT_MUTE);   /* a question: no */
        sh.sel[UI_SCR_SETTINGS] = 0;
        ui_shell_key(&sh, UI_KEY_DOWN, 1, 11000); ui_shell_key(&sh, UI_KEY_DOWN, 2, 11400); ui_shell_key(&sh, UI_KEY_DOWN, 3, 11520);
        CHECK(sh.sel[UI_SCR_SETTINGS] == 2);     /* a list scrolls while held */
        sh.dirty = UI_DIRTY_ALL; step();
        settings_load(&set, &st);
        /* the screen: Settings > Keys, B steps through the actions but never to one that drops Back */
        ui_prefs_defaults(&r);
        ui_shell_init(&sh, &ca, inset, 62, &r, &ops, &now);
        ui_scene_init(&scene, &cost);
        step();
        menu_go(3);                              /* Settings */
        ev(UI_EV_OK, 0); step();
        for (int i = 0; i < UI_SET_KEYS; i++) { ev(UI_EV_DOWN, 0); step(); }
        ev(UI_EV_OK, 0);
        CHECK(step() == 1 && sh.sub && sh.sel[UI_SCR_SETTINGS] == 0);
        for (int i = 0; i < 5; i++) { ev(UI_EV_DOWN, 0); step(); }   /* the B row */
        for (int i = 0; i < 20; i++) {
            ev(UI_EV_RIGHT, 0); step();
            CHECK(ui_key_action(&sh.p, UI_KEY_B) == UI_KEY_B);   /* the only Back: it cannot move */
        }
        for (int i = 0; i < 2; i++) { ev(UI_EV_DOWN, 0); step(); }   /* the Play row */
        ev(UI_EV_RIGHT, 0); step();              /* Play: Play / pause -> Next track ... Nothing -> Up, and back */
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_ACT_NEXT);
        for (int i = 0; i < 6; i++) { ev(UI_EV_RIGHT, 0); step(); }
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_ACT_NONE);
        CHECK(set.v.nkeymap == 1 && set.v.keymap[0][0] == UI_KEY_PLAY && set.v.keymap[0][1] == UI_ACT_NONE);
        ev(UI_EV_RIGHT, 0); step();
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_KEY_UP);
        ev(UI_EV_LEFT, 0); step();
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_ACT_NONE);
        for (int i = 0; i < 7; i++) { ev(UI_EV_LEFT, 0); step(); }
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_KEY_PLAY);
        ev(UI_EV_LEFT, 0); step();               /* -> Now playing, Function's own action */
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_KEY_FN);
        {                                        /* Settings > Long press, the row below: Left's first step, and the reset */
            ev(UI_EV_BACK, 0); step();
            ev(UI_EV_DOWN, 0); step();
            ev(UI_EV_OK, 0); step();
            CHECK(sh.sub == UI_SUB_LONG);
            ev(UI_EV_RIGHT, 0); step();
            CHECK(sh.p.keylong[UI_KEY_LEFT - 1] == UI_KEY_A);   /* Nothing -> OK, never an arrow */
            ev(UI_EV_LEFT, 0); ev(UI_EV_LEFT, 0); step();
            CHECK(sh.p.keylong[UI_KEY_LEFT - 1] == UI_ACT_TRACK && set.v.nkeymap == 2);
            char lv[UI_VAL_MAX];
            ui_shell_setting_value(&sh, UI_SET_LONG, lv, sizeof lv);
            CHECK(!strcmp(lv, "Remapped"));
            ev(UI_EV_UP, 0); ev(UI_EV_OK, 0); step();   /* the last row: only this list is reset */
            CHECK(!sh.p.keylong[UI_KEY_LEFT - 1] && ui_key_action(&sh.p, UI_KEY_PLAY) == UI_KEY_FN && set.v.nkeymap == 1);
            ev(UI_EV_BACK, 0); ev(UI_EV_UP, 0); ev(UI_EV_OK, 0); step();
            CHECK(sh.sub == UI_SUB_KEYS);
            for (int i = 1; i < UI_KEY_PLAY; i++) { ev(UI_EV_DOWN, 0); step(); }   /* the Play row again */
        }
        /* Now playing from a sub-list and back: the same list and row (F-010) */
        {
            int sel = sh.sel[UI_SCR_SETTINGS], first = sh.first[UI_SCR_SETTINGS];
            ev(UI_EV_NOW, 0);
            CHECK(step() == 2 && sh.scr == UI_SCR_NOW);
            ev(UI_EV_NOW, 0);
            CHECK(step() == 2 && sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_KEYS);
            CHECK(sh.sel[UI_SCR_SETTINGS] == sel && sh.first[UI_SCR_SETTINGS] == first);
            ev(UI_EV_NOW, 0); step();            /* Back leaves it the same way */
            ev(UI_EV_BACK, 0); step();
            CHECK(sh.scr == UI_SCR_SETTINGS && sh.sub == UI_SUB_KEYS && sh.sel[UI_SCR_SETTINGS] == sel);
            /* the list got shorter meanwhile (a card pulled): the selection stays inside it */
            ev(UI_EV_NOW, 0); step();
            sh.sel[UI_SCR_SETTINGS] = 40; sh.first[UI_SCR_SETTINGS] = 38;
            ev(UI_EV_NOW, 0); step();
            CHECK(sh.sel[UI_SCR_SETTINGS] == UI_KEYS && sh.first[UI_SCR_SETTINGS] <= UI_KEYS);
            sh.sel[UI_SCR_SETTINGS] = sel; sh.first[UI_SCR_SETTINGS] = first;
            sh.dirty = UI_DIRTY_ALL; step();
            /* from the menu and from the folders */
            for (int scr = UI_SCR_MENU; scr <= UI_SCR_FOLDERS; scr++) {
                int was = sh.sel[scr];
                sh.scr = scr; sh.dirty = UI_DIRTY_ALL; step();
                ev(UI_EV_NOW, 0); step();
                CHECK(sh.scr == UI_SCR_NOW);
                ev(UI_EV_NOW, 0); step();
                CHECK(sh.scr == scr && sh.sel[scr] == was);
            }
            sh.scr = UI_SCR_SETTINGS; sh.dirty = UI_DIRTY_ALL; step();
        }
        ev(UI_EV_DOWN, 0); step();               /* Reset to default */
        ev(UI_EV_OK, 0); step();
        CHECK(ui_key_action(&sh.p, UI_KEY_PLAY) == UI_KEY_PLAY);
        ev(UI_EV_BACK, 0);
        CHECK(step() == 1 && !sh.sub && sh.sel[UI_SCR_SETTINGS] == UI_SET_KEYS);
    }
    /* Settings > About: the owner's rows, read only, Back to its row */
    {
        struct ui_prefs r;
        ui_prefs_defaults(&r);
        ui_shell_init(&sh, &ca, inset, 62, &r, &ops, &now);
        ui_scene_init(&scene, &cost);
        step();
        menu_go(3);                              /* Settings */
        ev(UI_EV_OK, 0); step();
        for (int i = 0; i < AT_ABOUT; i++) { ev(UI_EV_DOWN, 0); step(); }
        CHECK(sh.sel[UI_SCR_SETTINGS] == AT_ABOUT);
        ev(UI_EV_OK, 0);
        CHECK(step() == 1 && sh.sub && sh.sel[UI_SCR_SETTINGS] == 0);
        for (int i = 0; i < 5; i++) { ev(UI_EV_DOWN, 0); step(); }
        CHECK(sh.sel[UI_SCR_SETTINGS] < 3);      /* three rows (the list wraps) */
        ev(UI_EV_RIGHT, 0); step();              /* nothing to change */
        ev(UI_EV_BACK, 0);
        CHECK(step() == 1 && !sh.sub && sh.sel[UI_SCR_SETTINGS] == AT_ABOUT);
        /* Power off, the last row: two presses of OK with nothing between; any other key takes the question back */
        char b[UI_VAL_MAX];
        ev(UI_EV_DOWN, 0); step();
        CHECK(sh.sel[UI_SCR_SETTINGS] == AT_POWER);
        static const struct { uint8_t e; int8_t arg; } no[] = { { UI_EV_UP, 0 }, { UI_EV_DOWN, 0 }, { UI_EV_LEFT, 0 },
            { UI_EV_RIGHT, 0 }, { UI_EV_BACK, 0 }, { UI_EV_PLAY, 0 },
            { UI_EV_NOW, 0 }, { UI_EV_WHEEL, 1 } };
        for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
            sh.scr = UI_SCR_SETTINGS;
            sh.sel[UI_SCR_SETTINGS] = AT_POWER;
            sh.first[UI_SCR_SETTINGS] = AT_POWER - 2;
            sh.dirty = UI_DIRTY_ALL;
            step();
            ev(UI_EV_OK, 0);
            CHECK(step() >= 1);
            ui_shell_setting_value(&sh, UI_SET_POWER, b, sizeof b);
            CHECK(!strcmp(b, "Press again") && !offs);
            ev(UI_EV_TICK, 0);                   /* (time passing does not answer) */
            CHECK(sh.asked == UI_SET_POWER);
            ev((enum ui_ev)no[i].e, no[i].arg); step();
            ui_shell_setting_value(&sh, UI_SET_POWER, b, sizeof b);
            CHECK(!b[0] && !sh.asked && !offs);
        }
        sh.scr = UI_SCR_SETTINGS;
        sh.sel[UI_SCR_SETTINGS] = AT_POWER;
        ev(UI_EV_RIGHT, 0);
        CHECK(!sh.asked);
        ev(UI_EV_OK, 0); step();
        ev(UI_EV_OK, 0); step();
        CHECK(offs == 1 && !sh.asked);         /* (it came back: the row as before) */
        {   /* the volume's rows (L-14) and its text */
            static const struct { unsigned v; const char *t; } tx[] = {
                { 0, "0" }, { 7, "7" }, { 81, "81" }, { 100, "100" }, { UI_VOL_DB(0xFF), "Off" }, { 100 | UI_VOL_DB(2), "-1" },
                { 60 | UI_VOL_DB(61), "-30.5" }, { 1 | UI_VOL_DB(160), "-80" }, { 9 | UI_VOL_MUTED | UI_VOL_REFUSED, "9" },
                { 64 | UI_VOL_PCT, "64%" }, { UI_VOL_PCT, "0%" }, { 100 | UI_VOL_PCT, "100%" }, { 60 | UI_VOL_DB(61) | UI_VOL_PCT, "-30.5" } };
            for (unsigned i = 0; i < sizeof tx / sizeof tx[0]; i++)
                CHECK(ui_vol_text(b, UI_VOL_ON | UI_VOL_LIMIT(100) | tx[i].v) == strlen(tx[i].t) && !strcmp(b, tx[i].t));
            sh.scr = UI_SCR_SETTINGS;
            sh.sel[UI_SCR_SETTINGS] = UI_SET_VLIMIT;
            sh.first[UI_SCR_SETTINGS] = UI_SET_VLIMIT - 2;
            sh.dirty = UI_DIRTY_ALL;
            sh.p.vol_limit = 79;
            for (int i = 0; i < 30; i++) ev(UI_EV_RIGHT, i > 0);   /* held: up to today's loudest, never past it */
            CHECK(sh.p.vol_limit == UI_VOL_LIMIT_ASK && sh.asked == UI_SET_VLIMIT);
            ui_shell_setting_value(&sh, UI_SET_VLIMIT, b, sizeof b);
            CHECK(!strcmp(b, "OK?") && step() >= 1);
            ui_shell_setting_value(&sh, UI_SET_POWER, b, sizeof b);
            CHECK(!b[0]);
            ev(UI_EV_LEFT, 0);                   /* any other key is a no (and does its own work) */
            CHECK(sh.p.vol_limit == UI_VOL_LIMIT_ASK - 1u && !sh.asked);
            ev(UI_EV_OK, 0); ev(UI_EV_OK, 0);    /* up again, then asked */
            CHECK(sh.p.vol_limit == UI_VOL_LIMIT_ASK && sh.asked);
            ev(UI_EV_OK, 0);                     /* yes: past it, and from there without a question */
            CHECK(sh.p.vol_limit == UI_VOL_LIMIT_ASK + 1u && !sh.asked);
            for (int i = 0; i < 30; i++) ev(UI_EV_RIGHT, 1);
            CHECK(sh.p.vol_limit == 100 && !sh.asked);
            for (int i = 0; i < 120; i++) ev(UI_EV_LEFT, 1);
            CHECK(sh.p.vol_limit == 1);
            sh.p.vol_limit = 70;
            ev(UI_EV_UP, 0);                     /* shown as dB: this row too */
            ev(UI_EV_OK, 0);
            ui_shell_setting_value(&sh, UI_SET_VLIMIT, b, sizeof b);
            CHECK(sh.p.vol_show == 2 && !strcmp(b, "70%"));
            ui_shell_setting_value(&sh, UI_SET_VSHOW, b, sizeof b);
            CHECK(!strcmp(b, "%"));
            ev(UI_EV_OK, 0);
            ui_shell_setting_value(&sh, UI_SET_VLIMIT, b, sizeof b);
            CHECK(sh.p.vol_show == 1 && !strcmp(b, "-30.5"));
            ev(UI_EV_RIGHT, 1);                  /* (a held key steps no other setting) */
            CHECK(sh.p.vol_show == 1);
            ev(UI_EV_RIGHT, 0);
            CHECK(sh.p.vol_show == 0);
            ev(UI_EV_LEFT, 0); ev(UI_EV_LEFT, 0); ev(UI_EV_LEFT, 0);
            CHECK(sh.p.vol_show == 0);
            step();
        }
        struct ui_shell_ops none = ops;          /* an owner that cannot: no row, About is the last */
        none.power_off = 0;
        sh.ops = &none;
        sh.sel[UI_SCR_SETTINGS] = 0;
        ev(UI_EV_UP, 0); step();
        CHECK(sh.sel[UI_SCR_SETTINGS] == AT_ABOUT);
        sh.ops = &ops;
    }
    {   /* the track menu (B-8): Function held, over every screen, and back with everything as it was */
        struct ui_shell was = sh;
        struct ui_prefs q;
        uint8_t b[UI_KEYMAP_BYTES];
        ui_prefs_defaults(&q);
        CHECK(ui_key_long(&q, UI_KEY_FN) == UI_ACT_TRACK && !ui_key_long(&q, UI_KEY_A) && !ui_keymap_pairs(&q, b));
        const uint8_t no[2] = { 23, UI_ACT_NONE }, own[2] = { 23, UI_ACT_TRACK };   /* nothing at all; its own: as at first */
        ui_keymap_from_pairs(no, 2, &q);
        CHECK(!ui_key_long(&q, UI_KEY_FN) && ui_keymap_pairs(&q, b) == 2 && !memcmp(b, no, 2));
        ui_keymap_from_pairs(own, 2, &q);
        CHECK(ui_key_long(&q, UI_KEY_FN) == UI_ACT_TRACK && !ui_keymap_pairs(&q, b));
        int d0 = depth, f0 = folder, p0 = plays, playing0 = now.playing;
        for (int k = 0; k < UI_KEYS; k++) sh.p.keymap[k] = sh.p.keylong[k] = 0;
        #define FN_HELD() do { ui_shell_key(&sh, UI_KEY_FN, 1, clock_ms += 200); ui_shell_key(&sh, UI_KEY_FN, 2, clock_ms += 400); \
                               ui_shell_key(&sh, UI_KEY_FN, 5, clock_ms += 50); } while (0)
        for (int s = 0; s < UI_SCR_TRACK; s++) {
            sh.scr = s; sh.sub = s == UI_SCR_SETTINGS ? UI_SUB_EQB : 0; sh.prev = UI_SCR_FOLDERS; depth = 1;
            sh.sel[s] = s == UI_SCR_NOW ? 0 : 3; sh.first[s] = 0;
            sh.dirty = UI_DIRTY_ALL;
            step();
            static uint16_t under[W * H];
            memcpy(under, fa, sizeof under);
            for (int how = 0; how < 2; how++) {  /* closed by Back, and by Function held again */
                FN_HELD();
                CHECK(step() == 2 && sh.scr == UI_SCR_TRACK && sh.sel[UI_SCR_TRACK] == 0);
                if (how) FN_HELD(); else ev(UI_EV_BACK, 0);
                step();
                CHECK(sh.scr == s && sh.prev == UI_SCR_FOLDERS && !memcmp(under, fa, sizeof under));
            }
        }
        sh.scr = UI_SCR_NOW; sh.sub = 0; sh.prev = UI_SCR_MENU;
        FN_HELD(); step();
        for (int i = 1; i <= UI_REP_N; i++) {    /* repeat: Off, List, Song and round, by OK; Left: the other way */
            ev(UI_EV_OK, 0); step();
            CHECK(rep == i % UI_REP_N && sh.scr == UI_SCR_TRACK);
        }
        ev(UI_EV_LEFT, 0); step();
        CHECK(rep == UI_REP_SONG);
        ev(UI_EV_RIGHT, 0); step();
        CHECK(rep == UI_REP_OFF);
        ev(UI_EV_DOWN, 0); step();
        sh.p.eq = 0;
        ev(UI_EV_RIGHT, 0); step();
        CHECK(sh.p.eq == 1 && sh.scr == UI_SCR_TRACK);
        ev(UI_EV_LEFT, 0); step();
        CHECK(sh.p.eq == 0);
        ev(UI_EV_PLAY, 0);
        CHECK(plays == p0 + 1 && sh.scr == UI_SCR_TRACK);   /* the music is still under the keys */
        ev(UI_EV_DOWN, 0); step();
        can_show = 0;
        ev(UI_EV_OK, 0);
        CHECK(sh.scr == UI_SCR_TRACK && !shown);   /* its folder is not known: dimmed, and nothing happens */
        can_show = 1;
        ev(UI_EV_LEFT, 0);
        CHECK(sh.scr == UI_SCR_TRACK && !shown);
        ev(UI_EV_OK, 0);
        CHECK(step() == 2 && shown == 1 && sh.scr == UI_SCR_FOLDERS && sh.sel[UI_SCR_FOLDERS] == 12 &&
              sh.first[UI_SCR_FOLDERS] > 0 && sh.first[UI_SCR_FOLDERS] <= 12);
        FN_HELD(); step();
        ui_shell_key(&sh, UI_KEY_FN, 1, clock_ms += 200); ui_shell_key(&sh, UI_KEY_FN, 4, clock_ms += 50);
        CHECK(step() == 2 && sh.scr == UI_SCR_NOW);   /* Function pressed: Now playing, and Back goes to the folder */
        ev(UI_EV_BACK, 0); step();
        CHECK(sh.scr == UI_SCR_FOLDERS);
        /* with favourites their row is the first: OK adds and takes away, a refusal says why, with no track it is
           dimmed; the rows below are the same as without it */
        fav = 0;
        FN_HELD(); step();
        static uint16_t no_[W * H];
        memcpy(no_, fa, sizeof no_);
        ev(UI_EV_OK, 0); step();
        CHECK(fav == 1 && sh.scr == UI_SCR_TRACK && memcmp(no_, fa, sizeof no_));
        ev(UI_EV_OK, 0); step();
        CHECK(fav == 0 && !memcmp(no_, fa, sizeof no_));
        fav_why = 1;
        ev(UI_EV_RIGHT, 0); step();
        CHECK(fav == 0 && memcmp(no_, fa, sizeof no_));
        {                                        /* list full, busy, can't read, not saved: each its own words; what
                                                    can't be saved is only said of a favourite */
            static uint16_t say[5][W * H];
            for (fav_why = 4; fav_why >= 0; fav_why--) {
                sh.dirty = UI_DIRTY_ALL; step();
                memcpy(say[fav_why], fa, sizeof say[0]);
            }
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < i; j++) CHECK(memcmp(say[i], say[j], sizeof say[0]));
            CHECK(!memcmp(say[4], no_, sizeof no_) && !memcmp(say[0], no_, sizeof no_));
            fav = 1;
            fav_why = 0; sh.dirty = UI_DIRTY_ALL; step();
            memcpy(say[0], fa, sizeof say[0]);
            fav_why = 4; sh.dirty = UI_DIRTY_ALL; step();
            CHECK(memcmp(say[0], fa, sizeof say[0]));
            ev(UI_EV_OK, 0); step();             /* it can still be taken out */
            CHECK(fav == 0 && !memcmp(no_, fa, sizeof no_));
        }
        fav_why = 0;
        ev(UI_EV_DOWN, 0); step();
        ev(UI_EV_OK, 0); step();
        CHECK(rep == 1 && fav == 0);
        ev(UI_EV_OK, 0); step();
        ev(UI_EV_UP, 0); ev(UI_EV_UP, 0); step();
        CHECK(sh.sel[UI_SCR_TRACK] == UI_TRK_ROWS - 2);           /* (no Bluetooth here) */
        ev(UI_EV_OK, 0); step();
        CHECK(shown == 2 && sh.scr == UI_SCR_FOLDERS);
        fav = -1;
        now.playing = -1;                        /* nothing loaded: it opens too */
        FN_HELD(); step();
        CHECK(sh.scr == UI_SCR_TRACK);
        ev(UI_EV_BACK, 0); step();
        now.playing = playing0; depth = d0; folder = f0;
        sh.p = was.p; sh.scr = was.scr; sh.prev = was.prev; sh.sub = was.sub;
        for (int s = 0; s < UI_SCRS; s++) { sh.sel[s] = was.sel[s]; sh.first[s] = was.first[s]; }
        if (sh.ops->apply) sh.ops->apply(0, &sh.p);
        sh.dirty = UI_DIRTY_ALL; step();
    }
    {   /* a folder without music (L-17): a row that says so, which nothing selects or opens; then the folders again */
        int s0 = sh.scr, sub0 = sh.sub, sel0 = sh.sel[UI_SCR_FOLDERS], f0 = sh.first[UI_SCR_FOLDERS], d0 = depth, p0 = played;
        sh.scr = UI_SCR_FOLDERS; sh.sub = 0; depth = 0; root_n = 0;
        sh.sel[UI_SCR_FOLDERS] = sh.first[UI_SCR_FOLDERS] = 0;
        ev(UI_EV_TRACK, 0);
        CHECK(step() >= 1);
        static uint16_t was[W * H];
        memcpy(was, fa, sizeof was);
        ev(UI_EV_OK, 0); ev(UI_EV_DOWN, 0); ev(UI_EV_UP, 0);
        step();
        CHECK(!depth && played == p0 && sh.scr == UI_SCR_FOLDERS && sh.sel[UI_SCR_FOLDERS] == 0);
        CHECK(!memcmp(was, fa, sizeof was));
        /* the player's page with no track: every state, a folder that did not open among them (M-066) */
        static const struct { uint8_t state, tracks, fail; int8_t playing, says; } pg[] = {
            { PL_ST_PAUSED, 0, PL_OPEN_OK, -1, 0 },          /* just started */
            { PL_ST_PAUSED, 0, PL_OPEN_FOLDER, -1, 1 },      /* the first folder asked for does not open */
            { PL_ST_PAUSED, 0, PL_OPEN_VOLUME, -1, 2 },
            { PL_ST_STOPPED, 0, PL_OPEN_FOLDER, -1, 1 },     /* the same after a track played */
            { PL_ST_STOPPED, 0, PL_OPEN_VOLUME, -1, 2 },
            { PL_ST_STOPPED, 0, PL_OPEN_OK, -1, 0 },         /* a folder without music */
            { PL_ST_PLAYING, 0, PL_OPEN_FOLDER, -1, 1 },
            { PL_ST_CARD_OUT, 0, PL_OPEN_OK, -1, 0 },        /* the card pulled: its own message, not this one */
            { PL_ST_CARD_OUT, 9, PL_OPEN_OK, 0, 0 },
            { PL_ST_PAUSED, 9, PL_OPEN_OK, 0, 0 },
            { PL_ST_PLAYING, 9, PL_OPEN_OK, 1, 0 } };
        for (unsigned i = 0; i < sizeof pg / sizeof pg[0]; i++) {
            struct pl_status ps = { .state = pg[i].state, .tracks = pg[i].tracks, .open_fail = pg[i].fail };
            const char *m = now_open_fail(&ps);
            CHECK(now_playing(&ps) == pg[i].playing);
            CHECK(!m == !pg[i].says && (!m || !strcmp(m, pg[i].says == 1 ? "This folder can't be read"
                                                                         : "The storage can't be read")));
        }
        sh.folder_empty = "Can't read this folder";   /* (M-066) */
        ev(UI_EV_TRACK, 0);
        CHECK(step() >= 1 && memcmp(was, fa, sizeof was));
        sh.folder_empty = 0;
        ev(UI_EV_TRACK, 0);
        step();
        CHECK(!memcmp(was, fa, sizeof was));
        root_n = 3;
        ev(UI_EV_TRACK, 0);
        CHECK(step() >= 1 && memcmp(was, fa, sizeof was));
        sh.scr = s0; sh.sub = sub0; depth = d0;
        sh.sel[UI_SCR_FOLDERS] = sel0; sh.first[UI_SCR_FOLDERS] = f0;
        ev(UI_EV_TRACK, 0);
        step();
    }
    {   /* Nothing playing (L-16): the message under its own heading, not "Can't play" */
        struct ui_msg_line ln[UI_MSG_LINES];
        struct ui_now m = now;
        m.problem = "Choose a track in Folders"; m.fix = 0; m.msg_head = "Nothing playing";
        CHECK(ui_scr_now_msg(&sh.u, &m, ln) == 2 && (ln[0].s[0] == 'N') && ln[1].s[0] == 'C' && !ln[1].dim);
        m.msg_head = 0;
        CHECK(ui_scr_now_msg(&sh.u, &m, ln) == 2 && ln[0].s[0] == 'C');
    }
    {   /* Settings > Text size (F-5): refused while the image's Large strikes are missing; with them, the Large roles
           and the next row height, and back */
        char b[UI_VAL_MAX];
        struct ui_prefs r;
        ui_prefs_defaults(&r);
        ui_shell_init(&sh, &ca, inset, 62, &r, &ops, &now);
        ui_scene_init(&scene, &cost);
        step();
        menu_go(3);
        ev(UI_EV_OK, 0); step();                 /* Settings */
        for (int i = 0; i < UI_SET_TEXT; i++) { ev(UI_EV_DOWN, 0); step(); }
        CHECK(sh.sel[UI_SCR_SETTINGS] == UI_SET_TEXT);
        const struct ui_type *ty0 = sh.u.ty;
        ev(UI_EV_OK, 0);
        step();
        ui_shell_setting_value(&sh, UI_SET_TEXT, b, sizeof b);
        CHECK(sh.p.text_size == 0 && strcmp(b, "Normal") == 0 && sh.u.ty == ty0);   /* no strikes: stays Normal */
        ui_shell_large_ok(&sh, 1);                /* (Normal still: nothing on the screen changes) */
        step();
        ev(UI_EV_OK, 0);
        CHECK(step() == 2);                      /* the whole screen in the larger text */
        ui_shell_setting_value(&sh, UI_SET_TEXT, b, sizeof b);
        CHECK(sh.p.text_size == 1 && strcmp(b, "Large") == 0);
        CHECK(sh.u.ty == &sh.u.t->type_large[0] || sh.u.ty == &sh.u.t->type_large[1]);
        CHECK(sh.u.ty->body->size > ty0->body->size && sh.u.ty->title == ty0->title);   /* (the bars keep theirs) */
        ui_shell_large_ok(&sh, 0);               /* the strikes gone (a damaged image file): Normal, setting kept */
        step();
        ui_shell_setting_value(&sh, UI_SET_TEXT, b, sizeof b);
        CHECK(sh.p.text_size == 1 && strcmp(b, "Normal") == 0 && sh.u.ty == ty0);
        ui_shell_large_ok(&sh, 1);
        step();
        CHECK(sh.u.ty != ty0);
        ev(UI_EV_OK, 0);                         /* back to Normal */
        step();
        CHECK(sh.p.text_size == 0 && sh.u.ty == ty0);
        ui_shell_large_ok(&sh, 0);
        step();
    }
    {   /* the EQ row's note (L-13): the player's reason after a chosen preset, never after Off, and never cut: every
           preset (and Bands, Custom) with each reason and format name, "this file" when the format has none */
        char b[UI_VAL_MAX], want[64];
        uint8_t eq0 = sh.p.eq;
        static const char *const notes[] = { "off (DSD)", "off", "reduced" };
        for (unsigned e = 1; e <= UI_EQ_CUSTOM; e++)
            for (unsigned k = 0; k < sizeof notes / sizeof notes[0]; k++) {
                if (e >= UI_EQ_PRESETS && e != UI_EQ_BANDS && e != UI_EQ_CUSTOM) continue;
                sh.p.eq = (uint8_t)e;
                sh.eq_note = notes[k];
                ui_shell_setting_value(&sh, UI_SET_EQ, b, sizeof b);
                snprintf(want, sizeof want, "%s \xc2\xb7 %s",
                         e < UI_EQ_PRESETS ? ui_eq_presets[e].name : e == UI_EQ_BANDS ? "Bands" : "Custom", notes[k]);
                CHECK(strcmp(b, want) == 0);
                for (int th = 0; th < UI_THEMES; th++)    /* and it fits beside its label in every text set (M-048) */
                    for (int k2 = 0; k2 < 4; k2++) {
                        struct ui u2 = sh.u;
                        struct ui_box in = { ui_m.l + 4, 0, 295 - ui_m.l - 4, 239 }, *bx = ui_themes[th].retro ? &in : 0;
                        struct ui_lgeom g;
                        u2.t = &ui_themes[th];
                        u2.ty = k2 < 2 ? &u2.t->type[k2] : &u2.t->type_large[k2 - 2];
                        ui_list_geom(&u2, 7, 24, ui_m.row_h[1], bx, 16, &g);
                        int tx = g.la + (bx ? 2 * ui_m.s + u2.t->icons->line_h : ui_m.pad);
                        for (char *q = b; bx && *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
                        CHECK(ui_text_width(u2.ty->label, "EQ") + ui_m.value_gap + ui_text_width(u2.ty->caption, b) <=
                              g.ra - ui_m.pad - tx);
                        if (fails == 1) fprintf(stderr, "th %d set %d: %s, %d..%d\n", th, k2, b, tx, g.ra);
                    }
            }
        sh.eq_note = 0;
        for (int i = 0; i < UI_SET_ROWS; i++)    /* every settings row: its label whole beside each value it can have */
            for (int step_ = 0; step_ < 12; step_++) {
                for (int th = 0; th < UI_THEMES; th++)
                    for (int k2 = 0; k2 < 4; k2++) {
                        struct ui u2 = sh.u;
                        struct ui_box in = { ui_m.l + 4, 0, 295 - ui_m.l - 4, 239 }, *bx = ui_themes[th].retro ? &in : 0;
                        struct ui_lgeom g;
                        char l[32];
                        u2.t = &ui_themes[th];
                        u2.ty = k2 < 2 ? &u2.t->type[k2] : &u2.t->type_large[k2 - 2];
                        ui_list_geom(&u2, 7, 24, ui_m.row_h[1], bx, UI_SET_ROWS, &g);
                        int tx = g.la + (bx ? 2 * ui_m.s + u2.t->icons->line_h : ui_m.pad);
                        ui_shell_setting_value(&sh, i, b, sizeof b);
                        snprintf(l, sizeof l, "%s", sh.asked == i ? "Hearing risk" : ui_set_labels[i]);
                        for (char *q = b; bx && *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
                        for (char *q = l; bx && *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
                        int need = ui_text_width(u2.ty->label, l) + ui_m.value_gap + ui_text_width(u2.ty->caption, b);
                        CHECK(need <= g.ra - ui_m.pad - tx);
                        if (need > g.ra - ui_m.pad - tx)
                            fprintf(stderr, "CUT th %d set %d: %s | %s by %d\n", th, k2, l, b, need - (g.ra - ui_m.pad - tx));
                    }
                if (i == UI_SET_ABOUT || i == UI_SET_READ || i == UI_SET_COVERS || i == UI_SET_POWER || i == UI_SET_KEYS || i == UI_SET_LONG || i == UI_SET_EQB) break;
                sh.sel[UI_SCR_SETTINGS] = i;
                ev(UI_EV_RIGHT, 0);
                step();
            }
        for (int i = 0; i < UI_KEY_ROWS(0) + UI_KEY_ROWS(1); i++)   /* and every row of Keys and Long press, beside each action */
            for (unsigned a = 1; a <= UI_ACT_TRACK; a++) {
                int lng = i >= UI_KEY_ROWS(0), k = lng ? i - UI_KEY_ROWS(0) : i;
                struct ui_shell s2 = sh;
                if (k < UI_KEY_ROWS(lng) - 1) (lng ? s2.p.keylong + 2 : s2.p.keymap)[k] = (uint8_t)a;
                ui_shell_key_value(&s2, lng, k, b, sizeof b);
                for (int th = 0; th < UI_THEMES; th++)
                    for (int k2 = 0; k2 < 4; k2++) {
                        struct ui u2 = sh.u;
                        struct ui_box in = { ui_m.l + 4, 0, 295 - ui_m.l - 4, 239 }, *bx = ui_themes[th].retro ? &in : 0;
                        struct ui_lgeom g;
                        char l[32], v2[UI_VAL_MAX];
                        u2.t = &ui_themes[th];
                        u2.ty = k2 < 2 ? &u2.t->type[k2] : &u2.t->type_large[k2 - 2];
                        ui_list_geom(&u2, 7, 24, ui_m.row_h[1], bx, UI_KEY_ROWS(lng), &g);
                        int tx = g.la + (bx ? 2 * ui_m.s + u2.t->icons->line_h : ui_m.pad);
                        snprintf(l, sizeof l, "%s", ui_key_label(lng, k));
                        snprintf(v2, sizeof v2, "%s", b);
                        for (char *q = v2; bx && *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
                        for (char *q = l; bx && *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;
                        int need = ui_text_width(u2.ty->label, l) + ui_m.value_gap + ui_text_width(u2.ty->caption, v2);
                        CHECK(need <= g.ra - ui_m.pad - tx);
                        if (need > g.ra - ui_m.pad - tx)
                            fprintf(stderr, "CUT th %d set %d: %s | %s by %d\n", th, k2, l, v2, need - (g.ra - ui_m.pad - tx));
                    }
            }
        sh.p.eq = 0;
        sh.eq_note = notes[0];
        ui_shell_setting_value(&sh, UI_SET_EQ, b, sizeof b);
        CHECK(strcmp(b, "Off") == 0);
        sh.p.eq = 1;
        sh.eq_note = "";
        ui_shell_setting_value(&sh, UI_SET_EQ, b, sizeof b);
        CHECK(strcmp(b, "Bass") == 0);
        sh.eq_note = 0;
        sh.p.eq = eq0;
    }
    {   /* parts the image doesn't have: no row for them, though an EQ and Large text are stored; every row that is left
           does what its name says */
        struct ui_prefs r;
        ui_prefs_defaults(&r);
        r.eq = 1; r.text_size = 1;
        now.volume = 0;
        ui_shell_init(&sh, &ca, inset, 62, &r, &ops, &now);
        ui_scene_init(&scene, &cost);
        int all = 0, left = 0, trk[2];
        while (ui_shell_setting_at(&sh, all) >= 0) all++;
        sh.scr = UI_SCR_SETTINGS;
        for (int i = 0; ui_shell_setting_at(&sh, i) >= 0; i++)
            if (ui_shell_setting_at(&sh, i) == UI_SET_KEYS) sh.sel[UI_SCR_SETTINGS] = i;
        ui_shell_lacks(&sh, UI_SHELL_NO_EQ | UI_SHELL_NO_LARGE);
        CHECK(step() == 2 && ui_shell_setting_at(&sh, sh.sel[UI_SCR_SETTINGS]) == UI_SET_KEYS);   /* the same row stays */
        for (; ui_shell_setting_at(&sh, left) >= 0; left++) {
            int id = ui_shell_setting_at(&sh, left);
            CHECK(id != UI_SET_EQ && id != UI_SET_EQB && id != UI_SET_TEXT);
        }
        CHECK(left == all - 3);
        for (int k = 0; k < 2 * left; k++) {     /* round the list: never on a row that isn't there */
            ev(UI_EV_DOWN, 0); step();
            CHECK(sh.sel[UI_SCR_SETTINGS] >= 0 && sh.sel[UI_SCR_SETTINGS] < left);
        }
        CHECK(sh.p.eq == 1 && sh.p.text_size == 1);   /* kept for an image that has them */
        for (int no = 0; no < 2; no++) {         /* the track menu: its last row stays Show in Folders */
            ui_shell_lacks(&sh, no ? UI_SHELL_NO_EQ : 0u);
            sh.scr = UI_SCR_TRACK; sh.sel[UI_SCR_TRACK] = sh.first[UI_SCR_TRACK] = 0;
            sh.dirty = UI_DIRTY_ALL;
            step();
            int n = 1, eq1 = sh.p.eq;
            for (ev(UI_EV_DOWN, 0); sh.sel[UI_SCR_TRACK] && n < 9; n++) ev(UI_EV_DOWN, 0);
            trk[no] = n;
            for (int i = 0; i < n; i++) {        /* Right on each row: only an EQ row steps the EQ */
                ev(UI_EV_RIGHT, 0);
                if (sh.scr != UI_SCR_TRACK) { sh.scr = UI_SCR_TRACK; sh.sel[UI_SCR_TRACK] = i; }
                ev(UI_EV_DOWN, 0);
            }
            CHECK((sh.p.eq != eq1) == !no);
            step();
        }
        CHECK(trk[1] == trk[0] - 1);
    }
    fprintf(stderr, "%s %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
