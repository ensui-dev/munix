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
static const struct sign s_air = { 11, 10, { 0x202, 0x202, 0x603, 0x673, 0x673, 0x673, 0x673, 0x603, 0x202, 0x202 } };     /* by radio */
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
    int bx = 234, r = 228, x;
    if (u->batt_pct) {
        unsigned n = ui_put_num(up, sizeof up, 0, pct > 100u ? 100u : pct, 1);
        (void)ui_put(up, sizeof up, n, "%");
        bx = 252 - lk_text(u, 252, 12, up, f, 1, 0, ink, bg) - 22;
        r = bx - 6;
    }
    x = r;
    if (vol) {
        (void)ui_vol_text(v, vol);
        x = r - lk_text(u, r, 12, v, f, 1, 0, vol & UI_VOL_MUTED ? lk_mid(u->t) : ink, bg) - 11;
        if (vol & LK_VOL_AIR) x -= s_air.w - s_speaker.w;
        sign(u, x, 8, vol & LK_VOL_AIR ? &s_air : &s_speaker, vol & UI_VOL_MUTED ? lk_mid(u->t) : ink);
    }
    if (u->bar_note[0]) x -= lk_text(u, x - LK_CELL, 12, u->bar_note, f, 1, 0, ink, bg) + LK_CELL;
    (void)lk_text(u, 44, 12, ui_cased(u, name, up, sizeof up), f, -1, x - 44 - LK_CELL, ink, bg);
    ui_frame(u->c, bx, 8, bx + 16, 16, 1, ink);     /* the battery: three steps would hide what is left, so whole pixels */
    ui_fill(u->c, bx + 17, 10, bx + 18, 14, ink);
    int n = (int)((pct > 100u ? 100u : pct) * 13u + 50u) / 100;
    if (n) ui_fill(u->c, bx + 2, 10, bx + 1 + n, 14, ink);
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
    int cy = u->c->h - 13, a = 35, b = u->c->w - 35, gap = 12;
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
        b -= w + gap;
    }
    unsigned k = act[LK_LEFT] ? LK_LEFT : LK_RIGHT;
    if (act[k]) {
        int x = (a + b + gap - ui_text_width(f, act[k]) - DISC_W - 2) / 2;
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
    int in = fl & LK_MARKS ? 16 : 8, vw = 0, gap = x0 ? 14 : 18;          /* (beside the cover every pixel counts) */
    ui_fill(u->c, x0, y, u->c->w - 1, y + LK_ROW - 1, bg);
    if (fl & LK_PLAYING) sign(u, a + 4, y + 7, &s_row, col);
    else if (fl & LK_FOLDER) sign(u, a + 2, y + 8, &s_folder, on ? col : lk_mid(t));
    if (value && value[0]) {                     /* the value beside the label, never over it: half the row at most */
        int lw = ui_text_width(u->ty->label, label), room = b - a - in - gap;
        vw = lk_text(u, b - 8, y + 12, value, u->ty->caption, 1, room - (lw < room / 2 ? lw : room / 2),
                     off || on ? col : lk_mid(t), bg);
    }
    (void)lk_text(u, a + in, y + 12, label, u->ty->label, -1, b - a - vw - in - (fl & LK_MARKS ? 16 : gap), col, bg);
}

void lk_song_row(struct ui *u, const char *title, int playing, int time_w, int on)
{
    uint16_t bg = on ? lk_ink(u->t) : lk_ground(u->t), ink = on ? lk_ground(u->t) : lk_ink(u->t);
    int y = LK_SONG_Y(u), room = u->c->w - 2 * LK_EDGE - 12 - time_w - 12;
    ui_fill(u->c, 0, y, u->c->w - 1, y + LK_ROW - 1, bg);
    if (!on) lk_rule(u, y);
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
/* the seven pieces, a..g, none touching another: x, y, width, height */
static const uint8_t seg_box[][4] = {
    { 4, 0, 8, 1 }, { 2, 1, 12, 1 }, { 3, 2, 10, 1 }, { 4, 3, 8, 1 }, { 14, 2, 1, 1 }, { 13, 3, 2, 1 }, { 12, 4, 4, 9 },
    { 12, 15, 4, 13 }, { 5, 24, 6, 4 }, { 0, 15, 4, 13 }, { 1, 2, 1, 1 }, { 1, 3, 2, 1 }, { 0, 4, 4, 9 }, { 5, 12, 6, 4 } };
static const uint8_t seg_at[8] = { 0, 4, 7, 8, 9, 10, 13, 14 };      /* a piece's first box */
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
            ui_fill(u->c, x, y + 8, x + TH - 1, y + 11, ink);
            ui_fill(u->c, x, y + 17, x + TH - 1, y + 20, ink);
            x += 2 * TH;
            continue;
        }
        for (int k = 0; k < 7; k++)
            for (int i = seg_at[k]; i < seg_at[k + 1]; i++) {
                const uint8_t *r = seg_box[i];
                ui_fill(u->c, x + r[0], y + r[1], x + r[0] + r[2] - 1, y + r[1] + r[3] - 1,
                        seg_on[*s - '0'] >> k & 1 ? ink : lk_light(u->t));
            }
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

