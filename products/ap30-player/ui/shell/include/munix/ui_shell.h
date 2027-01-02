/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The UI shell (alpha gate A-3; D-025, D-026, D-028, D-030): owns the screens (ui/screens), turns input events into
 * navigation, takes the folder browser's data and playback from its owner through callbacks, keeps the user's UI
 * preferences and hands every change to its owner (which stores them: the settings service in the base, SET_PUT in an
 * app; munix/ui_shell_settings.h maps them), and redraws only what changed:
 *   a selection move = two list rows; a second of playback = Now playing's progress band, or the now-playing bar;
 *   the battery = the status bar; a theme, font or row-size change, a new screen or folder = the whole screen.
 * Partial redraws give exactly the pixels a full redraw would (host-tested). Generic: names no board or product;
 * the events come from the product's key map (D-025: Play = play / pause, the wheel = volume or list scrolling).
 * Uses nothing but ui/core, ui/screens, ui/scene and ui/scenes, so it builds into the base or into the UI app.
 */
#ifndef MUNIX_UI_SHELL_H
#define MUNIX_UI_SHELL_H

#include <stdint.h>
#include "munix/ui.h"
#include "munix/ui_nav.h"
#include "munix/ui_screens.h"

enum ui_scr { UI_SCR_MENU, UI_SCR_FOLDERS, UI_SCR_NOW, UI_SCR_SETTINGS,
              UI_SCR_LIB,                        /* the library's lists (L-7) */
              UI_SCR_TRACK,                      /* the track menu, over the screen it was opened from (B-8) */
              UI_SCRS };

/* the user's UI preferences (the settings keys of storage.md § Settings keys: theme 0x0101, wheel 0x0102, font
   0x0107, density 0x0105, Now playing layout 0x0104, screen off 0x0130, backlight 0x0131) */
#define UI_THEME_NAMEC 16                        /* a theme file's short name with its end (UI_THM_NAME) */
struct ui_prefs {
    uint8_t theme;                               /* 0 dark, 1 light, 2 retro, 3 retro lcd (the product's themes) */
    uint8_t font;                                /* 0 smooth, 1 pixel */
    uint8_t density;                             /* rows: 0 compact, 1 normal, 2 large */
    uint8_t np_layout;                           /* Now playing: 0 cover left, 1 cover top */
    uint8_t wheel;                               /* 0 volume only, 1 volume + lists */
    uint8_t backlight;                           /* percent, UI_BL_MIN..100 */
    uint16_t screen_off_s;                       /* 0 = never */
    uint8_t eq;                                  /* an EQ preset (ui_eq_presets), UI_EQ_BANDS = the band editor's
                                                    gains below, UI_EQ_CUSTOM = bands set otherwise */
    int8_t eq_g[5];                              /* the band editor's gains, dB (UI_EQ_GAIN_MAX): ui_eq_bands */
    uint8_t keymap[8];                           /* per key (UI_KEY_UP .. UI_KEY_PLAY, index key - 1): the key whose
                                                    action it takes (Function's: Now playing) or UI_ACT_NONE,
                                                    0 = its own (the settings key's pairs). Also the player's
                                                    actions, UI_ACT_NEXT.. */
    uint8_t batt_pct;                            /* the battery percentage beside its icon (L-10), 0 off, 1 on */
    uint8_t text_size;                           /* 0 normal, 1 large (F-5; Large only while the image's Large
                                                    strikes are there: ui_shell_large_ok) */
    char theme_file[UI_THEME_NAMEC];             /* the theme file chosen (S-1), "": none. theme stays the built-in
                                                    one, shown while the file is not there */
    uint8_t vol_show;                            /* the volume shown as (L-14): 0 the level, 1 dB, 2 the level with a
                                                    percent sign (the settings key's values) */
    uint8_t vol_limit;                           /* the highest level the volume takes, 1..100 (L-14) */
    uint8_t keylong[8];                          /* per key, as keymap: the action of its long press (UI backlog B-7),
                                                    0 = as at first (ui_key_long: Function's opens the track menu, the
                                                    others none) */
    uint8_t cover_full;                          /* covers: 0 in the look's own shades, 1 in their colours */
};
/* the volume's limit at first, the loudest level before there was a limit: raising it past this needs a second OK */
#define UI_VOL_LIMIT_ASK 81u
/* Settings' rows, in their order: the look first (theme, font, text size, rows, Now playing, the battery percentage, the
   volume's form), then the volume's limit, the
   controls, the sound, the keys and their long presses, About, and Power off (only with ui_shell_ops.power_off) */
