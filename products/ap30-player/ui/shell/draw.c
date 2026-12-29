/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The shell's screens as ui/screens and ui/scenes draw them, in any theme of the kit. See munix/ui_shell_view.h. */
#include "munix/ui_scenes.h"
#include "munix/ui_nodes.h"
#include "munix/ui_shell_view.h"

/* the row height index: the row size, one step up with Large text (F-5: the larger text keeps its spacing) */
static int row_size(const struct ui_shell *sh) { return sh->p.density + (sh->p.text_size && sh->large_ok); }
int ui_shell_rows(struct ui_shell *sh) { return ui_list_rows_visible(&sh->u, row_size(sh)); }
unsigned ui_shell_fixed(void) { return 0u; }
int ui_shell_has_az(void) { return 0; }

/* without lists the library says why where its title stands */
static const char *title(const struct ui_shell_view *w)
{
    return w->msg && w->m.msg_head && w->m.msg_head[0] ? w->m.msg_head : w->title;
}

int ui_shell_draw(struct ui_shell *sh)
{
    struct ui_shell_view w;
    struct ui *u = &sh->u;
    if (!ui_shell_view(sh, &w)) return 0;
    switch (sh->scr) {
    case UI_SCR_MENU: ui_scr_menu(u, w.sel, sh->now); break;
    case UI_SCR_NOW: ui_scr_now(u, sh->now, sh->p.np_layout); break;
    default:
        ui_scr_list(u, title(&w), w.it, w.n, w.sel - w.first, w.first, w.total, row_size(sh), sh->now);
        break;
    }
    if (w.popup) ui_volume_overlay(u, w.popup);
    else if (sh->letter) ui_letter_overlay(u, sh->letter);
    sh->full++;
    ui_shell_drawn(sh, (struct ui_box){ 0, 0, sh->c->w - 1, sh->c->h - 1 });
    return 2;
}

/* the same through a scene (ui/scene): the whole screen is rebuilt from the state on any change, and only what differs
   from the last build is painted and reported (specs ui.md § Declarative updates) */
int ui_shell_draw_scene(struct ui_shell *sh, struct ui_scene *sc)
{
    struct ui_shell_view w;
    struct ui *u = &sh->u;
    if (!ui_shell_view(sh, &w)) return 0;
    ui_scene_begin(sc, w.epoch);
    switch (sh->scr) {
    case UI_SCR_MENU: ui_sc_menu(sc, u, w.sel, sh->now); break;
    case UI_SCR_NOW: ui_sc_now(sc, u, sh->now, sh->p.np_layout); break;
    default:
        ui_sc_list(sc, u, title(&w), w.it, w.n, w.sel - w.first, w.first, w.total, row_size(sh), sh->now);
        break;
    }
    if (w.popup) ui_sc_volume(sc, u, w.popup);   /* last: over the screen (L-9) */
    else if (sh->letter) ui_sc_letter(sc, u, sh->letter);
    return ui_shell_commit(sh, sc);
}