int lk_progress_on(unsigned elapsed, unsigned length, int of)
{
    if (!length) return 0;
    if (elapsed >= length) return of;
    return (int)(elapsed * (unsigned)of / length);      /* (32 bits hold a song of three years) */
}
void lk_progress(struct ui *u, int y, int from, int to, int on)
{
    for (int i = from; i < to; i++)
        ui_fill(u->c, i * LK_CELL, y, i * LK_CELL + LK_CELL - 2, y + 6, i < on ? lk_ink(u->t) : lk_light(u->t));
}

/* ---- covers ---- */
/* the brightness of an RGB565 pixel, 0..62 */
static inline unsigned bright(uint16_t v) { return ((v >> 11) * 154u + (v >> 5 & 63u) * 150u + (v & 31u) * 58u) >> 8; }

/* a block of 4 x 4 pixels: two colours in the first word, and in the second for each pixel which of four steps between them */
static uint32_t pack_block(const uint16_t *line, unsigned w, unsigned bx, uint32_t *ends)
{
    uint8_t c[16][3];
    int lo[3] = { 63, 63, 63 }, hi[3] = { 0, 0, 0 }, with[3] = { 0, 0, 0 }, d[3], len = 0;
    uint32_t steps = 0;
    for (unsigned i = 0; i < 16; i++) {
        unsigned x = bx * 4u + (i & 3u);
        uint16_t v = line[(i >> 2) * LK_COVER + (x < w ? x : w - 1u)];
        c[i][0] = (uint8_t)(v >> 10 & 62u); c[i][1] = (uint8_t)(v >> 5 & 63u); c[i][2] = (uint8_t)(v << 1 & 62u);
        for (unsigned k = 0; k < 3; k++) {
            if (c[i][k] < lo[k]) lo[k] = c[i][k];
            if (c[i][k] > hi[k]) hi[k] = c[i][k];
        }
    }
    for (unsigned i = 0; i < 16; i++)            /* red and blue go up with green, or down */
        for (unsigned k = 0; k < 3; k += 2) with[k] += (2 * c[i][1] - lo[1] - hi[1]) * (2 * c[i][k] - lo[k] - hi[k]);
    for (unsigned k = 0; k < 3; k++) {
        if (with[k] < 0) { int t = lo[k]; lo[k] = hi[k]; hi[k] = t; }
        d[k] = hi[k] - lo[k];
        len += d[k] * d[k];
    }
    for (unsigned pass = 0; ; pass++) {          /* then again with the ends at the mean of the pixels nearest to each */
        int sum[2][4] = { { 0 } };
        steps = 0;
        for (unsigned i = 0; i < 16 && len; i++) {
            int at = (c[i][0] - lo[0]) * d[0] + (c[i][1] - lo[1]) * d[1] + (c[i][2] - lo[2]) * d[2];
            at = at <= 0 ? 0 : (6 * at + len) / (2 * len);
            if (at > 3) at = 3;
            steps |= (uint32_t)at << (2u * i);
            if (at == 1 || at == 2) continue;
            for (unsigned k = 0; k < 3; k++) sum[at / 3][k] += c[i][k];
            sum[at / 3][3]++;
        }
        if (pass || !sum[0][3] || !sum[1][3]) break;
        len = 0;
        for (unsigned k = 0; k < 3; k++) {
            lo[k] = (2 * sum[0][k] + sum[0][3]) / (2 * sum[0][3]);
            hi[k] = (2 * sum[1][k] + sum[1][3]) / (2 * sum[1][3]);
            d[k] = hi[k] - lo[k];
            len += d[k] * d[k];
        }
    }
    *ends = (uint32_t)(lo[0] >> 1 << 11 | lo[1] << 5 | lo[2] >> 1) | (uint32_t)(hi[0] >> 1 << 11 | hi[1] << 5 | hi[2] >> 1) << 16;
    return steps;
}