enum ui_set_row {
    UI_SET_THEME, UI_SET_FONT, UI_SET_TEXT, UI_SET_DENSITY, UI_SET_NOW, UI_SET_BATT, UI_SET_VSHOW, UI_SET_VLIMIT, UI_SET_WHEEL, UI_SET_SCREEN_OFF,
    UI_SET_BACKLIGHT, UI_SET_EQ, UI_SET_EQB, UI_SET_KEYS, UI_SET_LONG, UI_SET_READ, UI_SET_COVERS, UI_SET_ABOUT,
    UI_SET_POWER, UI_SET_BT /* (only in groups, with ui_shell_ops.bt) */, UI_SET_LOADER /* (only in groups, with ui_shell_ops.loader) */, UI_SET_ROWS
};
/* a list row's value, bytes with its NUL: the EQ row with its note (L-13), "Loudness \u00b7 off (DSD)", with room for a
   longer format name */
#define UI_VAL_MAX 40
/* the keys a UI can remap: UI_KEY_* (munix/ui_player.h); never Power (the power and kill-chord key) nor the wheel (its
   own setting) */
/* an action that is no key's own: the key does nothing. A code past the key codes, within the 1-31 the settings
   service takes */
#define UI_ACT_NONE 16u
/* the player's actions, for a short or a long press (UI backlog B-7) */
enum { UI_ACT_NEXT = 17, UI_ACT_PREV, UI_ACT_FWD, UI_ACT_BACK, UI_ACT_MUTE,
       UI_ACT_TRACK };                           /* the track menu; in it: back to the screen it was opened from (B-8) */
/* the track menu's rows */
enum ui_track_row { UI_TRK_FAV,                  /* (left out where the owner has no favourites) */
                    UI_TRK_REPEAT, UI_TRK_EQ, UI_TRK_OUT /* (ui_shell_ops.bt) */, UI_TRK_SHOW, UI_TRK_ROWS };
/* Repeat, in the order of its choices: stop after the last song; the list from its start again; this song */
enum { UI_REP_OFF = 0, UI_REP_LIST, UI_REP_SONG, UI_REP_N };
/* in the stored pairs a key's long press is the key's code + this. Up and Down have none: held, they scroll */
#define UI_KEY_LONG 16u
#define UI_KEYMAP_BYTES 32u                      /* the longest stored value (SETK_KEYMAP: 16 pairs) */
/* 1 when the map keeps Up, Down, OK (A) and Back (B) each on some key, so the UI stays usable */
int ui_keymap_ok(const uint8_t map[UI_KEYS]);
/* p's keymap and keylong as the settings key's pairs (SETK_KEYMAP: n x {u8 from, u8 to}); returns the byte count */
unsigned ui_keymap_pairs(const struct ui_prefs *p, uint8_t out[UI_KEYMAP_BYTES]);
/* stored pairs into p's keymap and keylong; a pair outside the known keys and actions is skipped, a short map without the
   needed actions is dropped (all keys their own) */
