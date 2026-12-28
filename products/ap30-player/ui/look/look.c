/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* The player's look. See munix/ui_look.h. */
#include <stdint.h>
#include "munix/ui_look.h"
#include "munix/ui_draw.h"

/* the signs: bit k of a row is its k-th pixel from the left */
struct sign { uint8_t w, h; uint32_t row[17]; };
static const struct sign s_pill = { 17, 13, { 0x7000, 0xfc00, 0x1ff00, 0x1ffc0, 0x1ffe0, 0x1fff8, 0xfffe, 0x3fff, 0xfff,
                                              0x7ff, 0x1ff, 0x7e, 0x1c } };          /* the key to press */
static const struct sign s_pill2 = { 13, 9, { 0xf00, 0x1fc0, 0x1fe0, 0x1ff8, 0xffe, 0x3ff, 0xff, 0x7f, 0x1e } };   /* the other */
static const struct sign s_disc = { 15, 15, { 0x3e0, 0xff8, 0x1ffc, 0x3ffe, 0x3ffe, 0x7fff, 0x7fff, 0x7fff, 0x7fff, 0x7fff,
                                              0x3ffe, 0x3ffe, 0x1ffc, 0xff8, 0x3e0 } };
static const struct sign s_right = { 8, 13, { 0x1, 0x3, 0x7, 0xf, 0x3f, 0x7f, 0xff, 0x7f, 0x3f, 0xf, 0x7, 0x3, 0x1 } };
static const struct sign s_left = { 8, 13, { 0x80, 0xc0, 0xe0, 0xf0, 0xfc, 0xfe, 0xff, 0xfe, 0xfc, 0xf0, 0xe0, 0xc0, 0x80 } };
static const struct sign s_speaker = { 7, 10, { 0x40, 0x60, 0x70, 0x7f, 0x7f, 0x7f, 0x7f, 0x70, 0x60, 0x40 } };
static const struct sign s_row = { 6, 11, { 0x1, 0x3, 0x7, 0xf, 0x1f, 0x3f, 0x1f, 0xf, 0x7, 0x3, 0x1 } };
static const struct sign s_folder = { 9, 8, { 0xf, 0x1ff, 0x1ff, 0x1ff, 0x1ff, 0x1ff, 0x1ff, 0x1ff } };
static const struct sign s_play = { 10, 17, { 0x1, 0x3, 0x7, 0xf, 0x1f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x1ff, 0xff, 0x7f, 0x1f,
                                              0xf, 0x7, 0x3, 0x1 } };

static void sign(struct ui *u, int x, int y, const struct sign *g, uint16_t col)
{
    for (int j = 0; j < g->h; j++)
        for (int i = 0; i < g->w; i++) {
            int a = i;
            while (i < g->w && (g->row[j] >> i & 1u)) i++;
            if (i > a) ui_fill(u->c, x + a, y + j, x + i - 1, y + j, col);
        }
}

int lk_top(const struct ui_font *f, int cy)
{
    const struct ui_glyph *h = &f->glyph['H' - 0x20];
    return cy - (2 * (f->ascent - h->top) + h->h) / 2;
}

int lk_text(struct ui *u, int x, int cy, const char *s, const struct ui_font *f, int al, int room, uint16_t col, uint16_t bg)
{
    char cut[96];
    if (room > 0) {
        ui_text_fit(f, s, room, cut, sizeof cut);
        s = cut;
    }
    int w = al >= 0 || room > 0 ? ui_text_width(f, s) : 0;
    ui_text_bg(u->c, al < 0 ? x : al ? x - w : x - w / 2, lk_top(f, cy), s, f, col, bg);
    return w;
}

void lk_rule(struct ui *u, int y) { ui_fill(u->c, 0, y, u->c->w - 1, y, lk_ink(u->t)); }