void lk_pack_start(struct lk_packer *k, struct lk_pack *to, uint16_t line[LK_PACK_LINE], int w, int h)
{
    k->to = to;
    k->line = line;
    to->w = (uint8_t)(w > LK_COVER ? LK_COVER : w);
    to->h = (uint8_t)(h > LK_COVER ? LK_COVER : h);
    for (unsigned i = 0; i < LK_TONES; i++) k->n[i] = 0;
}

int lk_pack_row(void *packer, uint32_t row, const uint16_t *px, uint32_t w)
{
    struct lk_packer *k = packer;
    struct lk_pack *to = k->to;
    if (row >= to->h) return 0;
    if (w > to->w) w = to->w;
    for (uint32_t i = 0; i < w; i++) {
        k->line[(row & 3u) * LK_COVER + i] = px[i];
        k->n[bright(px[i])]++;
    }
    if (row + 1u == to->h)                       /* the last block row: filled up with the last line */
        for (uint32_t r = row & 3u; r < 3u; r++)
            for (uint32_t i = 0; i < w; i++) k->line[(r + 1u) * LK_COVER + i] = px[i];
    else if ((row & 3u) != 3u) return 0;
    for (unsigned b = 0; b * 4u < to->w; b++) {
        uint32_t *o = to->block[(row >> 2) * (LK_COVER / 4u) + b];
        o[1] = pack_block(k->line, w, b, &o[0]);
    }
    return 0;
}

/* where the picture's own dark and light lie: past the darkest and the lightest 50th of it */
void lk_pack_end(struct lk_packer *k)
{
    uint32_t all = (uint32_t)k->to->w * k->to->h, d = 0, l = 0;
    int lo = 0, hi = LK_TONES - 2;
    while (lo < LK_TONES - 1 && (d += k->n[lo]) * 50u <= all) lo++;
    while (hi > 0 && (l += k->n[hi]) * 50u <= all) hi--;
    if (hi - lo < (LK_TONES - 2) / 2) {          /* at most twice the contrast, round the picture's own middle: a plain */
        int m = (lo + hi) / 2;                   /* picture stays plain, a pale one pale */
        lo = m / 2;
        hi = lo + (LK_TONES - 2) / 2;
    }
    k->to->lo = (uint8_t)lo;
    k->to->hi = (uint8_t)hi;
}

/* brightness -> 0..48: a shade and how far to the next, in 16ths */
static void tones(const struct ui_theme *t, const struct lk_pack *c, uint8_t tone[LK_TONES])
{
    int at[4], k = 0, lo = c->lo, hi = c->hi;
    for (int i = 0; i < 4; i++) at[i] = (int)bright(t->p4[i]);
    int dark = at[0], span = at[3] > dark ? at[3] - dark : 1;
    for (int i = 0; i < 4; i++) at[i] = (at[i] - dark) * 1024 / span;     /* where each shade lies between the ends */
    for (int i = 0; i < LK_TONES; i++) {
        int v = i <= lo ? 0 : i >= hi ? 1024 : (i - lo) * 1024 / (hi - lo);
        while (k < 2 && v >= at[k + 1]) k++;
        int d = at[k + 1] - at[k];
        tone[i] = (uint8_t)(k * 16 + (d > 0 ? ((v - at[k]) * 16 + d / 2) / d : 0));
    }
}