void ui_keymap_from_pairs(const uint8_t *b, unsigned n, struct ui_prefs *p);
/* the action physical key k takes: a key code (that key's own action) or UI_ACT_NONE */
static inline unsigned ui_key_action(const struct ui_prefs *p, unsigned k)
{
    return k >= 1u && k <= UI_KEYS && p->keymap[k - 1u] ? p->keymap[k - 1u] : k;
}
/* the action of key k's long press, 0: none */
static inline unsigned ui_key_long(const struct ui_prefs *p, unsigned k)
{
    unsigned a = k >= 1u && k <= UI_KEYS ? p->keylong[k - 1u] : 0u;
    return a == UI_ACT_NONE ? 0u : a ? a : k == UI_KEY_FN ? UI_ACT_TRACK : 0u;
}
#define UI_BL_MIN 1u
#define UI_BL_ASK 10                             /* a new brightness below this one is kept only after a question */
#define UI_DIM_LOOK_MS 2000u                     /* the time from the last step to the question */
#define UI_DIM_ASK_MS 15000u                     /* the time to answer */
#define UI_DIM_EARLY_MS 400u                     /* OK so soon after it came was meant for the sheet before */

/* EQ presets and the band editor (UI backlog B-1). The EQ's own form is the settings
 * key's block (SETK_EQ = what PL_DSP_SET takes for the EQ: u8 on, u8 n, i16 preamp in 0.1 dB, n x {u8 type, u32 f0,
 * i16 gain in 0.1 dB, u16 Q x 100}, little-endian). Each preset's preamp is minus its largest boost, so a full-scale
 * signal cannot clip. */
#define UI_EQ_PRESETS 5                          /* 0 = off */
#define UI_EQ_CUSTOM 0xFFu
#define UI_EQ_BANDS 0xFEu                        /* the band editor's five bands (UI backlog B-1) */
#define UI_EQ_NB 5
#define UI_EQ_GAIN_MAX 12                        /* dB, each way, 1 dB steps */
#define UI_EQ_BLOCK_MAX (4u + 2u * 9u)           /* the presets' largest block (two bands) */
struct ui_eq_band { uint8_t type; uint16_t f0; int16_t gain_db10; uint16_t q100; };   /* type: 0 peak, 1 / 2 shelf */
struct ui_eq_preset { const char *name; uint8_t n; int16_t preamp_db10; struct ui_eq_band b[2]; };
extern const struct ui_eq_preset ui_eq_presets[UI_EQ_PRESETS];
/* preset i as the settings block: its length (4 for off: on = 0, no bands), 0 if i is no preset or max too small */
unsigned ui_eq_block(unsigned i, uint8_t *out, unsigned max);
/* the preset a stored block is (len 0 or on = 0: off), else UI_EQ_CUSTOM */
uint8_t ui_eq_match(const uint8_t *blk, unsigned len);
/* the band editor: a graphic EQ of five fixed bands (low shelf, three peaks, high shelf); a band at 0 dB is left out
   of the block (core B runs only the bands in use), the preamp is minus the largest boost */
extern const struct ui_eq_band ui_eq_bands[UI_EQ_NB];
#define UI_EQ_BANDS_BLOCK_MAX (4u + UI_EQ_NB * 9u)
/* the gains as the settings block (4 bytes and on = 0 when all are 0) */
unsigned ui_eq_bands_block(const int8_t g[UI_EQ_NB], uint8_t *out, unsigned max);
/* a stored block as the shell's EQ: p->eq = a preset, UI_EQ_BANDS (p->eq_g filled) or UI_EQ_CUSTOM */
void ui_eq_from_block(const uint8_t *blk, unsigned len, struct ui_prefs *p);
/* the defaults of a fresh store (D-025, D-026): dark, smooth, normal rows, cover left, volume only, 60 %, 30 s */
void ui_prefs_defaults(struct ui_prefs *p);

