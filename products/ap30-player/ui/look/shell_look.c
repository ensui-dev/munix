/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The shell's screens in the player's look. See munix/ui_shell_view.h and munix/ui_look_scene.h. */
#include "munix/ui_look_scene.h"
#include "munix/ui_shell_view.h"

int ui_shell_rows(struct ui_shell *sh)
{
    const char *t[2];
    if (sh->scr == UI_SCR_LIB && ui_shell_help(sh, t)) return LK_HELP_ROWS;
    return sh->scr == UI_SCR_TRACK ? LK_ROWS : sh->scr == UI_SCR_SETTINGS && (sh->sub == UI_SUB_BT || (sh->grp && !sh->sub)) ? LK_HELP_ROWS : LK_LIST_ROWS;
}

/* the foot names a key by what it does now: Settings > Keys can give an action to another key. A key without a place in
   the foot (Up, Down, or none) is not named */
struct foot { struct lk_hint h[LK_KEYS]; int n; };
static void add(struct foot *f, const struct ui_shell *sh, unsigned action, const char *act)
{
    static const struct { uint8_t key, sign; } at[] = { { UI_KEY_A, LK_A }, { UI_KEY_B, LK_B }, { UI_KEY_FN, LK_FN },
                                                        { UI_KEY_PLAY, LK_PLAY }, { UI_KEY_LEFT, LK_LEFT },
                                                        { UI_KEY_RIGHT, LK_RIGHT } };
    int k = -1;
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++)
        if (ui_key_action(&sh->p, at[i].key) == action && (k < 0 || at[i].key == action)) k = at[i].sign;
    if (k >= 0 && f->n < LK_KEYS) f->h[f->n++] = (struct lk_hint){ (uint8_t)k, act };
}

static int marked(const struct ui_shell_view *w)     /* files, folders or songs: a column says which one plays */
{
    for (int i = 0; i < w->n; i++)
        if (w->it[i].icon == UI_ICON_PLAY || w->it[i].icon == UI_ICON_NOTE || w->it[i].icon == UI_ICON_FOLDER) return 1;
    return 0;
}

static void menu(struct ui_scene *sc, struct ui *u, const struct ui_shell *sh, int sel)
{
    const struct ui_item it[4] = { { UI_ICON_NONE, 1, "Now playing", 0, { 0, 0 } }, { UI_ICON_NONE, 1, "Folders", 0, { 0, 0 } },
        { UI_ICON_NONE, u->library != 0, "Library", u->library ? 0 : "Not in this version", { 0, 0 } },
        { UI_ICON_NONE, 1, "Settings", 0, { 0, 0 } } };
    lk_sc_list(sc, u, it, 4, sel, 0, 0, sh->now);
}