void lk_head(struct ui *u, const char *name, unsigned pct, unsigned vol)
{
    const struct ui_font *f = u->bar->title;
    uint16_t bg = lk_light(u->t), ink = lk_ink(u->t);
    char v[8], up[32];
    ui_fill(u->c, 0, 0, u->c->w - 1, LK_BAND - 1, bg);
    int r = 228, x;
    if (u->batt_pct) {
        unsigned n = ui_put_num(up, sizeof up, 0, pct > 100u ? 100u : pct, 1);
        (void)ui_put(up, sizeof up, n, "%");
        r = 252 - lk_text(u, 252, 12, up, f, 1, 0, ink, bg) - 8;
    }
    x = r;
    if (vol) {
        (void)ui_vol_text(v, vol);
        x = r - lk_text(u, r, 12, v, f, 1, 0, vol & UI_VOL_MUTED ? lk_mid(u->t) : ink, bg) - 11;
        sign(u, x, 8, &s_speaker, vol & UI_VOL_MUTED ? lk_mid(u->t) : ink);
    }
    if (u->bar_note[0]) x -= lk_text(u, x - LK_CELL, 12, u->bar_note, f, 1, 0, ink, bg) + LK_CELL;
    (void)lk_text(u, 44, 12, ui_cased(u, name, up, sizeof up), f, -1, x - 44 - LK_CELL, ink, bg);
    if (u->batt_pct) return;
    ui_frame(u->c, 234, 8, 250, 16, 1, ink);     /* the battery: three steps would hide what is left, so whole pixels */
    ui_fill(u->c, 251, 10, 252, 14, ink);
    int n = (int)((pct > 100u ? 100u : pct) * 13u + 50u) / 100;
    if (n) ui_fill(u->c, 236, 10, 235 + n, 14, ink);
}

/* ---- the foot ---- */
#define SIGN_W 33                                /* the two pills with the gap to the word */
#define DISC_W 18
static void foot_sign(struct ui *u, int x, unsigned k)
{
    const struct ui_theme *t = u->t;
    int y = u->c->h - 20;
    if (k == LK_FN || k == LK_PLAY) {            /* both as they sit on the device, the one to press lit and larger */
        int left = k == LK_FN;
        sign(u, left ? x + 17 : x, y + 3, &s_pill2, lk_ground(t));
        sign(u, left ? x - 1 : x + 14, y + 1, &s_pill, lk_ink(t));
    } else if (k == LK_RIGHT || k == LK_LEFT) {
        sign(u, x + 4, y + 2, k == LK_LEFT ? &s_left : &s_right, lk_ink(t));
    } else {
        sign(u, x, y, &s_disc, lk_ink(t));
        (void)lk_text(u, x + 8, y + 7, k == LK_A ? "A" : "B", u->bar->title, 0, 0, lk_light(t), lk_ink(t));
    }
}

void lk_foot(struct ui *u, const struct lk_hint *h, int n)
{
    const struct ui_font *f = u->bar->title;
    const char *act[LK_KEYS] = { 0 };
    uint16_t bg = lk_light(u->t), ink = lk_ink(u->t);
    int cy = u->c->h - 13, a = 35, b = u->c->w - 35;
    ui_fill(u->c, 0, u->c->h - LK_BAND, u->c->w - 1, u->c->h - 1, bg);
    for (int i = 0; i < n; i++)
        if (h[i].key < LK_KEYS) act[h[i].key] = h[i].act;
    if (act[LK_FN]) {
        foot_sign(u, a, LK_FN);
        (void)lk_text(u, a + SIGN_W, cy, act[LK_FN], f, -1, 0, ink, bg);
        a += SIGN_W + ui_text_width(f, act[LK_FN]);
    }
    for (unsigned k = LK_A; k >= LK_PLAY; k--) {
        if (!act[k]) continue;
        int w = ui_text_width(f, act[k]) + (k == LK_PLAY ? SIGN_W : DISC_W);
        if (k == LK_PLAY) {
            foot_sign(u, b - w, k);
            (void)lk_text(u, b - w + SIGN_W, cy, act[k], f, -1, 0, ink, bg);
        } else {
            (void)lk_text(u, b - w, cy, act[k], f, -1, 0, ink, bg);
            foot_sign(u, b - 15, k);
        }
        b -= w + 12;
    }
    unsigned k = act[LK_LEFT] ? LK_LEFT : LK_RIGHT;
    if (act[k]) {
        int x = (a + b - ui_text_width(f, act[k]) - DISC_W + 2) / 2;
        foot_sign(u, x, k);
        (void)lk_text(u, x + 16, cy, act[k], f, -1, 0, ink, bg);
    }
}