#define UI_LETTERS 38
/* the library's lists (L-7), one opened from another; the owner keeps which (as the folder browser's) */
struct ui_lib_ops {
    void *ctx;
    const char *(*title)(void *ctx);
    int (*count)(void *ctx);
    void (*item)(void *ctx, int i, struct ui_item *it, char *label, unsigned lsz, char *value, unsigned vsz);
    int (*open)(void *ctx, int i);               /* 0 nothing, 1 entered a list, 2 started playing, 4 Folders, 5 Settings */
    int (*up)(void *ctx);                        /* 0 = at the first screen, else 1 + the row to select */
    /* a list sorted by name: for each of UI_LETTERS letters (# for digits and signs, A to Z, the ten kana rows, everything
       else) how many names come before it, then in *names how many there are, in *off the rows above the first of them, in
       *unit what one is ("song"). NULL: not sorted by name (a held key then moves by pages) */
    const uint32_t *(*letters)(void *ctx, int *names, int *off, const char **unit);
    const char *(*empty)(void *ctx);             /* what an empty list says */
    int (*msg)(void *ctx, const char *t[3]);     /* 1: there are no lists, and why: a heading and a line; the rows of the
                                                    first screen stand under it */
    /* may be NULL. 1: row i can't be opened, t says what and why in a few words each (t[1] may be 0). OK then shows
       them until the next key, instead of open() */
    int (*why)(void *ctx, int i, const char *t[2]);
    /* the first screen is the player's home. 0: it is open, else 1 + the row to select there; go 1: open it */
    int (*home)(void *ctx, int go);              /* (go 2: from there back to the lists that were open; 0: they aren't any more) */
    int (*done)(void *ctx);                      /* with msg: how much is read, 0 to 1000; -1: nothing to show */
    int (*waits)(void *ctx);                     /* with msg: it works on it, and the screen shows that */
    /* Settings' row for reading the card again: its value; 1: it can be asked for. go 1: ask */
    int (*again)(void *ctx, int go, char *val, unsigned vsz);
    /* may be NULL. 1: the open list has two lines under it about row i (the apps), in place of the playing song */
    int (*help)(void *ctx, int i, const char *t[2]);
    /* may be NULL: the search. What is typed is the owner's (*text), and what it finds the list on top while it is open. op: a
       character to add, or UI_FIND_* (row: the home's, to come back to). 0: no, or nothing to erase */
    int (*find)(void *ctx, unsigned op, int row, const char **text);
    /* may be NULL: more about row i (an app), beside the list; the rows, the title and the help are its own then, and Back closes
       it. go 1: there is some, 2: open it. 0: what stands beside it, the list's row i by *name. Returns 0: no; 1; 2: it is
       the one that more is shown about */
    int (*side)(void *ctx, int i, int go, const char **name);
};
enum { UI_FIND_CAN = 1,          /* it can be opened here */
       UI_FIND_OPEN, UI_FIND_ERASE,
       UI_FIND_SHOWS };          /* its list is on top: 1, and 2 when the search is over */
/* what UI_TRK_FAV answers: -1 no favourites in this image, else UI_FAV_YES when the track is one, UI_FAV_NONE with no
   track to ask about, and why the last change was not made (or not kept) in UI_FAV_WHY: 1 the list is full, 2 busy,
   3 it can't be read, 4 made, but only until the player is switched off */
