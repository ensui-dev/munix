/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The full screens shown while no app runs (UI backlog S-9; specs ui.md): start-up, switching off, charging. Drawn
 * whole in one call, with no state kept, so the system's own task can draw them before the UI is loaded and after it
 * ended.
 */
#ifndef MUNIX_UI_CARD_H
#define MUNIX_UI_CARD_H

#include "munix/ui_themefile.h"

enum ui_card { UI_CARD_BOOT, UI_CARD_OFF, UI_CARD_CHARGE };

/* the screen over all of c. t: the built-in theme (a theme file's base: its fonts). thm: a theme file whose two parts
   were both checked (ui_thm_open, ui_thm_screens), or NULL for t's own look. name: the product's, shown by the
   built-in themes and by a file without marks. pct: the battery, for UI_CARD_CHARGE; < 0: not known (neither number nor meter) */
void ui_card(struct ui_canvas *c, const struct ui_theme *t, const struct ui_thm *thm, enum ui_card kind,
             const char *name, int pct);

#endif