/* ---- rows ---- */
void lk_row(struct ui *u, int x0, int y, const char *label, const char *value, unsigned fl)
{
    const struct ui_theme *t = u->t;
    int on = (fl & LK_ON) != 0, off = (fl & LK_OFF) != 0, a = x0 ? x0 : LK_CELL, b = u->c->w - LK_CELL;
    uint16_t bg = on ? lk_ink(t) : lk_ground(t), col = off ? (on ? lk_light(t) : lk_mid(t)) : on ? lk_ground(t) : lk_ink(t);
    int more = on && (fl & LK_MORE) ? 14 : 0, in = fl & LK_MARKS ? 16 : 8, vw = 0;
    ui_fill(u->c, x0, y, u->c->w - 1, y + LK_ROW - 1, bg);
    if (fl & LK_PLAYING) sign(u, a + 4, y + 7, &s_row, col);
    else if (fl & LK_FOLDER) sign(u, a + 2, y + 8, &s_folder, on ? col : lk_mid(t));
    if (value && value[0]) {                     /* the value beside the label, never over it: half the row at most */
        int lw = ui_text_width(u->ty->label, label), room = b - a - in - 18 - more;
        vw = lk_text(u, b - 8 - more, y + 12, value, u->ty->caption, 1, room - (lw < room / 2 ? lw : room / 2),
                     off || on ? col : lk_mid(t), bg);
    }
    for (int k = 0; k < 3 && more; k++) ui_fill(u->c, b - 16 + 4 * k, y + 11, b - 15 + 4 * k, y + 12, col);
    (void)lk_text(u, a + in, y + 12, label, u->ty->label, -1, b - a - vw - in - (fl & LK_MARKS ? 16 : 18) - more, col, bg);
}

void lk_song_row(struct ui *u, const char *title, int playing, int time_w)
{
    uint16_t bg = lk_ground(u->t), ink = lk_ink(u->t);
    int y = LK_SONG_Y(u), room = u->c->w - 2 * LK_EDGE - 12 - time_w - 12;
    ui_fill(u->c, 0, y, u->c->w - 1, y + LK_ROW - 1, bg);
    lk_rule(u, y);
    if (playing > 0) {
        sign(u, LK_EDGE, y + 7, &s_row, ink);
    } else if (!playing) {
        ui_fill(u->c, LK_EDGE, y + 8, LK_EDGE + 1, y + 16, ink);
        ui_fill(u->c, LK_EDGE + 5, y + 8, LK_EDGE + 6, y + 16, ink);
    }
    (void)lk_text(u, LK_EDGE + (playing < 0 ? 0 : 12), y + 12, title, u->bar->body, -1, room, playing < 0 ? lk_mid(u->t) : ink, bg);
}

/* ---- the time in segments ---- */
#define TH 4
#define MID (LK_DIGIT_H / 2 - TH / 2)
static const uint8_t seg_box[7][4] = {           /* a..g: x0, y0, x1, y1 */
    { 1, 0, LK_DIGIT_W - 2, TH - 1 }, { LK_DIGIT_W - TH, 1, LK_DIGIT_W - 1, MID }, { LK_DIGIT_W - TH, MID + TH, LK_DIGIT_W - 1, LK_DIGIT_H - 2 },
    { 1, LK_DIGIT_H - TH, LK_DIGIT_W - 2, LK_DIGIT_H - 1 }, { 0, MID + TH, TH - 1, LK_DIGIT_H - 2 }, { 0, 1, TH - 1, MID },
    { 1, MID, LK_DIGIT_W - 2, MID + TH - 1 } };
static const uint8_t seg_on[10] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };

int lk_digits_w(const char *s)
{
    int w = 0;
    for (; *s; s++) w += (*s == ':' ? TH : LK_DIGIT_W) + TH;
    return w;
}
void lk_digits(struct ui *u, int x, int y, const char *s)
{
    uint16_t ink = lk_ink(u->t);
    for (; *s; s++) {
        if (*s < '0' || *s > '9') {
            ui_fill(u->c, x, y + LK_DIGIT_H / 3 - 2, x + TH - 1, y + LK_DIGIT_H / 3 + TH - 3, ink);
            ui_fill(u->c, x, y + 2 * LK_DIGIT_H / 3 - 1, x + TH - 1, y + 2 * LK_DIGIT_H / 3 + TH - 2, ink);
            x += 2 * TH;
            continue;
        }
        for (int lit = 0; lit < 2; lit++)        /* the dark segments first: they share a corner with the lit ones */
            for (int k = 0; k < 7; k++)
                if ((seg_on[*s - '0'] >> k & 1) == lit)
                    ui_fill(u->c, x + seg_box[k][0], y + seg_box[k][1], x + seg_box[k][2], y + seg_box[k][3], lit ? ink : lk_light(u->t));
        x += LK_DIGIT_W + TH;
    }
}

void lk_state(struct ui *u, int x, int y, int playing)
{
    uint16_t ink = lk_ink(u->t);
    if (playing) {
        sign(u, x, y, &s_play, ink);
    } else {
        ui_fill(u->c, x, y, x + 4, y + 15, ink);
        ui_fill(u->c, x + 9, y, x + 13, y + 15, ink);
    }
}