#define UI_FAV_YES  1
#define UI_FAV_NONE 2
#define UI_FAV_WHY(n) ((n) << 2)
/* a page of Settings that its owner fills: rows, each with two lines about it */
struct ui_page_ops {
    void *ctx;
    const char *(*title)(void *ctx);
    int (*count)(void *ctx);
    /* row i, its value written to val; returns what OK does there, for the foot; NULL: nothing */
    const char *(*item)(void *ctx, int i, struct ui_item *it, char *val, unsigned vs, const char *help[2]);
    int (*ok)(void *ctx, int i);                 /* OK on it: 1 + the row to select then, 0: it stays */
    int (*up)(void *ctx);                        /* Back: 1 + the row to select, when the page had one more in it; 0: it closes */
};
struct ui_shell_ops {
    void *ctx;
    /* the folder browser: the current folder's title, its rows, a row's content */
    const char *(*folder_title)(void *ctx);
    int (*folder_count)(void *ctx);
    void (*folder_item)(void *ctx, int i, struct ui_item *it, char *label, unsigned lsz, char *value, unsigned vsz);
    int (*folder_open)(void *ctx, int i);        /* 0 nothing, 1 entered a folder, 2 started playing */
    int (*folder_up)(void *ctx);                 /* 0 = already at the top, else 1 + the row to select: the folder
                                                    just left (1: the first row, when it is not known) */
    /* playback; the owner updates the ui_now and sends UI_EV_STATE / UI_EV_TRACK */
    void (*play_pause)(void *ctx);
    void (*skip)(void *ctx, int dir);            /* +1 next, -1 previous */
    void (*volume)(void *ctx, int detents);
    /* a preference changed (the shell has already redrawn for it): keep it, and apply what is outside the UI
       (screen-off time, backlight, ...); may be NULL */
    void (*apply)(void *ctx, const struct ui_prefs *p);
    /* Settings > About, row i: its label and value (ls / vs 0: only whether the row is there); 0 past the last row
       (may be NULL: About is a plain row). Row UI_ABOUT_NAME: val = the firmware's own name; 0: it has none */
#define UI_ABOUT_NAME (-1)
    int (*about)(void *ctx, int i, char *lab, unsigned ls, char *val, unsigned vs);
    /* the theme files (S-6; both may be NULL: only the built-in themes): file i's name (ls >= UI_THEME_NAMEC) and its
       two colours, 0 past the last; ls 0: only whether it is there */
    int (*theme_item)(void *ctx, int i, char *lab, unsigned ls, uint16_t sw[2]);
    /* use file i: the owner reads it and gives it to ui_shell_theme_file; 0: it cannot be used (nothing changed) */
    int (*theme_load)(void *ctx, int i);
    /* Settings > Power off, pressed twice: switch the player off (returns only when it cannot); NULL: no such row */
    void (*power_off)(void *ctx);
    /* the attenuation of a volume level in half dB, for Max volume while the volume is shown in dB; NULL: the level */
    uint32_t (*vol_hdb)(uint32_t level);
    /* a key's action on the player (B-7): UI_ACT_FWD, UI_ACT_BACK or UI_ACT_MUTE; may be NULL */
    void (*player)(void *ctx, unsigned act);
    /* the track menu (B-8), may be NULL (its rows are dimmed). UI_TRK_FAV: UI_FAV_*, go 1: the other way round. go 0: UI_TRK_REPEAT: UI_REP_*; UI_TRK_SHOW: its
       folder can be shown. go 1, -1: UI_TRK_REPEAT: the next choice, the one before; go 1: UI_TRK_SHOW: list its folder; returns 1 + its row,
       0: it could not (the listed folder may have changed) */
    int (*track)(void *ctx, int row, int go);
    const struct ui_lib_ops *lib;                /* the library (L-7), whose first screen is then the home; NULL: the home is
                                                    the menu */
    /* ends the countdown of a pause at a plug-in: the music stays paused (L-15); 1 done, 0 the system can't (it goes on
       counting); NULL: likewise */
    int (*stay_paused)(void *ctx);
    /* back from the song to a list: 1 + the playing song's row in it (lib: the library's list, else the folder), 0: it isn't
       in it; NULL: the list stays where it was */
    int (*song_row)(void *ctx, int lib);
    /* Settings > System > Loader mode: go 0: a computer is connected, so it can be done; go 1 (pressed twice): do it (returns only when it
       can't); NULL: no such row */
    int (*loader)(void *ctx, int go);
    const struct ui_page_ops *bt;                /* where the music is heard: in Settings and in the song's options; NULL: no such rows */
};

