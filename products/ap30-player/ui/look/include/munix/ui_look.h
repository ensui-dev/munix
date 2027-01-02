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

#define LK_VOL_AIR 0x4000u                       /* | the volume: it is a wireless device's */
/* vol: as ui_status_bar; the battery as a number with u->batt_pct; u->bar_note, a few letters, before the volume */
void lk_head(struct ui *u, const char *name, unsigned battery_pct, unsigned vol);

/* the foot: up to LK_KEYS keys, in the order they have under the glass, whatever order they are given in. Left and Right
   share a place: one of them */
enum lk_key { LK_FN, LK_LEFT, LK_RIGHT, LK_PLAY, LK_B, LK_A };
#define LK_KEYS 6
struct lk_hint { uint8_t key; const char *act; };
void lk_foot(struct ui *u, const struct lk_hint *h, int n);

/* a row's flags. LK_MARKS: the list has a column for the triangle */
#define LK_ON 1u
#define LK_PLAYING 2u
#define LK_MARKS 4u
#define LK_OFF 8u                                /* not to be had now: it can be selected, and says why */
#define LK_FOLDER 32u                           /* (with LK_MARKS) it holds more, it is no song */
void lk_row(struct ui *u, int x0, int y, const char *label, const char *value, unsigned flags);
/* the playing song, the last row, but for its time, time_w wide, which its caller draws; playing as in ui_now */
#define LK_SONG_Y(u) ((u)->c->h - LK_BAND - LK_ROW)
void lk_song_row(struct ui *u, const char *title, int playing, int time_w, int on);   /* on: it is the row chosen */
void lk_rule(struct ui *u, int y);               /* a line from edge to edge */

#define LK_DIGIT_W 16
#define LK_DIGIT_H 28
int lk_digits_w(const char *s);
void lk_digits(struct ui *u, int x, int y, const char *s);   /* digits and ':' in segments, the dark ones showing */
void lk_state(struct ui *u, int x, int y, int playing);      /* the play or pause sign, 16 px high */
/* the progress: whole cells, the first `on` of LK_PROGRESS filled, from row y, 6 px high */
#define LK_PROGRESS 37
int lk_progress_on(unsigned elapsed, unsigned length, int of);   /* of so many cells */
void lk_progress(struct ui *u, int y, int from, int to, int on);     /* cells from..to-1 */

/* the volume while it turns: a sheet from the bottom edge in the bands' shade, over the last row and the
   foot. vol: UI_VOL_* */
#define LK_SHEET 48
#define LK_VOL_X 40
#define LK_VOL_CELLS 27
int lk_volume_on(unsigned level);
void lk_volume(struct ui *u, unsigned vol, const char *of);   /* of: whose it is; NULL: just the volume */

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
/* a key of the search: a letter, or (word) what it does */
void lk_key(struct ui *u, struct ui_box b, const char *s, int on, int word);

/* the equaliser: five bands side by side round a line, each piece a dB; the chosen one turned round */
#define LK_EQ_BANDS 5
#define LK_EQ_MAX 12
#define LK_EQ_W 48
#define LK_EQ_Y0 (LK_BAND + 25)
#define LK_EQ_Y1 (LK_EQ_Y0 + 142)
int lk_eq_x(const struct ui *u, int band);
void lk_eq_band(struct ui *u, int band, int gain, int on);
/* a level being set, 0 to 100, on a sheet that stands on the foot */
void lk_level(struct ui *u, const char *say, const char *text, int level);
/* a question on the foot with two answers side by side; at 0 or 1: the one that is chosen */
#define LK_ASK_H (3 * LK_ROW)
void lk_ask(struct ui *u, const char *say, const char *why, const char *a, const char *b, int at);

/* a cover, kept packed (4 bits a pixel) and in colour: the song's screen is drawn from it at once, each time it comes back.
   The decoder's rows go in through lk_pack_row (a jpeg_row_fn, munix/jpeg.h). In the four shades each picture is spread
   over all of them, from its darkest part to its lightest, so that dark and pale ones are seen too */
#define LK_COVER 112                             /* the box, square; a smaller picture stands in its middle */
#define LK_TONES 64
struct lk_pack {
    uint8_t w, h, lo, hi;                        /* the picture; its own dark and light */
    uint32_t block[LK_COVER / 4 * (LK_COVER / 4)][2];
};
struct lk_packer { struct lk_pack *to; uint16_t *line, n[LK_TONES]; };
#define LK_PACK_LINE (4 * LK_COVER)              /* pixels: four rows, only needed until lk_pack_end */
void lk_pack_start(struct lk_packer *k, struct lk_pack *to, uint16_t line[LK_PACK_LINE], int w, int h);
int lk_pack_row(void *packer, uint32_t row, const uint16_t *px, uint32_t w);
void lk_pack_end(struct lk_packer *k);           /* after the last row */
void lk_cover(struct ui *u, int x, int y, const struct lk_pack *pk, int full);   /* full: in its own colours */
void lk_cover_wait(struct ui *u, int x, int y);  /* not decoded yet: the empty box */
void lk_cover_none(struct ui *u, int x, int y, int s);       /* no picture (yet) */
#endif