static const uint8_t bayer[4][4] = { { 15, 7, 13, 5 }, { 3, 11, 1, 9 }, { 12, 4, 14, 6 }, { 0, 8, 2, 10 } };
__attribute__((optimize("O2"))) void lk_cover(struct ui *u, int x, int y, const struct lk_pack *pk, int full)
{
    const struct ui_canvas *c = u->c;
    const uint16_t *p4 = u->t->p4;
    uint8_t tone[LK_TONES];
    int x0 = x + (LK_COVER - pk->w) / 2, y0 = y + (LK_COVER - pk->h) / 2;
    if (pk->w < LK_COVER || pk->h < LK_COVER) lk_cover_wait(u, x, y);     /* (a small picture: its box round it) */
    if (!full) tones(u->t, pk, tone);
    int i0 = c->cx0 > x0 ? c->cx0 - x0 : 0, i1 = c->cx1 - x0 < pk->w - 1 ? c->cx1 - x0 : pk->w - 1;
    int r = c->cy0 > y0 ? c->cy0 - y0 : 0, r1 = c->cy1 - y0 < pk->h - 1 ? c->cy1 - y0 : pk->h - 1;
    for (; r <= r1; r++) {
        const uint32_t (*b)[2] = &pk->block[(unsigned)r / 4u * (LK_COVER / 4u)];
        const uint8_t *by = bayer[(y0 + r) & 3];
        uint16_t *p = c->origin + (x0 + i0) * c->xstep + (y0 + r) * c->ystep;
        for (int i = i0; i <= i1; ) {
            uint32_t e = b[i >> 2][0], st = b[i >> 2][1] >> (8u * ((unsigned)r & 3u));
            uint32_t m = e & 0xFFFFu, n = e >> 16, of[4] = { m, 0, 0, n };
            uint32_t r0 = m >> 11, g0 = m >> 5 & 63u, b0 = m & 31u, ra = n >> 11, ga = n >> 5 & 63u, ba = n & 31u;
            of[1] = (2u * r0 + ra + 1u) / 3u << 11 | (2u * g0 + ga + 1u) / 3u << 5 | (2u * b0 + ba + 1u) / 3u;
            of[2] = (r0 + 2u * ra + 1u) / 3u << 11 | (g0 + 2u * ga + 1u) / 3u << 5 | (b0 + 2u * ba + 1u) / 3u;
            if (!full) for (unsigned k = 0; k < 4; k++) of[k] = tone[bright((uint16_t)of[k])];
            int end = (i | 3) < i1 ? (i | 3) : i1;
            for (; i <= end; i++, p += c->xstep) {
                uint32_t v = of[st >> (2u * ((unsigned)i & 3u)) & 3u];
                *p = full ? (uint16_t)v : p4[(v + by[(x0 + i) & 3]) >> 4];
            }
        }
    }
}

void lk_cover_wait(struct ui *u, int x, int y) { ui_fill(u->c, x, y, x + LK_COVER - 1, y + LK_COVER - 1, lk_light(u->t)); }

void lk_cover_none(struct ui *u, int x, int y, int s)
{
    ui_fill(u->c, x, y, x + s - 1, y + s - 1, lk_light(u->t));
    ui_icon(u, UI_ICON_NOTE, x + (s - ui_m.icon) / 2, y + (s - ui_m.icon) / 2, lk_ink(u->t), lk_light(u->t));
}

/* ---- the volume ---- */
int lk_volume_on(unsigned level)                 /* (one block from 1 on: an empty bar is none at all) */
{
    int n = (int)((level > 100u ? 100u : level) * LK_VOL_CELLS + 50u) / 100;
    return !n && level ? 1 : n;
}
/* a sheet with a level: what it is, how much, and the bar in col; lim: the highest allowed, a stroke through it */
static void sheet(struct ui *u, int y, const char *say, const char *text, unsigned level, uint16_t col, int lim)
{
    const struct ui_theme *t = u->t;
    uint16_t bg = lk_light(t), ink = lk_ink(t);
    ui_fill(u->c, 0, y, u->c->w - 1, y + LK_SHEET - 1, bg);
    (void)lk_text(u, LK_VOL_X, y + 13, say, u->bar->body, -1, u->c->w - 2 * LK_VOL_X - 48, ink, bg);
    (void)lk_text(u, u->c->w - LK_VOL_X, y + 13, text, u->bar->heading, 1, 0, col, bg);
    for (int i = 0, on = lk_volume_on(level); i < LK_VOL_CELLS; i++)
        ui_fill(u->c, LK_VOL_X + i * LK_CELL, y + 26, LK_VOL_X + i * LK_CELL + LK_CELL - 2, y + 35, i >= on ? lk_ground(t) : col);
    if (lim && lim < 100) {
        int x = LK_VOL_X + lk_volume_on((unsigned)lim) * LK_CELL - 1;
        ui_fill(u->c, x, y + 23, x, y + 38, ink);
    }
}
void lk_volume(struct ui *u, unsigned vol, const char *of)
{
    char v[8];
    (void)ui_vol_text(v, vol);
    sheet(u, u->c->h - LK_SHEET, vol & UI_VOL_MUTED ? "Muted" : vol & UI_VOL_REFUSED ? "As loud as Settings allow" : of ? of : "Volume", v,
          vol & 0xFFu, vol & UI_VOL_MUTED ? lk_mid(u->t) : lk_ink(u->t), (int)(vol >> 24));
}
void lk_level(struct ui *u, const char *say, const char *text, int level)
{
    int y = u->c->h - LK_BAND - LK_SHEET;
    sheet(u, y, say, text, (unsigned)level, lk_ink(u->t), 0);
    ui_fill(u->c, 0, y + LK_SHEET - 1, u->c->w - 1, y + LK_SHEET - 1, lk_ground(u->t));      /* (the foot has the same shade) */
}