/* the screen changed: the next draw rebuilds it (the scene then paints only what differs; UI backlog C-8) */
#define UI_DIRTY_ALL      1u

enum { UI_SUB_NONE = 0, UI_SUB_EQB, UI_SUB_KEYS, UI_SUB_ABOUT, UI_SUB_THEME, UI_SUB_LONG, UI_SUB_BT };   /* Settings' sub-lists (ui_shell.sub) */
struct ui_shell {
    struct ui u;
    struct ui_canvas *c;
    const uint8_t *inset;
    int inset_rows;
    struct ui_prefs p;
    const struct ui_shell_ops *ops;
    struct ui_now *now;
    int scr, prev;
    uint8_t ret, ret_prev, ret_lib;              /* Function brought the home here from this screen + 1 (0: it didn't), that
                                                    one's prev, and the library's lists were open; ret_sel, ret_first: the row */
    int ret_sel, ret_first;
    uint8_t ret_find;                            /* `find` then */
    uint8_t adj;                                 /* the setting + 1 whose level is being set on a sheet, 0: none */
    uint8_t adj_from;                            /* Brightness as it was when the sheet opened */
    /* a brightness below UI_BL_ASK that is lower than that one is only tried: light shows it for ms without keeping it (ms 0:
       ends that; keep >= 0: this one is kept from now on, without being shown), and a question follows by itself (asked), which answers itself with "no". NULL: every value is kept at once.
       The owner's, set after ui_shell_init */
    void (*light)(int percent, uint32_t ms, int keep);
    uint8_t dim;                                 /* 0: nothing is tried; 1: the answer that is chosen gives the old one back, 2: keeps it */
    uint8_t dim_s;                               /* the seconds the question shows */
    uint32_t dim_t;                              /* the question comes then; when it is there: it answers itself then */
    int8_t own_g[5];                             /* the listener's own bands while a preset is in use */
    int trk_from, trk_prev;                      /* the screen under the track menu, and that one's prev */
    int sel[UI_SCRS], first[UI_SCRS];
    int asked;                                   /* the Settings row whose question is open: the next OK says yes (Power
                                                    off; Max volume, to go past UI_VOL_LIMIT_ASK). 0: none */
    uint8_t grp, grp_sel;                        /* Settings in groups: the one open + 1; the row it is on in Settings */
    int sub, sub_sel, sub_first;                 /* Settings shows a sub-list (UI_SUB_*); the row to go back to */
    uint8_t find, find_at;                       /* the search's letters: the one chosen + 1 (UI_FIND_KANA on: kana), 0: not shown; where it was */
    uint8_t sub_trk;                             /* UI_SUB_BT was opened from the song's options, and goes back there */
    uint32_t dirty;                              /* UI_DIRTY_ALL or 0 */
    uint8_t key_wait;                            /* a key with a long action is down and has done nothing yet, 0: none */
    uint32_t hold_t0, wheel_t;                   /* a list: when the held Up / Down began, the last wheel detent */
    uint32_t vol_until;                          /* the volume overlay shows until then (L-9); vol_shown: it does */
    int vol_shown;
    uint8_t wait_at;                             /* the waiting sign's lit piece */
    uint8_t side;                                /* more about a row is open: the list's first row then (ui_lib_ops side) */
    int az;                                      /* A-Z is open over a library list: the letter chosen (0..) + 1; 0: closed */
    unsigned letter;                             /* the letter overlay (L-7) shows this one until letter_until, 0: none */
    uint32_t letter_t, letter_until;             /* letter_t: the last jump */
    const char *say, *say_why;                   /* the note a row that can't be opened answers with, until the next key */
    int say_up;                                  /* rows the list moved up for it, so that it doesn't cover the row */
    const struct ui_theme *ext;                  /* the theme from a file (S-1) and its marks, the owner's; NULL: the
                                                    built-in one of p.theme */
    const struct ui_thm *thm;
    int theme_bad;                               /* the list's row that could not be used (a damaged file), -1: none */
    uint32_t ext_gen;                            /* moves with each ui_shell_theme_file */
    uint8_t soon;                                /* the owner's: paused, but the music goes on by itself in a moment */
    uint8_t lacks;                               /* UI_SHELL_NO_*: ui_shell_lacks */
    int large_ok;                                /* the image's Large strikes can be drawn (F-5): the owner says so */
    struct ui_type plain;                        /* the roles while they cannot, where the heading's lines are stored
                                                    too: it takes the bar titles' size, which is linked */
    const char *folder_empty;                    /* what a folder screen without rows says; NULL: "No music here" (L-17) */
    const char *eq_note;                         /* (may be NULL) why the file playing runs fewer EQ bands than chosen,
                                                    or none: shown after the EQ row's preset (L-13); the owner's */
    uint8_t resume_s;                            /* the system paused the music for a plug-in and goes on in so many seconds
                                                    (0: no): a popup counts them down on every screen; the owner's, with
                                                    UI_EV_STATE at each change */
    uint8_t resume_was, resume_hid;              /* resume_s at the last UI_EV_STATE; no popup for this countdown: 1 too
                                                    little was left to read it (the status bar has the seconds), 2 Back
                                                    ended it (nothing shows it until the owner's resume_s is 0) */
    uint32_t full, partial;                      /* draws, for the report */
    struct ui_box drawn[6];                      /* what the last ui_shell_draw drew (for the display's dirty areas) */
    int ndrawn;
};

