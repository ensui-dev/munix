/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * UI core components (specs ui.md § Components, § Screen template; architecture.md § 6.5; D-028, D-030).
 *
 * Everything is drawn from the product's generated tables (tools/uitheme.py: ui_m, ui_themes; tools/strokefont.py:
 * the fonts) onto a ui_canvas in the board's memory order, inside the panel's visible row spans (the board's corner
 * insets, BOARD_DISPLAY_INSET_*, passed in by the product). Names no board or product. Text on the components' own
 * solid fills is drawn with ui_text_bg (a lookup and a store per pixel).
 */
#ifndef MUNIX_UI_H
#define MUNIX_UI_H

#include <stdint.h>
#include "munix/ui_font.h"

enum ui_icon { UI_ICON_FOLDER, UI_ICON_NOTE, UI_ICON_PLAY, UI_ICON_PAUSE, UI_ICON_SETTINGS, UI_ICON_LIBRARY,
               UI_ICON_VOLUME, UI_ICON_MUTE, UI_ICON_CURSOR, UI_ICONS,
               UI_ICON_SWATCH = 0xFE,            /* a list row's icon place: two colours (ui_item.swatch, S-6) */
               UI_ICON_NONE = 0xFF };

struct ui_metrics {                              /* ui.md § Tokens (generated) */
    uint8_t xs, s, m, l, xl;
    uint8_t status_h, now_h, progress_h, status_percent, now_artist;
    uint8_t icon, icon_gap, pad, value_gap, scrollbar_w, margin;
    uint8_t cover_a, cover_b, prog_h, segment, handle, r_row, r_cover, r_track;
    uint8_t row_h[4];                            /* compact / normal / large, and large with Large text (F-5) */
};

struct ui_type {                                 /* the text roles (ui.md § Tokens: type) */
    const struct ui_font *caption, *body, *label, *title, *heading, *hero;
};

struct ui_theme {                                /* colour roles in RGB565 (ui.md § Colour roles; generated) */
    const char *name;
    uint8_t retro, now_elapsed, font_style;      /* font_style: the theme's default, 0 smooth / 1 pixel */
    uint8_t id;                                  /* its number in the settings (the tokens' id; ui_theme_by_id) */
    uint16_t bg, surface, window, select, text, text_dim, accent, on_accent, divider, border_out, border_in, shadow,
             cursor;
    uint16_t icon_col[UI_ICONS];                 /* retro: a colour per sprite */
    uint16_t seg[3], word[5], eq[4];
    uint8_t nseg, nword;
    /* a theme's own parts (UI backlog S-4, S-5): set by a theme that has them; the built-in four set none and draw as
       before. bars_on: everything on the status bar and the now bar in on_surface (a theme that fills its bars with its
       colour); sel_on: the selected row's label, value and icon in on_select; band_cut: the selection band's right end
       cut at 1:4 (the pack's slope); seg_progress: the progress in segments as retro's, with the round handle;
       nb2_on: the now bar filled with nowbar2 under a 2 px hem of the surface */
    uint8_t bars_on, sel_on, band_cut, seg_progress, nb2_on;
    uint16_t on_surface, on_select, nowbar2, on_nowbar;   /* on_nowbar: the ink on nowbar2 (with bars_on) */
    uint16_t panel;                              /* raised panels that are not bars (the menu's tiles, the volume
                                                    overlay): the surface, unless a theme's bars take its colour */
    uint8_t dither;                              /* covers: 0 as decoded, 1 palette table (lut), 2 four tones (p4) */
    uint16_t p4[4];                              /* dither 2: the tones, darkest first */
    const uint16_t *lut;                         /* dither 1: 512 entries, r3 << 6 | g3 << 3 | b3 -> palette colour */
    struct ui_type type[2];                      /* [0] smooth, [1] pixel (a retro theme: pixel in both) */
    struct ui_type type_large[2];                /* the same with Settings > Text size = Large (F-5, D-039) */
    const struct ui_font *icons;                 /* indexed by enum ui_icon */
    const struct ui_font *icons_big;             /* the same at twice the size (modern: the menu's tiles, L-4) */
};