int ui_shell_draw_scene(struct ui_shell *sh, struct ui_scene *sc)
{
    struct ui_shell_view w;
    struct ui *u = &sh->u;
    const struct ui_now *now = sh->now;
    struct foot f = { { { 0, 0 } }, 0 };
    const char *name;
    char az[sizeof " A-Z" + 32];
    int count;
    if (!ui_shell_view(sh, &w)) return 0;
    name = w.title;
    count = (w.popup & UI_VOL_RESUME(0, 0)) != 0;
    ui_scene_begin(sc, now->problem && sh->scr == UI_SCR_NOW ? ui_hash_u32(w.epoch, 2u) : w.epoch);
    if (sh->scr == UI_SCR_MENU) {
        name = "Home";
        menu(sc, u, sh, w.sel);
        if (w.sel != 2 || u->library) add(&f, sh, UI_KEY_A, "OPEN");      /* (no library in this version: nothing to open) */
        if (w.fn) add(&f, sh, UI_KEY_FN, w.fn);
    } else if (sh->scr == UI_SCR_NOW) {
        name = now->playing ? "Song" : sh->soon ? "One moment" : "Paused";
        if (now->problem) lk_sc_msg(sc, u, now->msg_head ? now->msg_head : "Can't play", now->problem, now->fix);
        else lk_sc_song(sc, u, now);
        add(&f, sh, UI_KEY_FN, "HOME");
        if (now->playing) add(&f, sh, UI_KEY_B, "BACK");     /* (paused, Play is named: no room for both) */
        if (!now->problem && !now->playing) add(&f, sh, UI_KEY_PLAY, "PLAY");
        if (!now->problem && now->playing >= 0) add(&f, sh, UI_KEY_A, "MORE");
    } else if (w.msg) {
        lk_sc_home(sc, u, w.m.msg_head, w.m.problem, w.m.fix, w.done, w.wait, w.it, w.n, w.on_song ? LK_SEL_SONG : w.sel - w.first, now);
        if (w.n) add(&f, sh, UI_KEY_A, !w.on_song && w.it[w.sel - w.first].enabled & UI_ITEM_DOES ? "START" : "OPEN");
        if (!w.home) add(&f, sh, UI_KEY_B, "BACK");
        if (!w.home || w.fn) add(&f, sh, UI_KEY_FN, w.home ? w.fn : "HOME");
    } else if (w.eq) {
        lk_sc_eq(sc, u, w.val[0], w.val[1], ui_eq_labels, w.eq_g, w.eq - 1);
        add(&f, sh, UI_KEY_FN, "HOME");
        add(&f, sh, UI_KEY_B, "BACK");
        add(&f, sh, UI_KEY_A, "PRESET");
    } else if (w.find) {
        name = "Search";
        lk_sc_find(sc, u, w.find - 1, w.find_text, w.find_kana, w.it, w.n, w.find_none);
        add(&f, sh, UI_KEY_FN, "HOME");
        add(&f, sh, UI_KEY_B, w.find_text[0] ? "ERASE" : "BACK");
        add(&f, sh, UI_KEY_A, "TYPE");
    } else if (w.az) {
        const struct ui_item *i = w.n ? &w.it[0] : 0;
        (void)ui_put(az, sizeof az, ui_put(az, sizeof az - 4u, 0, name), " A-Z");
        name = az;
        /* what goes with the name where it tells names apart (the artist), or why it can't be played */
        lk_sc_az(sc, u, w.az - 1, w.az_has, w.az_kana, i ? i->label : 0, i && (!(i->enabled & 1u) || i->enabled & UI_ITEM_YIELD) ? i->value : 0,
                 w.az_count);
        add(&f, sh, UI_KEY_B, "CLOSE");
        if (i) add(&f, sh, UI_KEY_A, "GO");
    } else {
        const char *help[2];
        if (sh->scr == UI_SCR_TRACK) {
            if (now->title && now->title[0]) name = now->title;
            lk_sc_options(sc, u, w.it, w.n, w.sel - w.first, now);
        } else if (w.page) lk_sc_help(sc, u, w.it, w.n, w.sel - w.first, w.first, w.page_help, 0, 0, 0);
        else if (ui_shell_help(sh, help)) lk_sc_help(sc, u, w.it, w.n, w.sel - w.first, w.first, help, w.side, w.side_n, w.side_at);
        else lk_sc_list(sc, u, w.it, w.n, w.on_song ? LK_SEL_SONG : w.sel - w.first, w.first, marked(&w), now);
        if (w.can_az) add(&f, sh, UI_KEY_LEFT, "A-Z");     /* (four names don't fit: Back goes, B is one step back everywhere) */
        else if (w.can_side) add(&f, sh, UI_KEY_LEFT, "INFO");
        else if (!w.home) add(&f, sh, UI_KEY_B, "BACK");
        else if (w.can_find) add(&f, sh, UI_KEY_LEFT, "SEARCH");
        if (w.on_song) add(&f, sh, UI_KEY_A, "OPEN");
        if (w.page) {
            if (w.page_act) add(&f, sh, UI_KEY_A, w.page_act);
        } else if (w.sel >= w.first && !(sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_ABOUT)) {
            const char *t[2];
            int no = w.total && ui_shell_why(sh, t);
            unsigned ic = w.it[w.sel - w.first].icon;
            int song = (sh->scr == UI_SCR_LIB || sh->scr == UI_SCR_FOLDERS) && (ic == UI_ICON_NOTE || ic == UI_ICON_PLAY) &&
                       !(w.it[w.sel - w.first].enabled & UI_ITEM_OPENS);
            int off = sh->scr == UI_SCR_LIB && !(w.it[w.sel - w.first].enabled & 1u) && ui_shell_help(sh, help);
            int set = sh->scr == UI_SCR_SETTINGS && !sh->sub ? ui_shell_setting_at(sh, w.sel) : -1;
            const char *act = off ? 0 : no ? "WHY" : song ? "PLAY" : "OPEN";
            if (sh->scr == UI_SCR_SETTINGS && sh->sub) act = sh->sub == UI_SUB_THEME ? "USE" : "CHANGE";
            else if (set == UI_SET_READ) act = w.it[w.sel - w.first].enabled & UI_ITEM_DOES ? "START" : 0;       /* (it reads already) */
            else if (set == UI_SET_POWER) act = "OFF";
            else if (set >= 0 && !w.it[w.sel - w.first].enabled) act = 0;                /* (the line below says why) */
            else if (set == UI_SET_LOADER) act = "RESTART";
            else if (set >= 0 && set != UI_SET_THEME && set != UI_SET_EQ && set != UI_SET_EQB && set != UI_SET_KEYS && set != UI_SET_LONG && set != UI_SET_ABOUT) act = "CHANGE";
            else if (sh->scr == UI_SCR_TRACK && !no && w.val[w.sel - w.first][0] && !(w.it[w.sel - w.first].enabled & UI_ITEM_OPENS)) act = "CHANGE";
            if (act) add(&f, sh, UI_KEY_A, act);
        }
        if (!w.home) add(&f, sh, UI_KEY_FN, "HOME");
        else if (w.fn) add(&f, sh, UI_KEY_FN, w.fn);
    }
    if (count) {                                 /* one key answers: the one that means Back */
        char say[] = "Music plays in 0 s";
        say[sizeof say - 4] = (char)('0' + (w.popup & 0xFFu) % 10u);
        f.n = 0;
        add(&f, sh, UI_KEY_B, "STAY PAUSED");
        lk_sc_bands(sc, u, name, now, f.h, f.n);
        lk_sc_note(sc, u, say, "USB mutes sound briefly");
    } else {
        if (sh->say && !w.popup) {
            f.n = 0;
            add(&f, sh, UI_KEY_B, "CLOSE");
        }
        if (w.adj) {                             /* a level on its sheet: OK is done; the question of a loud one: yes or no */
            f.n = 0;
            if (sh->asked && !w.dim) add(&f, sh, UI_KEY_B, "NO");
            if (w.dim) add(&f, sh, w.dim == 1 ? UI_KEY_LEFT : UI_KEY_RIGHT, w.dim == 1 ? "KEEP" : "BACK");    /* (where the other one is) */
            add(&f, sh, UI_KEY_A, w.dim ? "CHOOSE" : sh->asked ? "YES" : "DONE");
        }
        lk_sc_bands(sc, u, name, now, f.h, f.n);
        if (w.popup) lk_sc_volume(sc, u, w.popup, now->out);
        else if (w.dim) {                        /* a brightness some can't see: keep it, or back to the old one, which counts down */
            char q[24], b[32];
            (void)ui_put(q, sizeof q, ui_put(q, sizeof q, ui_put(q, sizeof q, 0, "Keep "), w.adj_text), "?");
            unsigned n = ui_put_num(b, sizeof b, ui_put(b, sizeof b, 0, "Back to "), sh->adj_from, 1);
            (void)ui_put_num(b, sizeof b, ui_put(b, sizeof b, n, " %   "), sh->dim_s, 1);
            lk_sc_ask(sc, u, q, "Hard to see in bright light", "Keep", b, w.dim == 1);
        }
        else if (w.adj) lk_sc_level(sc, u, w.adj, w.adj_text, w.adj_level);
        else if (sh->say) lk_sc_note(sc, u, sh->say, sh->say_why);
        else if (w.near_n) lk_sc_letters(sc, u, w.near, w.near_n, w.near_at);
    }
    return ui_shell_commit(sh, sc);
}