/* p: the stored preferences (copied), NULL = the defaults */
void ui_shell_init(struct ui_shell *sh, struct ui_canvas *c, const uint8_t *inset, int inset_rows,
                   const struct ui_prefs *p, const struct ui_shell_ops *ops, struct ui_now *now);
/* a popup covers part of the screen: the volume, or the plug-in countdown (a cover waits meanwhile) */
int ui_shell_popup(const struct ui_shell *sh);
/* new preferences from outside (another app, a reset): the whole screen redraws in them */
void ui_shell_set_prefs(struct ui_shell *sh, const struct ui_prefs *p);
/* arg: UI_EV_WHEEL its detents; UI_EV_UP / DOWN / LEFT / RIGHT 1 when the key repeats (held; Left and Right repeat
   only on Max volume), else 0. In a list a held key
   moves a row each repeat, then a page each repeat once held UI_HOLD_PAGE_MS, stopping at the ends; the wheel turned
   fast moves 2 or 3 rows a detent (UI backlog B-2). In a library list sorted by name and longer than the screen Left
   opens A-Z (L-7), where the look has it: every letter at once, the arrows go from one to the other and round the ends,
   OK goes to the first name there, Back closes it. In no list does Left go back */
/* the volume overlay (L-9) shows while the volume changes and this long after its last change (a working
   value: no source gives one; to judge on the device) */
#define UI_VOL_OVERLAY_MS 1500u
/* in a list sorted by name a held key goes by letters in place of pages (L-7), one each UI_LETTER_MS, so that a letter
   can be read and stopped at; the overlay goes away UI_LETTER_SHOW_MS after the last (working values) */
#define UI_LETTER_MS 180u
#define UI_LETTER_SHOW_MS 600u
void ui_shell_event(struct ui_shell *sh, enum ui_ev ev, int arg, uint32_t now_ms);
/* the waiting sign: lights its next piece when it is time (draw then); returns the ms until the next, SYS_FOREVER's value
   (all ones) while nothing waits. Only while the screen is on */