int lk_progress_on(unsigned elapsed, unsigned length)
{
    if (!length) return 0;
    if (elapsed >= length) return LK_PROGRESS;
    return (int)(elapsed * LK_PROGRESS / length);      /* (32 bits hold a song of three years) */
}
void lk_progress(struct ui *u, int y, int from, int to, int on)
{
    for (int i = from; i < to; i++)
        ui_fill(u->c, i * LK_CELL, y, i * LK_CELL + LK_CELL - 2, y + 5, i < on ? lk_ink(u->t) : lk_light(u->t));
}

/* ---- covers ---- */
/* the brightness of an RGB565 pixel, 0..62 */
static inline unsigned bright(uint16_t v) { return ((v >> 11) * 154u + (v >> 5 & 63u) * 150u + (v & 31u) * 58u) >> 8; }

int lk_cover_count(void *count, uint32_t row, const uint16_t *px, uint32_t w)
{
    struct lk_count *c = count;
    (void)row;
    for (uint32_t i = 0; i < w; i++) c->n[bright(px[i])]++;
    return 0;
}

void lk_cover_start(struct ui *u, struct lk_cover *cv, int x, int y, int s, int w, int h, const struct lk_count *count)
{
    const uint16_t *p4 = u->t->p4;               /* the shades, darkest first */
    int lo = 0, hi = LK_TONES - 2, at[4], k = 0;
    cv->u = u;
    cv->w = w > s ? s : w;
    cv->h = h > s ? s : h;
    cv->x0 = x + (s - cv->w) / 2;
    cv->y0 = y + (s - cv->h) / 2;
    if (count) {                                 /* the ends: past the darkest and the lightest 50th of the picture */
        uint32_t all = 0, d = 0, l = 0;
        for (int i = 0; i < LK_TONES; i++) all += count->n[i];
        while (lo < LK_TONES - 1 && (d += count->n[lo]) * 50u <= all) lo++;
        while (hi > 0 && (l += count->n[hi]) * 50u <= all) hi--;
        if (hi - lo < (LK_TONES - 2) / 2) {      /* at most twice the contrast, round the picture's own middle: a plain */
            int m = (lo + hi) / 2;               /* picture stays plain, a pale one pale */
            lo = m / 2;
            hi = lo + (LK_TONES - 2) / 2;
        }
    }
    for (int i = 0; i < 4; i++) at[i] = (int)bright(p4[i]);
    int dark = at[0], span = at[3] > dark ? at[3] - dark : 1;
    for (int i = 0; i < 4; i++) at[i] = (at[i] - dark) * 1024 / span;     /* where each shade lies between the ends */
    for (int i = 0; i < LK_TONES; i++) {
        int v = i <= lo ? 0 : i >= hi ? 1024 : (i - lo) * 1024 / (hi - lo);
        while (k < 2 && v >= at[k + 1]) k++;
        int d = at[k + 1] - at[k];
        cv->tone[i] = (uint8_t)(k * 16 + (d > 0 ? ((v - at[k]) * 16 + d / 2) / d : 0));
    }
}

static const uint8_t bayer[4][4] = { { 15, 7, 13, 5 }, { 3, 11, 1, 9 }, { 12, 4, 14, 6 }, { 0, 8, 2, 10 } };
__attribute__((optimize("O2"))) int lk_cover_row(void *cover, uint32_t row, const uint16_t *px, uint32_t w)
{
    const struct lk_cover *cv = cover;
    const struct ui_canvas *c = cv->u->c;
    const uint16_t *p4 = cv->u->t->p4;
    int y = cv->y0 + (int)row, n = (int)w < cv->w ? (int)w : cv->w, i = c->cx0 - cv->x0, e = c->cx1 - cv->x0 + 1;
    if ((int)row >= cv->h || y < c->cy0 || y > c->cy1) return 0;
    if (i < 0) i = 0;
    if (e > n) e = n;
    const uint8_t *b = bayer[y & 3];
    uint16_t *p = c->origin + (cv->x0 + i) * c->xstep + y * c->ystep;
    for (; i < e; i++, p += c->xstep) *p = p4[(cv->tone[bright(px[i])] + b[(cv->x0 + i) & 3]) >> 4];
    return 0;
}

void lk_cover_edge(struct ui *u, int x, int y, int s) { ui_frame(u->c, x - 1, y - 1, x + s, y + s, 1, lk_light(u->t)); }
void lk_cover_none(struct ui *u, int x, int y, int s)
{
    ui_fill(u->c, x, y, x + s - 1, y + s - 1, lk_light(u->t));
    ui_icon(u, UI_ICON_NOTE, x + (s - ui_m.icon) / 2, y + (s - ui_m.icon) / 2, lk_ink(u->t), lk_light(u->t));
}