/* The shared UI tables (specs services.md § 3): the board's metrics, themes (with their fonts and icons) and panel
 * shape, generated once per product (tools/uitheme.py: ui_tables_board). The base links them; an app gets the base's
 * copy through the display page (struct app_display_page.tables) and names them the same way: in an app build
 * (MUNIX_APP) ui_m and ui_themes reach the tables through ui_shared, set by ui_tables_use. */
#define UI_TABLES_MAGIC   0x42544955u            /* "UITB" */
#define UI_TABLES_VERSION 8u                     /* = the display page's tables_id; bumped with this struct
                                                    (2: struct ui_theme's icons_big, UI backlog L-4;
                                                    3: the volume and mute icons, L-9;
                                                    4: the Large text tables and a fourth row height, F-5;
                                                    5: a theme's own parts, S-4 and S-5;
                                                    6: on_nowbar, the now bar's own ink, S-5;
                                                    7: the product's name, and what it leaves out;
                                                    8: a theme's id, the default theme first) */
struct ui_tables {
    uint32_t magic;
    uint16_t version, size;                      /* UI_TABLES_VERSION, sizeof (struct ui_tables) */
    uint16_t w, h;                               /* the panel they were made for */
    uint8_t columns_rtl;                         /* the fonts' bit order: 1 = the columns-rtl frame buffer, 0 = rows */
    uint8_t nthemes, inset_rows, lacks;          /* lacks: UI_LACKS_* */
    const struct ui_metrics *m;
    const struct ui_theme *themes;               /* nthemes; the first is the product's default */
    const uint8_t *inset;                        /* the panel's corner insets (inset_rows), or NULL */
    const char *name;                            /* the product's name on screen (its manifest's [ui] name) */
};
/* what the product's [ui] section leaves out: a style (its text roles are the other's), Large text (Normal's sizes) */
#define UI_LACKS_SMOOTH 1u
#define UI_LACKS_PIXEL 2u
#define UI_LACKS_LARGE 4u
#if defined(MUNIX_APP)
/* the metrics are copied into the app (read as directly as the base reads its own: the widgets use them all the
   time); the themes, fonts and icons stay the base's, one pointer away */
extern const struct ui_tables *ui_shared;
extern struct ui_metrics ui_m_app;
extern const struct ui_theme *ui_themes_app;
#define ui_m ui_m_app
#define ui_themes ui_themes_app
#define ui_tab ui_shared
/* use the base's tables (the display page's tables and tables_id) for a frame buffer of w x h in this order:
   0, or -1 when they are missing, of another version, or made for another panel or order (then draw nothing) */
int ui_tables_use(const void *tables, uint32_t id, int columns_rtl, int w, int h);
#else
extern const struct ui_metrics ui_m;
extern const struct ui_theme ui_themes[];
extern const struct ui_tables ui_tables_board;
#define ui_tab (&ui_tables_board)
#endif

struct ui_thm;
struct ui {
    struct ui_canvas *c;
    const struct ui_theme *t;
    const struct ui_type *ty;                    /* the theme's roles in the chosen font style */
    const struct ui_type *bar;                   /* the bars' roles: always the Normal ones (F-5: the bars keep their
                                                    height and their text, whatever the text size) */
    const uint8_t *inset;                        /* the panel's corner insets per row from the edge (may be NULL) */
    int inset_rows;
    int under;                                   /* the scene: the background under this paint is painted already */
    int batt_pct;                                /* the battery percentage beside its icon (UI backlog L-10) */
    char bar_note[8];                            /* the status bar: a short text beside the pause icon ("3 s"), "": none */
    int library;                                 /* the main menu's Library can be opened (L-7), else it says "soon" */
    const struct ui_thm *thm;                    /* the theme file's marks (S-2, S-3; munix/ui_themefile.h), or NULL */
};

/* struct ui_box: munix/ui_font.h */

#define UI_ITEM_ON 1u
#define UI_ITEM_YIELD 2u                             /* a list row's label gets the room first; what is left is the value's,
                                                        and none is drawn when that is only a scrap (L-7) */
#define UI_ITEM_OPENS 8u                             /* OK opens it, whatever its icon says (the folder that plays) */
#define UI_ITEM_DOES 4u                              /* OK does it at once, it opens nothing */
struct ui_item {
    uint8_t icon;                                /* enum ui_icon or UI_ICON_NONE */
    uint8_t enabled;                             /* 0 dimmed, UI_ITEM_ON; | UI_ITEM_YIELD: the value gives way */
    const char *label, *value;                   /* value may be NULL */
    uint16_t swatch[2];                          /* UI_ICON_SWATCH: a theme's ground and its colour (S-6) */
};

/* the image's theme with this id, else the product's default */
const struct ui_theme *ui_theme_by_id(unsigned id);
/* font_style: 0 smooth, 1 pixel, -1 the theme's own (a retro theme always draws pixel) */
void ui_init(struct ui *u, struct ui_canvas *c, const struct ui_theme *t, int font_style, const uint8_t *inset,
             int inset_rows);
/* the columns visible on every row y0..y1 (the panel's shape); then with the content margin */
void ui_span(const struct ui *u, int y0, int y1, int *l, int *r);
void ui_content(const struct ui *u, int y0, int y1, int *l, int *r);

void ui_fill(struct ui_canvas *c, int x0, int y0, int x1, int y1, uint16_t col);
void ui_round_rect(struct ui_canvas *c, int x0, int y0, int x1, int y1, int r, uint16_t col);
/* an icon in a list.icon box at (x, y) on the solid colour bg */
void ui_icon(struct ui *u, enum ui_icon id, int x, int y, uint16_t col, uint16_t bg);
/* a main-menu tile (modern; UI backlog L-4): the box filled with the ground bg, a rounded tile in surface (select
   when on), the item's icon at twice the size above its label, centred */
void ui_menu_tile(struct ui *u, struct ui_box b, const struct ui_item *it, int on, uint16_t bg);
/* the main menu's four tiles (modern): tile i's box in the content area */
struct ui_box ui_menu_tile_box(const struct ui *u, int i);
/* append a text, or a number of at least digits digits (05), to the text of b (n bytes) that ends at at; never past its
   end, and always ended. The new end: at = ui_put_num(b, n, ui_put(b, n, 0, "Lap "), 7, 1) */
unsigned ui_put(char *b, unsigned n, unsigned at, const char *s);
unsigned ui_put_num(char *b, unsigned n, unsigned at, uint32_t v, unsigned digits);
/* "m:ss" or "h:mm:ss" into b (>= 12 bytes); returns b */
char *ui_fmt_time(char *b, unsigned secs);

/* the components (ui.md § Components) */
/* playing: 1 playing, 0 paused, < 0 nothing loaded (no play / pause icon; the now-playing bar has no progress line) */
/* the volume beside the battery (UI backlog L-9, L-14): vol = UI_VOL_ON | the level (0..100), | UI_VOL_MUTED when muted;
   0 shows none (a zeroed struct ui_now shows no volume) */
#define UI_VOL_ON 0x100u
#define UI_VOL_MUTED 0x200u
#define UI_VOL_DB(hdb) (0x400u | (unsigned)(hdb) << 16)   /* shown in dB: the attenuation in half dB (level 0: "Off") */
#define UI_VOL_LIMIT(m) ((unsigned)(m) << 24)        /* the highest level allowed (1..100), marked on the overlay's meter;
                                                        0: not marked */
#define UI_VOL_REFUSED 0x800u                        /* the wheel was turned past the limit: the overlay says so */
#define UI_VOL_PCT 0x1000u                           /* the level with a percent sign */
/* the volume's text: the level ("64", "64%"), or with UI_VOL_DB the dB ("-38.5", "Off"); returns its length */
unsigned ui_vol_text(char b[8], unsigned vol);
void ui_status_bar(struct ui *u, const char *title, int playing, unsigned battery_pct, unsigned vol);
/* a key's name in a cap, which stands for the button, its top left corner at (x, y) on bg; returns the x after it */
int ui_key_cap(struct ui *u, int x, int y, const char *name);
/* a popup over the middle of a screen: what happens, a line more about it (NULL: none), and the one key that does
   something about it with what it does (key NULL: none). Its box; the drawing */
struct ui_popup { const char *title, *note, *key, *act; };
struct ui_box ui_popup_box(const struct ui *u, const struct ui_popup *p);
void ui_popup(struct ui *u, const struct ui_popup *p);
/* the letter a held Up / Down has reached (L-7), at the hero size in a panel at the list's right, where it hides the
   least of the names; ch = its code point; its box */
void ui_letter_overlay(struct ui *u, unsigned ch);
struct ui_box ui_letter_overlay_box(struct ui *u);
/* a retro window: frame, returns the inner box (a modern theme: the box unchanged, nothing drawn) */
struct ui_box ui_window(struct ui *u, struct ui_box b);
/* a list of rows of height row_h from y0, inside box (NULL: the panel's content spans); first / total: the visible
   rows' place in the whole list, for the scrollbar (total <= n: no scrollbar) */
void ui_list(struct ui *u, const struct ui_item *it, int n, int sel, int y0, int row_h, const struct ui_box *box,
             int first, int total);
/* the parts of the bars and lists, for a renderer that paints them one by one (ui/scene): each draws exactly what
   the whole component draws in that place */
/* one row of a list, its whole band cleared (the scrollbar's column too), without the scrollbar; the scrollbar with
   its column cleared, painted after the rows */
struct ui_lgeom { int la, ra, scroll; };           /* a list's text span, and whether it has a scrollbar */
void ui_list_geom(struct ui *u, int n, int y0, int rh, const struct ui_box *box, int total, struct ui_lgeom *g);
void ui_list_row(struct ui *u, const struct ui_item *item, int i, int n, int sel, int y0, int rh,
                 const struct ui_box *box, const struct ui_lgeom *g);
void ui_list_scrollbar(struct ui *u, int n, int y0, int rh, const struct ui_box *box, int first, int total,
                       const struct ui_lgeom *g);
struct ui_box ui_list_row_box(const struct ui *u, int i, int y0, int rh, const struct ui_box *box);
int ui_list_scrollbar_box(const struct ui_lgeom *g, int n, int y0, int rh, struct ui_box *b);
/* a list of n rows of height rh as a screen has it between the bars: the first row's top, the rows visible, and with
   *boxed (retro) the window around them, outer and inner */
void ui_list_place(struct ui *u, int n, int rh, int *y0, int *rows, struct ui_box *outer, struct ui_box *inner,
                      int *boxed);
/* the visible rows a list screen has at a row size (0 compact, 1 normal, 2 large, 3) */
int ui_list_rows_visible(struct ui *u, int row_size);
/* the display's canvas in theme t: px is its frame buffer, its size, order and shape are the tables' */
void ui_on_display(struct ui *u, struct ui_canvas *c, uint16_t *px, const struct ui_theme *t, int font_style);
/* what the keys do, in the band under the content (where a music player has its now-playing bar): up to UI_HINTS */
#define UI_HINTS 3
struct ui_hint { const char *key, *act; };
void ui_hint_bar(struct ui *u, const struct ui_hint *h, int n);
/* the retro word mark (role hero, a colour per letter, shadow) centred at row y; returns its height */
int ui_word_mark(struct ui *u, int y, const char *word);
/* the screen template's content area: rows between the bars */
void ui_content_area(const struct ui *u, int *y0, int *y1);

#endif
