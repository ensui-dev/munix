/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's screens as scene builders: each adds the nodes of one screen to a scene begun by the caller, in the
 * painting order of the matching ui_scr_* function, so a full paint gives the same pixels. The caller commits.
 */
#ifndef MUNIX_UI_SCENES_H
#define MUNIX_UI_SCENES_H

#include "munix/ui_scene.h"
#include "munix/ui_screens.h"

void ui_sc_menu(struct ui_scene *s, struct ui *u, int sel, const struct ui_now *now);
void ui_sc_list(struct ui_scene *s, struct ui *u, const char *title, const struct ui_item *items, int n, int sel,
                int first, int total, int row_size, const struct ui_now *now);
void ui_sc_now(struct ui_scene *s, struct ui *u, const struct ui_now *now, int layout);
/* the volume overlay over the screen built so far (UI backlog L-9; add it last) */
void ui_sc_volume(struct ui_scene *s, struct ui *u, unsigned vol);
void ui_sc_letter(struct ui_scene *s, struct ui *u, unsigned ch);

#endif