/* ---- the volume ---- */
int lk_volume_on(unsigned level) { return (int)((level > 100u ? 100u : level) * LK_VOL_CELLS + 50u) / 100; }
void lk_volume(struct ui *u, unsigned vol)
{
    const struct ui_theme *t = u->t;
    int y = u->c->h - LK_SHEET, on = lk_volume_on(vol & 0xFFu), lim = (int)(vol >> 24), i;
    uint16_t bg = lk_light(t), ink = lk_ink(t);
    char v[8];
    ui_fill(u->c, 0, y, u->c->w - 1, u->c->h - 1, bg);
    (void)ui_vol_text(v, vol);
    const char *say = vol & UI_VOL_MUTED ? "Muted" : vol & UI_VOL_REFUSED ? "As loud as Settings allow" : "Volume";
    (void)lk_text(u, LK_VOL_X, y + 13, say, u->bar->body, -1, 0, ink, bg);
    (void)lk_text(u, u->c->w - LK_VOL_X, y + 13, v, u->bar->heading, 1, 0, vol & UI_VOL_MUTED ? lk_mid(t) : ink, bg);
    for (i = 0; i < LK_VOL_CELLS; i++)
        ui_fill(u->c, LK_VOL_X + i * LK_CELL, y + 26, LK_VOL_X + i * LK_CELL + LK_CELL - 2, y + 35,
                i >= on ? lk_ground(t) : vol & UI_VOL_MUTED ? lk_mid(t) : ink);
    if (lim && lim < 100) {                      /* the highest level allowed: a stroke through the bar */
        int x = LK_VOL_X + lk_volume_on((unsigned)lim) * LK_CELL - 1;
        ui_fill(u->c, x, y + 23, x, y + 38, ink);
    }
}

/* ---- what the player says ---- */
void lk_note(struct ui *u, const char *say, const char *why)
{
    int two = why && why[0], b = u->c->h - LK_BAND, y = b - LK_NOTE_H(why), room = u->c->w - 2 * LK_VOL_X;
    uint16_t bg = lk_light(u->t), ink = lk_ink(u->t);
    ui_fill(u->c, 0, y, u->c->w - 1, y + 1, lk_ground(u->t));    /* (an empty cover above has the same shade) */
    ui_fill(u->c, 0, y + 2, u->c->w - 1, b - 1, bg);
    (void)lk_text(u, LK_VOL_X, y + (two ? 27 : 13), say, u->bar->body, -1, room, ink, bg);
    if (two) (void)lk_text(u, LK_VOL_X, y + 47, why, u->bar->caption, -1, room, ink, bg);
}
/* a letter in its cell, turned round where the choice is */
static void letter(struct ui *u, struct ui_box b, const char *s, uint16_t col, uint16_t bg)
{
    ui_fill(u->c, b.x0, b.y0, b.x1, b.y1, bg);
    (void)lk_text(u, (b.x0 + b.x1 + 1) / 2, (b.y0 + b.y1 + 1) / 2, s, u->bar->heading, 0, 0, col, bg);
}
void lk_letters(struct ui *u, const char (*s)[4], int n, int at)
{
    const struct ui_theme *t = u->t;
    int x = (u->c->w - n * LK_NEAR_W) / 2, y = u->c->h - LK_SHEET;
    ui_fill(u->c, 0, y, u->c->w - 1, u->c->h - 1, lk_light(t));
    for (int i = 0; i < n; i++, x += LK_NEAR_W)
        letter(u, (struct ui_box){ x, y + LK_CELL, x + LK_NEAR_W - 1, y + LK_SHEET - LK_CELL - 1 }, s[i], i == at ? lk_ground(t) : lk_ink(t),
               i == at ? lk_ink(t) : lk_light(t));
}
struct ui_box lk_az_box(int rows, int row, int col)
{
    int x = LK_CELL + col * LK_AZ_W, y = LK_BAND + LK_CELL + (LK_AZ_ROOM - rows * LK_AZ_H) / 2 + row * LK_AZ_H;
    return (struct ui_box){ x, y, x + LK_AZ_W - 1, y + LK_AZ_H - 1 };
}
void lk_az_cell(struct ui *u, struct ui_box b, const char *s, int on, int has)
{
    const struct ui_theme *t = u->t;
    letter(u, b, s, has ? on ? lk_ground(t) : lk_ink(t) : on ? lk_mid(t) : lk_light(t), on ? lk_ink(t) : lk_ground(t));
}
