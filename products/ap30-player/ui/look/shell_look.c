/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The shell's screens in the player's look. See munix/ui_shell_view.h and munix/ui_look_scene.h. */
#include "munix/ui_look_scene.h"
#include "munix/ui_shell_view.h"

int ui_shell_rows(struct ui_shell *sh) { (void)sh; return LK_LIST_ROWS; }
unsigned ui_shell_fixed(void) { return 1u; }
int ui_shell_has_az(void) { return 1; }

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
        add(&f, sh, UI_KEY_FN, "SONG");
    } else if (sh->scr == UI_SCR_NOW) {
        name = "Song";
        if (now->problem) lk_sc_msg(sc, u, now->msg_head ? now->msg_head : "Can't play", now->problem, now->fix);
        else lk_sc_song(sc, u, now);
        add(&f, sh, UI_KEY_B, "BACK");
        if (!now->problem && now->playing >= 0) add(&f, sh, UI_KEY_A, now->playing ? "PAUSE" : "PLAY");
    } else if (w.msg) {
        lk_sc_msg(sc, u, w.m.msg_head, w.m.problem, w.m.fix);
        add(&f, sh, UI_KEY_B, "BACK");
        if (w.msg == 2) add(&f, sh, UI_KEY_A, "TRY AGAIN");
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
        lk_sc_list(sc, u, w.it, w.n, w.sel - w.first, w.first, marked(&w), now);
        if (w.can_az) add(&f, sh, UI_KEY_LEFT, "A-Z");     /* (then no room for Back, which is the same everywhere) */
        else add(&f, sh, UI_KEY_B, "BACK");
        if (w.sel >= w.first && !(sh->scr == UI_SCR_SETTINGS && sh->sub == UI_SUB_ABOUT)) {
            const struct ui_lib_ops *l = sh->scr == UI_SCR_LIB && sh->ops ? sh->ops->lib : 0;
            const char *t[2];
            int no = l && l->why && w.total && l->why(l->ctx, w.sel, t);
            unsigned ic = w.it[w.sel - w.first].icon;
            int song = (sh->scr == UI_SCR_LIB || sh->scr == UI_SCR_FOLDERS) && (ic == UI_ICON_NOTE || ic == UI_ICON_PLAY);
            add(&f, sh, UI_KEY_A, no ? "WHY" : song ? "PLAY" : sh->scr == UI_SCR_SETTINGS || (sh->scr == UI_SCR_TRACK && w.val[w.sel - w.first][0]) ? "CHANGE" : "OPEN");
        }
        add(&f, sh, UI_KEY_FN, "SONG");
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
        lk_sc_bands(sc, u, name, now, f.h, f.n);
        if (w.popup) lk_sc_volume(sc, u, w.popup);
        else if (sh->say) lk_sc_note(sc, u, sh->say, sh->say_why);
        else if (w.near_n) lk_sc_letters(sc, u, w.near, w.near_n, w.near_at);
    }
    return ui_shell_commit(sh, sc);
}