void lk_ask(struct ui *u, const char *say, const char *why, const char *a, const char *b, int at)
{
    uint16_t bg = lk_light(u->t), ink = lk_ink(u->t), gr = lk_ground(u->t);
    int w = u->c->w, y = u->c->h - LK_BAND - LK_ASK_H, m = LK_VOL_X + 8 * LK_CELL, y1 = y + LK_ASK_H - 4;
    ui_fill(u->c, 0, y, w - 1, y + 1, gr);
    ui_fill(u->c, 0, y + 2, w - 1, y + LK_ASK_H - 2, bg);
    ui_fill(u->c, 0, y + LK_ASK_H - 1, w - 1, y + LK_ASK_H - 1, gr);     /* (the foot has the same shade) */
    (void)lk_text(u, LK_VOL_X, y + 14, say, u->bar->body, -1, 0, ink, bg);
    (void)lk_text(u, LK_VOL_X, y + 33, why, u->bar->caption, -1, 0, ink, bg);
    for (int k = 0; k < 2; k++) {
        int x0 = k ? m + LK_CELL : LK_VOL_X - LK_CELL, x1 = k ? w - LK_VOL_X + LK_CELL - 1 : m - 1;
        ui_fill(u->c, x0, y1 - LK_ROW + 1, x1, y1, k == at ? ink : gr);
        (void)lk_text(u, (x0 + x1 + 1) / 2, y1 - LK_ROW / 2 + 1, k ? b : a, u->bar->body, 0, 0, k == at ? gr : ink, k == at ? ink : gr);
    }
}

/* ---- the equaliser ---- */
int lk_eq_x(const struct ui *u, int band) { return (u->c->w - LK_EQ_BANDS * LK_EQ_W) / 2 + band * LK_EQ_W; }
void lk_eq_band(struct ui *u, int band, int gain, int on)
{
    const struct ui_theme *t = u->t;
    int x = lk_eq_x(u, band), x0 = x + 4, x1 = x + LK_EQ_W - 5, mid = (LK_EQ_Y0 + LK_EQ_Y1 + 1) / 2;
    uint16_t bg = on ? lk_ink(t) : lk_ground(t), fg = on ? lk_ground(t) : lk_ink(t);
    ui_fill(u->c, x, LK_EQ_Y0, x + LK_EQ_W - 1, LK_EQ_Y1, bg);
    ui_fill(u->c, x0, mid - 1, x1, mid, on ? fg : lk_mid(t));
    for (int k = 1; k <= LK_EQ_MAX; k++) {       /* a piece is 4 px high, 1 px between two; none lit: faint, and on the bar none */
        int up = gain >= k, dn = -gain >= k;
        if (up || !on) ui_fill(u->c, x0, mid - 2 - k * 5, x1, mid + 1 - k * 5, up ? fg : lk_light(t));
        if (dn || !on) ui_fill(u->c, x0, mid - 3 + k * 5, x1, mid + k * 5, dn ? fg : lk_light(t));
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
void lk_key(struct ui *u, struct ui_box b, const char *s, int on, int word)
{
    const struct ui_theme *t = u->t;
    ui_fill(u->c, b.x0, b.y0, b.x1, b.y1, on ? lk_ink(t) : lk_ground(t));
    (void)lk_text(u, (b.x0 + b.x1 + 1) / 2, (b.y0 + b.y1 + 1) / 2, s, word ? u->bar->caption : u->ty->label, 0, 0, on ? lk_ground(t) : word ? lk_mid(t) : lk_ink(t), on ? lk_ink(t) : lk_ground(t));
}
void lk_az_cell(struct ui *u, struct ui_box b, const char *s, int on, int has)
{
    const struct ui_theme *t = u->t;
    letter(u, b, s, has ? on ? lk_ground(t) : lk_ink(t) : on ? lk_mid(t) : lk_light(t), on ? lk_ink(t) : lk_ground(t));
}
