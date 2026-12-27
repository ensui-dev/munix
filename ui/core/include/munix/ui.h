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
#define UI_TABLES_VERSION 6u                     /* = the display page's tables_id; bumped with this struct
                                                    (2: struct ui_theme's icons_big, UI backlog L-4;
                                                    3: the volume and mute icons, L-9;
                                                    4: the Large text tables and a fourth row height, F-5;
                                                    5: a theme's own parts, S-4 and S-5;
                                                    6: on_nowbar, the now bar's own ink, S-5) */
struct ui_tables {
    uint32_t magic;
    uint16_t version, size;                      /* UI_TABLES_VERSION, sizeof (struct ui_tables) */
    uint16_t w, h;                               /* the panel they were made for */
    uint8_t columns_rtl;                         /* the fonts' bit order: 1 = the columns-rtl frame buffer, 0 = rows */
    uint8_t nthemes, inset_rows, pad;
    const struct ui_metrics *m;
    const struct ui_theme *themes;               /* nthemes */
    const uint8_t *inset;                        /* the panel's corner insets (inset_rows), or NULL */
};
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
    unsigned resume_s;                           /* the status bar: the pause at a plug-in ends in so many seconds, shown
                                                    beside the pause icon (while no popup says it); 0: none (L-15) */
    const char *stay_key;                        /* the name of the key that ends it, paused; NULL: "B" */
    int library;                                 /* the main menu's Library can be opened (L-7), else it says "soon" */
    const struct ui_thm *thm;                    /* the theme file's marks (S-2, S-3; munix/ui_themefile.h), or NULL */
};

/* struct ui_box: munix/ui_font.h */

#define UI_ITEM_ON 1u
#define UI_ITEM_YIELD 2u                             /* a list row's label gets the room first; what is left is the value's,
                                                        and none is drawn when that is only a scrap (L-7) */
struct ui_item {
    uint8_t icon;                                /* enum ui_icon or UI_ICON_NONE */
    uint8_t enabled;                             /* 0 dimmed, UI_ITEM_ON; | UI_ITEM_YIELD: the value gives way */
    const char *label, *value;                   /* value may be NULL */
    uint16_t swatch[2];                          /* UI_ICON_SWATCH: a theme's ground and its colour (S-6) */
};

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
#define UI_VOL_RESUME(n, key) (0x2000u | (unsigned)(n) | (unsigned)(key) << 16)   /* (for the overlay only) no volume:
                                                        playback goes on in n seconds; key: struct ui stay_key's number,
                                                        so that another key is another picture */
#define UI_VOL_PCT 0x1000u                           /* the level with a percent sign */
/* the volume's text: the level ("64", "64%"), or with UI_VOL_DB the dB ("-38.5", "Off"); returns its length */
unsigned ui_vol_text(char b[8], unsigned vol);
void ui_status_bar(struct ui *u, const char *title, int playing, unsigned battery_pct, unsigned vol);
/* the volume overlay while the wheel turns (L-9): the level at the hero size above the segmented meter, in a panel
   centred in the content band; its box */
void ui_volume_overlay(struct ui *u, unsigned vol);
struct ui_box ui_volume_overlay_box(struct ui *u, unsigned vol);   /* (the plug-in countdown's is taller) */
/* a key's name in a cap, which stands for the button, its top left corner at (x, y) on bg; returns the x after it */
int ui_key_cap(struct ui *u, int x, int y, const char *name);
/* the letter a held Up / Down has reached (L-7), at the hero size in a panel at the list's right, where it hides the
   least of the names; ch = its code point; its box */
void ui_letter_overlay(struct ui *u, unsigned ch);
struct ui_box ui_letter_overlay_box(struct ui *u);
void ui_now_bar(struct ui *u, int playing, const char *title, const char *artist, unsigned elapsed, unsigned length);
/* a retro window: frame, returns the inner box (a modern theme: the box unchanged, nothing drawn) */
struct ui_box ui_window(struct ui *u, struct ui_box b);
/* a list of rows of height row_h from y0, inside box (NULL: the panel's content spans); first / total: the visible
   rows' place in the whole list, for the scrollbar (total <= n: no scrollbar) */
void ui_list(struct ui *u, const struct ui_item *it, int n, int sel, int y0, int row_h, const struct ui_box *box,
             int first, int total);
