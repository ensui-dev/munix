/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The UI shell (alpha gate A-3; D-025, D-026, D-028, D-030): owns the screens (ui/screens), turns input events into
 * navigation, takes the folder browser's data and playback from its owner through callbacks, keeps the user's
 * settings through the settings service, and redraws only what changed:
 *   a selection move = two list rows; a second of playback = Now playing's progress band, or the now-playing bar;
 *   the battery = the status bar; a theme, font or row-size change, a new screen or folder = the whole screen.
 * Partial redraws give exactly the pixels a full redraw would (host-tested). Generic: names no board or product;
 * the events come from the product's key map (D-025: Play = play / pause, the wheel = volume or list scrolling).
 */
#ifndef MUNIX_UI_SHELL_H
#define MUNIX_UI_SHELL_H

#include <stdint.h>
#include "munix/ui.h"
#include "munix/ui_screens.h"
#include "munix/settings.h"

enum ui_ev {
    UI_EV_UP = 1, UI_EV_DOWN, UI_EV_LEFT, UI_EV_RIGHT, UI_EV_OK, UI_EV_BACK, UI_EV_PLAY,
    UI_EV_WHEEL,                                 /* arg: detents, + = up / louder */
    UI_EV_TICK,                                  /* the play position moved (the owner updated now->elapsed) */
    UI_EV_TRACK,                                 /* a new track or new tags (now updated) */
    UI_EV_STATE,                                 /* playing / paused changed */
    UI_EV_BATTERY,                               /* now->battery changed */
};

enum ui_scr { UI_SCR_MENU, UI_SCR_FOLDERS, UI_SCR_NOW, UI_SCR_SETTINGS, UI_SCRS };

struct ui_shell_ops {
    void *ctx;
    /* the folder browser: the current folder's title, its rows, a row's content */
    const char *(*folder_title)(void *ctx);
    int (*folder_count)(void *ctx);
    void (*folder_item)(void *ctx, int i, struct ui_item *it, char *label, unsigned lsz, char *value, unsigned vsz);
    int (*folder_open)(void *ctx, int i);        /* 0 nothing, 1 entered a folder, 2 started playing */
    int (*folder_up)(void *ctx);                 /* 0 = already at the top */
    /* playback; the owner updates the ui_now and sends UI_EV_STATE / UI_EV_TRACK */
    void (*play_pause)(void *ctx);
    void (*skip)(void *ctx, int dir);            /* +1 next, -1 previous */
    void (*volume)(void *ctx, int detents);
    /* a setting changed: apply what is outside the UI (screen-off time, backlight, ...) */
    void (*apply)(void *ctx, const struct set_values *v);
};

#define UI_DIRTY_ALL      1u
#define UI_DIRTY_STATUS   2u
#define UI_DIRTY_NOWBAR   4u
#define UI_DIRTY_ROWS     8u                     /* rows row_a and row_b of the list */
#define UI_DIRTY_LIST     16u                    /* every visible row (the list scrolled) */
#define UI_DIRTY_PROGRESS 32u

struct ui_shell {
    struct ui u;
    struct ui_canvas *c;
    const uint8_t *inset;
    int inset_rows;
    struct settings *set;
    const struct ui_shell_ops *ops;
    struct ui_now *now;
    int scr, prev;
    int sel[UI_SCRS], first[UI_SCRS];
    uint32_t dirty;
    int row_a, row_b;
    uint32_t full, partial;                      /* draws, for the report */
    struct ui_box drawn[6];                      /* what the last ui_shell_draw drew (for the display's dirty areas) */
    int ndrawn;
};

/* set may be NULL (defaults, nothing kept) */
void ui_shell_init(struct ui_shell *sh, struct ui_canvas *c, const uint8_t *inset, int inset_rows,
                   struct settings *set, const struct ui_shell_ops *ops, struct ui_now *now);
void ui_shell_event(struct ui_shell *sh, enum ui_ev ev, int arg, uint32_t now_ms);
/* draws what the events left to draw; 0 nothing, 1 partial, 2 the whole screen. The boxes drawn are left in
   sh->drawn[0..ndrawn-1], for the owner to mark dirty in its display (disp_touch_rect). */
int ui_shell_draw(struct ui_shell *sh);
/* the same, through a scene (ui/scene, ui/scenes): any change rebuilds the screen's nodes, and only the pixels that
   differ from the last build are painted; the rectangles go to sh->drawn as above (at most UI_SCENE_RECTS) */
struct ui_scene;
int ui_shell_draw_scene(struct ui_shell *sh, struct ui_scene *sc);
/* the settings screen's rows (exposed for tests) */
int ui_shell_settings_rows(void);

#endif