#define UI_WAIT_STEPS 5
#define UI_WAIT_MS 120u
uint32_t ui_shell_waits(struct ui_shell *sh, uint32_t now_ms);
/* something that scrolls is showing: the wheel's turns are for it, not for the volume */
int ui_shell_scrolls(struct ui_shell *sh);
/* the library's lists are others now (L-7): select row */
void ui_shell_lib_row(struct ui_shell *sh, int row);
/* the rows of the open page (ui_page_ops) are others now: select row */
void ui_shell_page_row(struct ui_shell *sh, int row);
/* a key (UI_KEY_*, by its place on the device) with the preferences' actions (B-7): type 1 pressed, 2 long, 3 repeat,
   4 released (munix/app.h APP_IN_*). A key acts when pressed; one with a long action does its short one when released
   before the long press, so only it waits. A key that moves in lists (Up, Down) keeps repeating and has no long action,
   nor have Left and Right on Max volume, where they repeat */
void ui_shell_key(struct ui_shell *sh, unsigned key, unsigned type, uint32_t now_ms);
/* the whole screen when the events changed it: 0 nothing, 2 drawn (the reference, and the way of an image without
   ui/scenes). The box drawn is left in sh->drawn[0..ndrawn-1], for the owner to mark dirty in its display
   (disp_touch_rect). */
int ui_shell_draw(struct ui_shell *sh);
/* the shell's own timer (the volume overlay): call it each pass with the time; it marks the screen changed when the
   overlay's time is up, and returns the ms until it next will (UI_WAKE_NEVER: nothing pending), for the owner's wait */
uint32_t ui_shell_time(struct ui_shell *sh, uint32_t now_ms);
/* a brightness being tried is given up, the old one comes back (the owner: the screen went off) */
void ui_shell_dim_end(struct ui_shell *sh);
/* the owner found (1) or lost (0) the image's Large strikes (F-5, D-039): Large text shows only while they are
   there, Normal otherwise (the setting is kept), with a built-in size for a heading that is stored too;
   redraws when it changes */
void ui_shell_large_ok(struct ui_shell *sh, int ok);
/* parts the image doesn't have: their rows are left out, and what is stored for them shows nowhere (0 at first) */
#define UI_SHELL_NO_EQ 1u                        /* Settings' EQ and EQ bands, the track menu's EQ */
#define UI_SHELL_NO_LARGE 2u                     /* no font service: Large text could never be drawn */
void ui_shell_lacks(struct ui_shell *sh, unsigned lacks);
/* the owner read a theme file (S-1): the shell draws in t with the marks of thm from now on (both stay the owner's, and
   valid); NULL, NULL: the built-in theme of the preferences */
void ui_shell_theme_file(struct ui_shell *sh, const struct ui_theme *t, const struct ui_thm *thm);
/* the files theme_item lists may be others now (a card came or went): an open list of themes starts again at the one in
   use, and no row is marked damaged */
void ui_shell_themes_changed(struct ui_shell *sh);
/* the same, through a scene (ui/scene, ui/scenes): any change rebuilds the screen's nodes, and only the pixels that
   differ from the last build are painted; the rectangles go to sh->drawn as above (at most UI_SCENE_RECTS) */
struct ui_scene;
int ui_shell_draw_scene(struct ui_shell *sh, struct ui_scene *sc);
/* the settings screen's rows (exposed for tests) */
int ui_shell_settings_rows(void);
/* the setting on the list's row (UI_SET_*), -1 past the last: a row without a choice in this product is left out */
int ui_shell_setting_at(const struct ui_shell *sh, int row);
extern const char *const ui_set_labels[UI_SET_ROWS];   /* the settings rows' names */
/* Settings > Keys (lng 0: a row per key, then the reset) and Settings > Long press (lng 1: the same from Left on): row
   k's label and its action's name */
#define UI_KEY_ROWS(lng) (UI_KEYS + 1 - ((lng) ? 2 : 0))
const char *ui_key_label(int lng, int k);
void ui_shell_key_value(const struct ui_shell *sh, int lng, int k, char *b, unsigned n);
/* Settings row i's value as the list shows it (enum ui_set_row) */
void ui_shell_setting_value(const struct ui_shell *sh, int i, char *b, unsigned n);

#endif
