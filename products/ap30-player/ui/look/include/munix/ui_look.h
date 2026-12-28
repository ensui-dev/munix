/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player's look: one flat sheet in four shades, on cells of 8 px. The glass is the display: a band in the second
 * shade at the top (where you are; volume and battery) and one at the foot (what the keys do), between them rows and
 * areas from edge to edge. Areas may run under the round corners, text and signs never. What is selected is a row with
 * its shades turned round; the triangle means only "playing"; nothing floats over anything. Each function paints one
 * part, whole, from its arguments alone, so a scene node can hold it.
 */
#ifndef MUNIX_UI_LOOK_H
#define MUNIX_UI_LOOK_H
#include "munix/ui.h"

#define LK_CELL 8
#define LK_BAND 24                               /* the two bands */
#define LK_ROW 24                                /* a row, and the playing song's */
#define LK_EDGE 16                               /* text from the glass's straight side */
#define LK_ROWS 8                                /* rows between the bands, the playing song's among them */

/* the four shades, from the theme's roles */
static inline uint16_t lk_ground(const struct ui_theme *t) { return t->bg; }
static inline uint16_t lk_light(const struct ui_theme *t) { return t->surface; }     /* bands, what is not lit */
static inline uint16_t lk_mid(const struct ui_theme *t) { return t->text_dim; }      /* second text */
static inline uint16_t lk_ink(const struct ui_theme *t) { return t->text; }

/* text with the middle of its capitals on row cy; al < 0 from x, 0 round x, > 0 up to x; cut to room px (0: as it is);
   returns its width */
int lk_text(struct ui *u, int x, int cy, const char *s, const struct ui_font *f, int al, int room, uint16_t col, uint16_t bg);

int lk_top(const struct ui_font *f, int cy);     /* the y ui_text_bg takes for that */

/* vol: as ui_status_bar; the battery as a number with u->batt_pct; u->bar_note, a few letters, before the volume */
void lk_head(struct ui *u, const char *name, unsigned battery_pct, unsigned vol);

/* the foot: up to LK_KEYS keys, in the order they have under the glass, whatever order they are given in. Left and Right
   share a place: one of them */
enum lk_key { LK_FN, LK_LEFT, LK_RIGHT, LK_PLAY, LK_B, LK_A };
#define LK_KEYS 6
struct lk_hint { uint8_t key; const char *act; };
void lk_foot(struct ui *u, const struct lk_hint *h, int n);

/* a row's flags. LK_MARKS: the list has a column for the triangle; LK_MORE: the selected row has more to offer */
#define LK_ON 1u
#define LK_PLAYING 2u
#define LK_MARKS 4u
#define LK_OFF 8u                                /* not to be had now: it can be selected, and says why */
#define LK_MORE 16u
#define LK_FOLDER 32u                           /* (with LK_MARKS) it holds more, it is no song */
void lk_row(struct ui *u, int x0, int y, const char *label, const char *value, unsigned flags);
/* the playing song, the last row, but for its time, time_w wide, which its caller draws; playing as in ui_now */
#define LK_SONG_Y(u) ((u)->c->h - LK_BAND - LK_ROW)
void lk_song_row(struct ui *u, const char *title, int playing, int time_w);
void lk_rule(struct ui *u, int y);               /* a line from edge to edge */

#define LK_DIGIT_W 14
#define LK_DIGIT_H 24
int lk_digits_w(const char *s);
void lk_digits(struct ui *u, int x, int y, const char *s);   /* digits and ':' in segments, the dark ones showing */
void lk_state(struct ui *u, int x, int y, int playing);      /* the play or pause sign, 16 px high */
/* the progress: whole cells, the first `on` of LK_PROGRESS filled, from row y, 6 px high */
#define LK_PROGRESS 37
int lk_progress_on(unsigned elapsed, unsigned length);
void lk_progress(struct ui *u, int y, int from, int to, int on);     /* cells from..to-1 */

/* the volume while it turns: a sheet from the bottom edge in the bands' shade, over the last row and the
   foot. vol: UI_VOL_* */
#define LK_SHEET 48
#define LK_VOL_X 40
#define LK_VOL_CELLS 27
int lk_volume_on(unsigned level);
void lk_volume(struct ui *u, unsigned vol);

/* what the player says over a screen: one line, or two with the reason, on the foot; the foot under it names the key
   that answers. Whole rows high, so that it ends where a row or the cover does and cuts nothing in half */
#define LK_NOTE_H(why) ((why) && (why)[0] ? 3 * LK_ROW : LK_ROW)
void lk_note(struct ui *u, const char *say, const char *why);
/* the letters a held key goes by, on the volume's sheet: n of them (UTF-8), the one it is at turned round */
#define LK_NEAR_W 32
void lk_letters(struct ui *u, const char (*s)[4], int n, int at);
/* every letter at once: a cell each, in rows of LK_AZ_COLS */
#define LK_AZ_COLS 10
#define LK_AZ_W 28
#define LK_AZ_H 32
#define LK_AZ_ROOM (4 * LK_AZ_H)                 /* the room for four rows; fewer stand in its middle */
struct ui_box lk_az_box(int rows, int row, int col);
void lk_az_cell(struct ui *u, struct ui_box b, const char *s, int on, int has);

/* a cover in the four shades: each picture spread over all of them, from its darkest part to its lightest, so that dark
   and pale ones are seen too. It is decoded twice: lk_cover_count takes how often each brightness is there, then
   lk_cover_row draws. Both are a jpeg_row_fn (munix/jpeg.h) and hold no picture. */
#define LK_TONES 64
struct lk_cover {
    struct ui *u;
    int x0, y0, w, h;                            /* the picture, centred in its box */
    uint8_t tone[LK_TONES];                      /* brightness -> 0..48: a shade and how far to the next, in 16ths */
};
struct lk_count { uint16_t n[LK_TONES]; };       /* zeroed by its owner */
int lk_cover_count(void *count, uint32_t row, const uint16_t *px, uint32_t w);
/* a picture of w x h in the box s x s at (x, y); count NULL: as bright as it is */
void lk_cover_start(struct ui *u, struct lk_cover *cv, int x, int y, int s, int w, int h, const struct lk_count *count);
int lk_cover_row(void *cover, uint32_t row, const uint16_t *px, uint32_t w);
void lk_cover_none(struct ui *u, int x, int y, int s);       /* no picture (yet) */
void lk_cover_edge(struct ui *u, int x, int y, int s);       /* one pixel round the box: a picture may end in the ground's shade */
#endif