/* the parts of the bars and lists, for a renderer that paints them one by one (ui/scene): each draws exactly what
   the whole component draws in that place */
struct ui_nbgeom { int y, band, l, r, py, pl, pr; };   /* the now-playing bar: text band, progress line */
void ui_now_bar_geom(const struct ui *u, struct ui_nbgeom *g);
void ui_now_bar_surface(struct ui *u);
/* the now bar's fill, and its ink: col, unless the theme has one ink for its bars (S-5) */
static inline uint16_t ui_nb_fill(const struct ui_theme *t) { return t->nb2_on ? t->nowbar2 : t->surface; }
static inline uint16_t ui_nb_ink(const struct ui_theme *t, uint16_t col)
{
    return !t->bars_on ? col : t->nb2_on ? t->on_nowbar : t->on_surface;
}
/* the quiet number on Now playing with the cover left (S-3): from the theme file, at the foot of the info column, its right
   edge on the content's (r), its foot on the cover's (the row above foot). 1 and its box, 0 when the theme has none. The
   lines beside it end before it (ui_scr_now_a) */
int ui_quiet_box(const struct ui *u, int r, int foot, struct ui_box *b);
void ui_quiet(struct ui *u, const struct ui_box *b);
void ui_now_bar_time(const struct ui *u, unsigned elapsed, unsigned length, char tm[32]);
void ui_now_bar_title(const struct ui *u, const char *title, const char *artist, char out[128]);
/* the progress line's state in pixels (retro: lit segments; modern: the end x): it changes far less often than the
   seconds do */
int ui_now_bar_pos(const struct ui *u, const struct ui_nbgeom *g, unsigned elapsed, unsigned length);
void ui_now_bar_line(struct ui *u, const struct ui_nbgeom *g, int pos);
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
struct ui_pgeom { int y, l, r0, r, nseg, ty; };    /* Now playing's progress: bar row, ends, segments, times row */
void ui_progress_geom(const struct ui *u, int y, struct ui_pgeom *g);
int ui_progress_pos(const struct ui *u, const struct ui_pgeom *g, unsigned elapsed, unsigned length);
void ui_progress_bar(struct ui *u, const struct ui_pgeom *g, int pos);
/* a segmented modern progress's handle (S-4): its centre's x for pos lit segments */
int ui_progress_handle_x(const struct ui_pgeom *g, int pos);
/* a length of 0 is not known yet: no remaining time (b empty), and the now-playing bar shows the elapsed time alone */
void ui_progress_times(const struct ui *u, unsigned elapsed, unsigned length, char a[16], char b[20]);
/* Now playing's progress and times at row y (their band cleared first, so it can be redrawn alone); returns the row
   below the times. playing < 0: nothing loaded, the band stays empty (UI backlog L-6) */
int ui_progress(struct ui *u, int y, int playing, unsigned elapsed, unsigned length);
void ui_info_line(struct ui *u, int y, const char *left, const char *right);
void ui_eq_sprite(struct ui *u, int x, int y, const uint8_t h[4]);
/* the retro word mark (role hero, a colour per letter, shadow) centred at row y; returns its height */
int ui_word_mark(struct ui *u, int y, const char *word);
/* a cover in the box (x, y, s x s), ui.md § Components: cover. ui_cover_frame draws the frame / shadow and the empty
   box; ui_cover_start centres a picture of w x h (<= s) in it; ui_cover_row is a jpeg_row_fn (munix/jpeg.h): each
   decoded RGB565 row goes straight to the canvas, the corners masked (modern) or ordered-dithered to the theme's
   palette (retro), with no picture buffer. ui_cover_placeholder: the empty box's note icon. */
struct ui_cover {
    struct ui *u;
    int x, y, s, ox, oy, w, h;
};
void ui_cover_frame(struct ui *u, int x, int y, int s);
void ui_cover_placeholder(struct ui *u, int x, int y, int s);
void ui_cover_start(struct ui *u, struct ui_cover *cv, int x, int y, int s, int w, int h);
int ui_cover_row(void *cover, uint32_t y, const uint16_t *px, uint32_t w);

/* the screen template's content area: rows between the bars */
void ui_content_area(const struct ui *u, int *y0, int *y1);

#endif
