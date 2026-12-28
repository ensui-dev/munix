/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* A music player's own components, built on ui/core's (munix/ui.h, munix/ui_draw.h): the now-playing bar, the volume and
 * plug-in overlays, the progress, the cover. A firmware that plays nothing leaves ui/screens out. */
#ifndef MUNIX_UI_PLAYER_H
#define MUNIX_UI_PLAYER_H
#include "munix/ui.h"

/* the keys, by their place on the device (the app key codes, munix/app.h APP_KEY_*): the D-pad, A, B, Function, Play */
enum { UI_KEY_UP = 1, UI_KEY_DOWN, UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_A, UI_KEY_B, UI_KEY_FN, UI_KEY_PLAY, UI_KEYS = 8 };
const char *ui_key_name(unsigned key);           /* its name on screen; not a key: B's */

#define UI_VOL_RESUME(n, key) (0x2000u | (unsigned)(n) | (unsigned)(key) << 16)   /* (for the overlay only) no volume:
                                                        playback goes on in n seconds; key: the key that keeps it paused
                                                        (UI_KEY_*) */
/* the volume overlay while the wheel turns (L-9): the level at the hero size above the segmented meter, in a panel
   centred in the content band; its box */
void ui_volume_overlay(struct ui *u, unsigned vol);
struct ui_box ui_volume_overlay_box(struct ui *u, unsigned vol);   /* (the plug-in countdown's is taller) */
/* the now-playing bar, whole and in parts (for a renderer that paints them one by one, ui/scene) */
void ui_now_bar(struct ui *u, int playing, const char *title, const char *artist, unsigned elapsed, unsigned length);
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


#endif
