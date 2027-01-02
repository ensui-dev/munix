/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* The player's screens as scene nodes. See munix/ui_look_scene.h. */
#include <stddef.h>
#include "munix/ui_look_scene.h"
#include "munix/ui_wait_sign.h"
#include "munix/ui_nodes.h"
#include "munix/ui_shell_view.h"

enum { K_GROUND = 1, K_HEAD, K_FOOT, K_SONG, K_TIME, K_COVER, K_TITLE, K_TITLE2, K_ARTIST, K_ALBUM, K_PLACE, K_DIGITS, K_STATE,
       K_LEFT, K_CELLS, K_FORMAT, K_LEVELS, K_NEXT, K_VOLUME, K_NOTE, K_LEVEL, K_EQ_NAME, K_EQ_AT, K_EQ_RULE, K_EQ_LO, K_EQ_HI, K_EQ, K_EQ_LAST = K_EQ + 4,
       K_LETTER, K_AZ, K_AZ_RULE, K_AZ_NAME, K_AZ_WITH, K_AZ_COUNT, K_MSG, K_MSG_LAST = K_MSG + 7, K_DONE, K_WAIT, K_HELP, K_HELP2, K_RULE, K_ROW0 = 64, K_SIDE = 128 };

static struct ui_box bx(int x0, int y0, int x1, int y1)
{
    struct ui_box b = { x0, y0, x1, y1 };
    return b;
}

/* a text as lk_text places it, only the letters that change drawn again; returns its width */
static int n_text(struct ui_scene *s, uint16_t key, int x, int cy, const char *str, const struct ui_font *f, int right,
                  int room, uint16_t col, uint16_t bg)
{
    char cut[96];
    if (room > 0) {
        ui_text_fit(f, str, room, cut, sizeof cut);
        str = cut;
    }
    int w = ui_text_width(f, str);
    ui_scene_text(s, key, right ? x - w : x, lk_top(f, cy), str, f, col, bg);
    return w;
}

/* ---- the bands ---- */
struct a_head { unsigned pct, vol; uint8_t pct_on; char note[8]; };
static void p_head(struct ui *u, const void *a)
{
    const struct a_head *h = a;
    struct ui v = *u;                            /* (the paint from its arguments only) */
    v.batt_pct = h->pct_on;
    for (unsigned i = 0; i < sizeof v.bar_note; i++) v.bar_note[i] = h->note[i];
    lk_head(&v, ui_scene_str(a, sizeof *h, 0), h->pct, h->vol);
}
struct a_foot { uint8_t n, key[LK_KEYS]; };
static void p_foot(struct ui *u, const void *a)
{
    const struct a_foot *f = a;
    struct lk_hint h[LK_KEYS];
    for (int i = 0; i < f->n; i++) h[i] = (struct lk_hint){ f->key[i], ui_scene_str(a, sizeof *f, i) };
    lk_foot(u, h, f->n);
}
void lk_sc_bands(struct ui_scene *s, struct ui *u, const char *name, const struct ui_now *now, const struct lk_hint *h, int n)
{
    const char *act[LK_KEYS];
    int w = u->c->w, b = u->c->h;
    struct a_head *t = ui_scene_add(s, K_HEAD, bx(0, 0, w - 1, LK_BAND - 1), UI_NODE_OPAQUE, p_head, 0, sizeof *t, &name, 1);
    if (t) {
        t->pct = now->battery;
        t->pct_on = u->batt_pct;
        for (unsigned i = 0, on = 1; i < sizeof t->note; i++) t->note[i] = on && u->bar_note[i] ? u->bar_note[i] : (char)(on = 0);
        t->vol = (now->volume & ~(UI_VOL_LIMIT(255) | UI_VOL_REFUSED)) | (now->volume && now->out ? LK_VOL_AIR : 0u);    /* (the sheet's) */
    }
    if (n > LK_KEYS) n = LK_KEYS;
    for (int i = 0; i < n; i++) act[i] = h[i].act;
    struct a_foot *f = ui_scene_add(s, K_FOOT, bx(0, b - LK_BAND, w - 1, b - 1), UI_NODE_OPAQUE, p_foot, 0, sizeof *f, act, n);
    if (!f) return;
    f->n = (uint8_t)n;
    for (int i = 0; i < n; i++) f->key[i] = h[i].key;
}

/* ---- a list ---- */
struct a_row { int32_t y; uint8_t fl, value, x0; };          /* y first: UI_NODE_MOVES */
static void p_row(struct ui *u, const void *a)
{
    const struct a_row *r = a;
    lk_row(u, r->x0, (int)r->y, ui_scene_str(a, sizeof *r, 0), r->value ? ui_scene_str(a, sizeof *r, 1) : 0, r->fl);
}
struct a_song { int playing, w, on; };
static void p_song(struct ui *u, const void *a)
{
    const struct a_song *p = a;
    lk_song_row(u, ui_scene_str(a, sizeof *p, 0), p->playing, p->w, p->on);
}
static void row_nodes(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first, int marks, int skip,
                      int x0)
{
    int w = u->c->w;
    if (!skip) ui_node_rows_scroll(s, K_ROW0, first, n, bx(x0, LK_BAND, w - 1, LK_BAND + LK_ROW - 1), LK_ROW);
    for (int i = 0; i < n; i++) {
        const char *str[2] = { it[i].label, it[i].value };
        int ry = LK_BAND + (skip + i) * LK_ROW;
        struct a_row *r = ui_scene_add(s, (uint16_t)(K_ROW0 + ((first + i) & 63)), bx(x0, ry, w - 1, ry + LK_ROW - 1),
                                       UI_NODE_OPAQUE | UI_NODE_MOVES, p_row, 0, sizeof *r, str, it[i].value ? 2 : 1);
        if (!r) continue;
        r->y = ry;
        r->x0 = (uint8_t)x0;
        r->value = it[i].value != 0;
        r->fl = (uint8_t)((i == sel ? LK_ON : 0u) | (marks ? LK_MARKS : 0u) | (it[i].enabled ? 0u : LK_OFF) |
                          (marks && it[i].icon == UI_ICON_PLAY ? LK_PLAYING : 0u) | (marks && it[i].icon == UI_ICON_FOLDER ? LK_FOLDER : 0u));
    }
}
static void rows(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first, int marks,
                 const struct ui_now *now, int skip)     /* skip: rows left free above the first */
{
    int w = u->c->w, y = LK_SONG_Y(u);
    if (n > LK_LIST_ROWS - skip) n = LK_LIST_ROWS - skip;
    if (n < LK_LIST_ROWS - skip) ui_node_fill(s, K_GROUND, bx(0, LK_BAND + n * LK_ROW, w - 1, y - 1), lk_ground(u->t));
    row_nodes(s, u, it, n, sel, first, marks, skip, 0);
    char tm[16];
    int none = now->playing < 0, on = sel == LK_SEL_SONG;
    const char *title = none ? "Nothing playing" : now->title ? now->title : "";
    tm[0] = 0;
    if (!none) (void)ui_fmt_time(tm, now->elapsed);
    struct a_song *p = ui_scene_add(s, K_SONG, bx(0, y, w - 1, y + LK_ROW - 1), UI_NODE_OPAQUE, p_song, 0, sizeof *p, &title, 1);
    if (p) {
        p->playing = now->playing;
        p->w = ui_text_width(u->bar->caption, tm);
        p->on = on;
    }
    if (!none) (void)n_text(s, K_TIME, w - LK_EDGE, y + 12, tm, u->bar->caption, 1, 0, on ? lk_ground(u->t) : lk_ink(u->t), on ? lk_ink(u->t) : lk_ground(u->t));
}
void lk_sc_list(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first, int marks,
                const struct ui_now *now)
{
    rows(s, u, it, n, sel, first, marks, now, 0);
}

/* ---- the home without lists ---- */
#define DONE_CELLS 33                            /* the text's width in cells */
#define DONE_Y 120
struct a_done { int n; };
static void p_done(struct ui *u, const void *a)
{
    int n = ((const struct a_done *)a)->n;
    ui_fill(u->c, LK_EDGE, DONE_Y, LK_EDGE + DONE_CELLS * LK_CELL - 1, DONE_Y + 5, lk_ground(u->t));
    for (int i = 0; i < DONE_CELLS; i++)
        ui_fill(u->c, LK_EDGE + i * LK_CELL, DONE_Y, LK_EDGE + i * LK_CELL + 6, DONE_Y + 5, i < n ? lk_ink(u->t) : lk_light(u->t));
}
/* the waiting sign: its pieces, one lit after the other (their shape: munix/ui_wait_sign.h) */
#define WAIT_X LK_EDGE
struct a_wait { int on; };
static void p_wait(struct ui *u, const void *a)
{
    int on = ((const struct a_wait *)a)->on;
    ui_fill(u->c, WAIT_X, WAIT_Y, WAIT_X + WAIT_W - 1, WAIT_Y + WAIT_H - 1, lk_ground(u->t));
    for (int k = 0; k < UI_WAIT_STEPS; k++)
        for (int i = wait_at[k]; i < wait_at[k + 1]; i++) {
            const uint8_t *r = wait_box[i];
            ui_fill(u->c, WAIT_X + r[0], WAIT_Y + r[1], WAIT_X + r[0] + r[2] - 1, WAIT_Y + r[1] + r[3] - 1,
                    k == on ? lk_ink(u->t) : lk_light(u->t));
        }
}
static int d_wait(struct ui *u, const void *oa, const void *na, struct ui_box out[2])     /* the two pieces that change */
{
    int k[2] = { ((const struct a_wait *)oa)->on, ((const struct a_wait *)na)->on };
    (void)u;
    if (k[0] == k[1]) return 0;
    for (int i = 0; i < 2; i++) {
        struct ui_box b = bx(WAIT_W, WAIT_H, 0, 0);
        for (int n = wait_at[k[i]]; n < wait_at[k[i] + 1]; n++) {
            const uint8_t *r = wait_box[n];
            if (r[0] < b.x0) b.x0 = r[0];
            if (r[1] < b.y0) b.y0 = r[1];
            if (r[0] + r[2] - 1 > b.x1) b.x1 = r[0] + r[2] - 1;
            if (r[1] + r[3] - 1 > b.y1) b.y1 = r[1] + r[3] - 1;
        }
        out[i] = bx(WAIT_X + b.x0, WAIT_Y + b.y0, WAIT_X + b.x1, WAIT_Y + b.y1);
    }
    return 2;
}
void lk_sc_home(struct ui_scene *s, struct ui *u, const char *head, const char *line, const char *line2, int done, int wait, const struct ui_item *it,
                int n, int sel, const struct ui_now *now)
{
    int w = u->c->w, x = wait ? WAIT_X + WAIT_W + 14 : LK_EDGE, room = w - LK_EDGE - x;
    uint16_t bg = lk_ground(u->t);
    if (n > LK_LIST_ROWS) n = LK_LIST_ROWS;
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, LK_SONG_Y(u) - n * LK_ROW - 1), bg);
    if (head && head[0]) (void)n_text(s, K_MSG, x, 60, head, u->ty->label, 0, room, lk_ink(u->t), bg);
    if (line && line[0]) (void)n_text(s, K_MSG + 1, x, 84, line, u->ty->caption, 0, room, lk_mid(u->t), bg);
    if (line2 && line2[0]) (void)n_text(s, K_MSG + 2, x, 102, line2, u->ty->caption, 0, room, lk_mid(u->t), bg);
    if (wait) {
        struct a_wait *p = ui_scene_add(s, K_WAIT, bx(WAIT_X, WAIT_Y, WAIT_X + WAIT_W - 1, WAIT_Y + WAIT_H - 1), UI_NODE_OPAQUE,
                                        p_wait, d_wait, sizeof *p, 0, 0);
        if (p) p->on = wait - 1;
    }
    if (done >= 0) {
        struct a_done *d = ui_scene_add(s, K_DONE, bx(LK_EDGE, DONE_Y, LK_EDGE + DONE_CELLS * LK_CELL - 1, DONE_Y + 5),
                                        UI_NODE_OPAQUE, p_done, 0, sizeof *d, 0, 0);
        if (d) d->n = done >= 1000 ? DONE_CELLS : done * DONE_CELLS / 1000;
    }
    rows(s, u, it, n, sel, 0, 0, now, LK_LIST_ROWS - n);
}

/* ---- the song ---- */
#define COVER LK_COVER
#define TEXT_X (LK_EDGE + COVER + 12)
struct a_cover { int (*draw)(void *, struct ui *, int, int, int); void *ctx; uint32_t id; };
static void p_cover(struct ui *u, const void *a)
{
    const struct a_cover *c = a;
    if (!c->draw || c->draw(c->ctx, u, LK_EDGE, LK_BAND + LK_CELL, COVER) != 0)
        lk_cover_none(u, LK_EDGE, LK_BAND + LK_CELL, COVER);
}

#define DIGIT_Y 151
struct a_digits { char t[12]; };
static void p_digits(struct ui *u, const void *a) { lk_digits(u, LK_EDGE, DIGIT_Y, ((const struct a_digits *)a)->t); }
/* from the first digit that differs to the last; another number of digits: all */
static int d_digits(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    const char *o = ((const struct a_digits *)oa)->t, *n = ((const struct a_digits *)na)->t;
    int x = LK_EDGE, x0 = -1, x1 = 0;
    (void)u;
    if (lk_digits_w(o) != lk_digits_w(n)) return -1;
    for (int i = 0; n[i]; i++) {
        char one[2] = { n[i], 0 };
        int w = lk_digits_w(one);
        if (o[i] != n[i]) { x0 = x0 < 0 ? x : x0; x1 = x + w - 1; }
        x += w;
    }
    if (x0 < 0) return 0;
    out[0] = bx(x0, DIGIT_Y, x1, DIGIT_Y + LK_DIGIT_H - 1);
    return 1;
}
struct a_state { int x, playing; };
static void p_state(struct ui *u, const void *a) { lk_state(u, ((const struct a_state *)a)->x, 157, ((const struct a_state *)a)->playing); }

struct a_cells { int on, of; };
static void p_cells(struct ui *u, const void *a)
{
    int from = u->c->cx0 / LK_CELL, to = u->c->cx1 / LK_CELL + 1;
    lk_progress(u, 184, from, to > ((const struct a_cells *)a)->of ? ((const struct a_cells *)a)->of : to, ((const struct a_cells *)a)->on);
}
static int d_cells(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    int o = ((const struct a_cells *)oa)->on, n = ((const struct a_cells *)na)->on, lo = o < n ? o : n, hi = o < n ? n : o;
    (void)u;
    if (((const struct a_cells *)oa)->of != ((const struct a_cells *)na)->of) return -1;
    if (lo == hi) return 0;
    out[0] = bx(lo * LK_CELL, 184, hi * LK_CELL - 2, 190);
    return 1;
}

/* a title on two lines: at the last space that still fits, or, without one (Japanese), after the last letter that does */
static int title2(const struct ui_font *f, const char *s, int room, char one[96], char two[96])
{
    int cut = -1, any = 0, n = 0;
    while (s[n] && n < 95) n++;
    for (int i = 0; i < n; i++) one[i] = s[i];
    one[n] = 0;
    if (ui_text_width(f, one) <= room) return 1;
    for (int i = 1; i < n; i++) {
        if (((unsigned char)s[i] & 0xC0u) == 0x80u) continue;       /* (inside a letter) */
        char c = one[i];
        one[i] = 0;
        int fits = ui_text_width(f, one) <= room;
        one[i] = c;
        if (!fits) break;
        any = i;
        if (c == ' ') cut = i;
    }
    if (cut < 0 && !((unsigned char)s[any] & 0x80u)) {              /* one long Latin word is cut, not broken */
        ui_text_fit(f, s, room, one, 96);
        return 1;
    }
    if (cut < 0) cut = any;
    one[cut] = 0;
    ui_text_fit(f, s + cut + (s[cut] == ' '), room, two, 96);
    return 2;
}

static void n_cover(struct ui_scene *s, const struct ui_now *now)
{
    struct a_cover *c = ui_scene_add(s, K_COVER, bx(LK_EDGE, LK_BAND + LK_CELL, LK_EDGE + COVER - 1, LK_BAND + LK_CELL + COVER - 1),
                                     UI_NODE_OPAQUE, p_cover, 0, sizeof *c, 0, 0);
    if (c) {
        c->draw = now->cover;
        c->ctx = now->cover_ctx;
        c->id = now->cover && !now->cover_ctx ? ui_hash_str(ui_hash_str(UI_HASH_INIT, now->title), now->album) : 0u;
    }
}
/* the time, playing or paused, and how far it is in `of` cells */
static void n_time(struct ui_scene *s, const struct ui_now *now, int of)
{
    struct a_digits d = { { 0 } };
    (void)ui_fmt_time(d.t, now->elapsed);
    int dw = lk_digits_w(d.t), sx = LK_EDGE + dw + 8;
    struct a_digits *p = ui_scene_add(s, K_DIGITS, bx(LK_EDGE, DIGIT_Y, LK_EDGE + dw - 1, DIGIT_Y + LK_DIGIT_H - 1), 0, p_digits, d_digits,
                                      sizeof *p, 0, 0);
    if (p) *p = d;
    struct a_state *q = ui_scene_add(s, K_STATE, bx(sx, 157, sx + 13, 173), 0, p_state, 0, sizeof *q, 0, 0);
    if (q) { q->x = sx; q->playing = now->playing; }
    struct a_cells *l = ui_scene_add(s, K_CELLS, bx(0, 184, of * LK_CELL - 2, 190), 0, p_cells, d_cells, sizeof *l, 0, 0);
    if (l) { l->on = lk_progress_on(now->elapsed, now->length, of); l->of = of; }
}

#define SIDE_X 134                               /* the rule between the song and its options */
#define SIDE_CELLS (SIDE_X / LK_CELL + 1)
void lk_sc_options(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, const struct ui_now *now)
{
    int w = u->c->w, b = u->c->h - LK_BAND - 1;
    if (n > LK_ROWS) n = LK_ROWS;
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, b), lk_ground(u->t));
    n_cover(s, now);
    if (now->playing >= 0) {
        n_time(s, now, SIDE_CELLS);
        if (now->format) (void)n_text(s, K_FORMAT, LK_EDGE, 202, now->format, u->ty->caption, 0, SIDE_X - LK_EDGE - 4, lk_mid(u->t), lk_ground(u->t));
    }
    ui_node_fill(s, K_RULE, bx(SIDE_X, LK_BAND, SIDE_X + 1, b), lk_ink(u->t));
    row_nodes(s, u, it, n, sel, 0, 0, 0, SIDE_X + 2);
}

/* rows and what the chosen one is for */
void lk_sc_help(struct ui_scene *s, struct ui *u, const struct ui_item *it, int n, int sel, int first,
                const char *const help[2], const char *const *side, int side_n, int side_at)
{
    int w = u->c->w, y = LK_BAND + LK_HELP_ROWS * LK_ROW;
    if (n > LK_HELP_ROWS) n = LK_HELP_ROWS;
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND + n * LK_ROW, w - 1, u->c->h - LK_BAND - 1), lk_ground(u->t));
    ui_node_fill(s, K_RULE, bx(0, y, w - 1, y), lk_ink(u->t));
    row_nodes(s, u, it, n, sel, first, 0, 0, side_n ? SIDE_X + 2 : 0);
    if (side_n) {                                /* more about one of a list's rows: the list's names stay beside it */
        ui_node_fill(s, K_SIDE, bx(0, LK_BAND, SIDE_X - 1, y - 1), lk_ground(u->t));
        ui_node_fill(s, K_SIDE + 1, bx(SIDE_X, LK_BAND, SIDE_X + 1, y - 1), lk_ink(u->t));
        for (int i = 0; i < side_n; i++)
            (void)n_text(s, (uint16_t)(K_SIDE + 2 + i), LK_EDGE, LK_BAND + i * LK_ROW + 12, side[i], u->ty->body, 0, SIDE_X - LK_EDGE - 4,
                         i == side_at ? lk_ink(u->t) : lk_mid(u->t), lk_ground(u->t));
    }
    for (int i = 0; i < 2; i++)
        if (help[i][0]) (void)n_text(s, (uint16_t)(K_HELP + i), LK_EDGE, y + 14 + 18 * i, help[i], u->ty->caption, 0, w - 2 * LK_EDGE,
                                     lk_ink(u->t), lk_ground(u->t));
}

#define NOTE_Y (LK_BAND + 5 * LK_ROW)
#define OUT_W 128                                /* the device's name at most: the next song's keeps half the line */
void lk_sc_song(struct ui_scene *s, struct ui *u, const struct ui_now *now)
{
    const struct ui_theme *t = u->t;
    uint16_t bg = lk_ground(t), ink = lk_ink(t), mid = lk_mid(t);
    int w = u->c->w, r = w - LK_EDGE, room = w - TEXT_X - 4, cy = 41;
    char one[96], two[96], b[24];
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, u->c->h - LK_BAND - 1), bg);
    n_cover(s, now);
    int n = title2(u->ty->heading, now->title ? now->title : "", room, one, two);
    (void)n_text(s, K_TITLE, TEXT_X, cy, one, u->ty->heading, 0, 0, ink, bg);
    if (n == 2) (void)n_text(s, K_TITLE2, TEXT_X, cy += 18, two, u->ty->heading, 0, 0, ink, bg);
    if (now->artist && now->artist[0]) (void)n_text(s, K_ARTIST, TEXT_X, cy += 24, now->artist, u->ty->body, 0, room, ink, bg);
    if (now->album && now->album[0]) (void)n_text(s, K_ALBUM, TEXT_X, cy += 20, now->album, u->ty->body, 0, room, mid, bg);
    if (now->track && now->tracks) {
        unsigned k = ui_put(b, sizeof b, ui_put_num(b, sizeof b, 0, now->track, 1), " / ");
        (void)ui_put_num(b, sizeof b, k, now->tracks, 1);
        (void)n_text(s, K_PLACE, TEXT_X, 131, b, u->ty->caption, 0, 0, mid, bg);
    }
    if (now->playing < 0) return;
    if (now->note[0]) {                          /* (the rows under the cover are its own; the bands stay) */
        ui_node_fill(s, K_RULE, bx(0, NOTE_Y, w - 1, NOTE_Y), ink);
        (void)n_text(s, K_LEFT, LK_EDGE, NOTE_Y + 15, now->note[0], u->ty->body, 0, 0, ink, bg);
        for (int i = 0; i < 2; i++) (void)n_text(s, (uint16_t)(K_HELP + i), LK_EDGE, NOTE_Y + 36 + 18 * i, now->note[1 + i], u->ty->caption, 0, w - 2 * LK_EDGE, ink, bg);
        return;
    }
    n_time(s, now, LK_PROGRESS);
    b[0] = '-';
    (void)ui_fmt_time(b + 1, now->length > now->elapsed ? now->length - now->elapsed : 0u);
    if (now->length) (void)n_text(s, K_LEFT, r, 165, b, u->ty->body, 1, 0, ink, bg);
    const char *fm = now->out ? now->out : now->format;      /* (what it is stands in its options too) */
    if (fm) r -= n_text(s, K_FORMAT, r, 202, fm, u->ty->caption, 1, OUT_W, mid, bg) + 8;
    if (now->levels && now->levels[0]) r -= n_text(s, K_LEVELS, r, 202, now->levels, u->ty->caption, 1, 0, mid, bg) + 8;
    if (now->next && now->next[0]) {             /* (the left is its own: empty until it is known, and nothing moves then) */
        (void)ui_put(one, sizeof one, ui_put(one, sizeof one, 0, "Next  "), now->next);
        (void)n_text(s, K_NEXT, LK_EDGE, 202, one, u->ty->caption, 0, r - LK_EDGE - 8, ink, bg);
    }
}

struct a_vol { unsigned vol; uint32_t of; };      /* of: the name's hash, 0: none */
static void p_vol(struct ui *u, const void *a)
{
    const struct a_vol *v = a;
    lk_volume(u, v->vol, v->of ? ui_scene_str(a, sizeof *v, 0) : 0);
}
/* a detent: the cells between, and the number */
static int d_vol(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    unsigned o = ((const struct a_vol *)oa)->vol, n = ((const struct a_vol *)na)->vol;
    int a = lk_volume_on(o & 0xFFu), b = lk_volume_on(n & 0xFFu), y = u->c->h - LK_SHEET, k = 1;
    if (((const struct a_vol *)oa)->of != ((const struct a_vol *)na)->of || (o ^ n) & (UI_VOL_LIMIT(255) | UI_VOL_REFUSED | UI_VOL_MUTED)) return -1;
    out[0] = bx(u->c->w / 2 + LK_EDGE, y + 2, u->c->w - LK_VOL_X - 1, y + 21);
    if (a != b) out[k++] = bx(LK_VOL_X + (a < b ? a : b) * LK_CELL, y + 26, LK_VOL_X + (a < b ? b : a) * LK_CELL - 1, y + 35);
    return k;
}
void lk_sc_volume(struct ui_scene *s, struct ui *u, unsigned vol, const char *out)
{
    struct a_vol *v = ui_scene_add(s, K_VOLUME, bx(0, u->c->h - LK_SHEET, u->c->w - 1, u->c->h - 1), UI_NODE_OPAQUE | UI_NODE_OVER,
                                   p_vol, d_vol, sizeof *v, &out, out ? 1 : 0);
    if (v) *v = (struct a_vol){ vol, out ? ui_hash_str(UI_HASH_INIT, out) | 1u : 0u };
}

struct a_level { int level; };
static void p_level(struct ui *u, const void *a)
{
    const struct a_level *l = a;
    lk_level(u, ui_scene_str(a, sizeof *l, 0), ui_scene_str(a, sizeof *l, 1), l->level);
}
void lk_sc_level(struct ui_scene *s, struct ui *u, const char *say, const char *text, int level)
{
    const char *str[2] = { say, text };
    int b = u->c->h - LK_BAND;
    struct a_level *l = ui_scene_add(s, K_LEVEL, bx(0, b - LK_SHEET, u->c->w - 1, b - 1), UI_NODE_OPAQUE | UI_NODE_OVER,
                                     p_level, 0, sizeof *l, str, 2);
    if (l) l->level = level;
}

static void p_ask(struct ui *u, const void *a)
{
    const struct a_level *l = a;
    const char *s[4];
    for (int k = 0; k < 4; k++) s[k] = ui_scene_str(a, sizeof *l, k);
    lk_ask(u, s[0], s[1], s[2], s[3], l->level);
}
void lk_sc_ask(struct ui_scene *s, struct ui *u, const char *say, const char *why, const char *a, const char *b, int at)
{
    const char *str[4] = { say, why, a, b };
    int y = u->c->h - LK_BAND;
    struct a_level *l = ui_scene_add(s, K_LEVEL, bx(0, y - LK_ASK_H, u->c->w - 1, y - 1), UI_NODE_OPAQUE | UI_NODE_OVER,
                                     p_ask, 0, sizeof *l, str, 4);
    if (l) l->level = at;
}

struct a_eq { int8_t band, gain, on; };
static void p_eq(struct ui *u, const void *a) { const struct a_eq *e = a; lk_eq_band(u, e->band, e->gain, e->on); }
void lk_sc_eq(struct ui_scene *s, struct ui *u, const char *name, const char *level, const char *const band[LK_EQ_BANDS],
              const int8_t gain[LK_EQ_BANDS], int at)
{
    int w = u->c->w, x0 = lk_eq_x(u, 0), x1 = lk_eq_x(u, LK_EQ_BANDS), y = LK_EQ_Y1 + 1 + (u->c->h - LK_BAND - LK_EQ_Y1 - 1) / 2;
    uint16_t bg = lk_ground(u->t), ink = lk_ink(u->t), mid = lk_mid(u->t);
    char say[32];
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, u->c->h - LK_BAND - 1), bg);
    (void)ui_put(say, sizeof say, ui_put(say, sizeof say, ui_put(say, sizeof say, 0, band[at]), "  "), level);
    int lw = n_text(s, K_EQ_AT, w - LK_EDGE, LK_BAND + 12, say, u->bar->caption, 1, 0, mid, bg);
    (void)n_text(s, K_EQ_NAME, LK_EDGE, LK_BAND + 12, name, u->ty->label, 0, w - 2 * LK_EDGE - lw - 12, ink, bg);
    ui_node_fill(s, K_EQ_RULE, bx(0, LK_EQ_Y0 - 1, w - 1, LK_EQ_Y0 - 1), ink);
    for (int k = 0; k < LK_EQ_BANDS; k++) {
        struct a_eq *e = ui_scene_add(s, (uint16_t)(K_EQ + k), bx(x0 + k * LK_EQ_W, LK_EQ_Y0, x0 + (k + 1) * LK_EQ_W - 1, LK_EQ_Y1), UI_NODE_OPAQUE,
                                      p_eq, 0, sizeof *e, 0, 0);
        if (e) *e = (struct a_eq){ (int8_t)k, gain[k], (int8_t)(k == at) };
    }
    (void)n_text(s, K_EQ_LO, x0 + 4, y, band[0], u->bar->caption, 0, 0, mid, bg);
    (void)n_text(s, K_EQ_HI, x1 - 4, y, band[LK_EQ_BANDS - 1], u->bar->caption, 1, 0, mid, bg);
}

struct a_near { uint8_t n, at, k[UI_NEAR]; };
static void p_near(struct ui *u, const void *a)
{
    const struct a_near *l = a;
    char t[UI_NEAR][4];
    for (int i = 0; i < l->n; i++) (void)ui_az_text(l->k[i], t[i]);
    lk_letters(u, (const char (*)[4])t, l->n, l->at);
}
void lk_sc_letters(struct ui_scene *s, struct ui *u, const int *near, int n, int at)
{
    struct a_near *l = ui_scene_add(s, K_LETTER, bx(0, u->c->h - LK_SHEET, u->c->w - 1, u->c->h - 1), UI_NODE_OPAQUE | UI_NODE_OVER,
                                    p_near, 0, sizeof *l, 0, 0);
    if (!l) return;
    l->n = (uint8_t)n;
    l->at = (uint8_t)at;
    for (int i = 0; i < UI_NEAR; i++) l->k[i] = (uint8_t)(i < n ? near[i] : 0);
}

struct a_az { uint32_t has[2]; uint8_t at, rows; };
static void p_az(struct ui *u, const void *a)
{
    const struct a_az *z = a;
    const struct ui_canvas *c = u->c;
    char t[4];
    for (int i = 0; i < z->rows * LK_AZ_COLS; i++) {
        int k = ui_az_at(i / LK_AZ_COLS, i % LK_AZ_COLS);
        struct ui_box b = lk_az_box(z->rows, i / LK_AZ_COLS, i % LK_AZ_COLS);
        if (k < 0 || b.x0 > c->cx1 || b.x1 < c->cx0 || b.y0 > c->cy1 || b.y1 < c->cy0) continue;
        lk_az_cell(u, b, ui_az_text(k, t), k == z->at, (int)(z->has[k >> 5] >> (k & 31) & 1u));
    }
}
/* another letter chosen: the two cells */
static int d_az(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    const struct a_az *o = oa, *n = na;
    int m = 0;
    (void)u;
    if (o->has[0] != n->has[0] || o->has[1] != n->has[1] || o->rows != n->rows) return -1;
    for (int i = 0; i < n->rows * LK_AZ_COLS; i++) {
        int k = ui_az_at(i / LK_AZ_COLS, i % LK_AZ_COLS);
        if (k >= 0 && (k == o->at) != (k == n->at)) out[m++] = lk_az_box(n->rows, i / LK_AZ_COLS, i % LK_AZ_COLS);
    }
    return m;
}
void lk_sc_az(struct ui_scene *s, struct ui *u, int at, const uint32_t has[2], int kana, const char *name, const char *with,
              const char *count)
{
    int w = u->c->w, rows = UI_AZ_ROWS - !kana, y = LK_BAND + 2 * LK_CELL + LK_AZ_ROOM, cw = 0;
    uint16_t bg = lk_ground(u->t), mid = lk_mid(u->t);
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, u->c->h - LK_BAND - 1), bg);
    struct a_az *z = ui_scene_add(s, K_AZ, bx(LK_CELL, lk_az_box(rows, 0, 0).y0, LK_CELL + LK_AZ_COLS * LK_AZ_W - 1, lk_az_box(rows, rows - 1, 0).y1),
                                  0, p_az, d_az, sizeof *z, 0, 0);
    if (z) *z = (struct a_az){ { has[0], has[1] }, (uint8_t)at, (uint8_t)rows };
    ui_node_fill(s, K_AZ_RULE, bx(0, y, w - 1, y), lk_ink(u->t));
    if (name) cw = n_text(s, K_AZ_COUNT, w - LK_EDGE, y + 14, count, u->bar->caption, 1, 0, mid, bg);
    (void)n_text(s, K_AZ_NAME, LK_EDGE, y + 14, name ? name : "Nothing here", u->ty->label, 0, w - 2 * LK_EDGE - cw - 12,
                 name ? lk_ink(u->t) : mid, bg);
    if (name && with) (void)n_text(s, K_AZ_WITH, LK_EDGE, y + 34, with, u->ty->label, 0, w - 2 * LK_EDGE, mid, bg);
}

/* the search: the text, its letters in cells of a row's height, and the first finds under them */
struct a_find { uint8_t at, kana; };
static struct ui_box find_box(int at, int wide)
{
    int i = at % UI_FIND_KANA, x, y;
    if (at >= UI_FIND_KANA) i = at - UI_FIND_KANA;
    x = LK_CELL + i % UI_FIND_COLS * LK_AZ_W;
    y = LK_BAND + LK_ROW + i / UI_FIND_COLS * LK_ROW;
    return bx(x, y, x + (1 + wide) * LK_AZ_W - 1, y + LK_ROW - 1);
}
static void utf8(unsigned k, char t[4])
{
    t[0] = (char)k;
    t[1] = t[3] = 0;
    if (k >= 0x800u) { t[0] = (char)(0xE0u | k >> 12); t[1] = (char)(0x80u | (k >> 6 & 63u)); t[2] = (char)(0x80u | (k & 63u)); }
}
static void p_find(struct ui *u, const void *a)
{
    const struct a_find *z = a;
    const struct ui_canvas *c = u->c;
    int base = z->at < UI_FIND_KANA ? 0 : UI_FIND_KANA, wide;
    for (int i = base; i < (base ? base + 50 : UI_FIND_KANA); i++) {
        unsigned k = ui_find_key(i, &wide);
        struct ui_box b = find_box(i, wide);
        char t[4];
        if (!k || (k == UI_FIND_OTHER && !z->kana) || b.x0 > c->cx1 || b.x1 < c->cx0 || b.y0 > c->cy1 || b.y1 < c->cy0) continue;
        utf8(k, t);
        lk_key(u, b, k == ' ' ? "SPACE" : k != UI_FIND_OTHER ? t : base ? "ABC" : "\xe3\x81\x8b\xe3\x81\xaa", i == z->at, k == ' ' || (k == UI_FIND_OTHER && base));
    }
}
static int d_find(struct ui *u, const void *oa, const void *na, struct ui_box out[2])
{
    const struct a_find *o = oa, *n = na;
    int w;
    (void)u;
    if (o->kana != n->kana || (o->at < UI_FIND_KANA) != (n->at < UI_FIND_KANA)) return -1;
    (void)ui_find_key(o->at, &w);
    out[0] = find_box(o->at, w);
    (void)ui_find_key(n->at, &w);
    out[1] = find_box(n->at, w);
    return 2;
}
void lk_sc_find(struct ui_scene *s, struct ui *u, int at, const char *text, int kana, const struct ui_item *it, int n, int none)
{
    int w = u->c->w, rows = at < UI_FIND_KANA ? 4 : 5, y = LK_BAND + (1 + rows) * LK_ROW, x = LK_EDGE;
    uint16_t bg = lk_ground(u->t), ink = lk_ink(u->t), mid = lk_mid(u->t);
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, u->c->h - LK_BAND - 1), bg);
    if (text[0]) x += n_text(s, K_AZ_NAME, x, LK_BAND + 12, text, u->ty->label, 0, w - 2 * LK_EDGE - 4, ink, bg);
    else (void)n_text(s, K_AZ_WITH, x + 10, LK_BAND + 12, "A song, artist or album", u->ty->label, 0, 0, mid, bg);
    ui_node_fill(s, K_AZ_COUNT, bx(x + 2, LK_BAND + 5, x + 3, LK_BAND + 18), ink);
    ui_node_fill(s, K_AZ_RULE, bx(0, LK_BAND + LK_ROW - 1, w - 1, LK_BAND + LK_ROW - 1), ink);
    struct a_find *z = ui_scene_add(s, K_AZ, bx(LK_CELL, LK_BAND + LK_ROW, LK_CELL + UI_FIND_COLS * LK_AZ_W - 1, y - 1), 0, p_find, d_find, sizeof *z, 0, 0);
    if (z) *z = (struct a_find){ (uint8_t)at, (uint8_t)(kana != 0) };
    if (rows == 5) {                             /* (one request for them all, not one each) */
        char all[3 * 50 + 1];
        int m = 0, wide;
        for (int i = UI_FIND_KANA; i < UI_FIND_KANA + 50; i++) {
            unsigned k = ui_find_key(i, &wide);
            if (k > UI_FIND_OTHER) { utf8(k, all + m); m += 3; }
        }
        ui_text_prefetch(u->ty->label, all);
    }
    row_nodes(s, u, it, n, -1, 0, 0, 1 + rows, 0);
    if (none) (void)n_text(s, K_MSG, LK_EDGE, y + 12, "Nothing found", u->ty->label, 0, 0, mid, bg);
    ui_node_fill(s, K_RULE, bx(0, y, w - 1, y), ink);
}

struct a_note { uint8_t why; };
static void p_note(struct ui *u, const void *a)
{
    const struct a_note *n = a;
    lk_note(u, ui_scene_str(a, sizeof *n, 0), n->why ? ui_scene_str(a, sizeof *n, 1) : 0);
}
void lk_sc_note(struct ui_scene *s, struct ui *u, const char *say, const char *why)
{
    const char *str[2] = { say, why };
    int b = u->c->h - LK_BAND, two = why && why[0];
    struct a_note *n = ui_scene_add(s, K_NOTE, bx(0, b - LK_NOTE_H(why), u->c->w - 1, b - 1), UI_NODE_OPAQUE | UI_NODE_OVER,
                                    p_note, 0, sizeof *n, str, two ? 2 : 1);
    if (n) n->why = (uint8_t)two;
}

/* the next line of s that fits in room, broken at a space, into out; where the rest begins */
static const char *wrap(const struct ui_font *f, const char *s, int room, char out[96])
{
    int cut = 0, i = 0;
    for (; s[i] && i < 95; i++) {
        out[i] = s[i];
        out[i + 1] = 0;
        if (s[i + 1] && s[i + 1] != ' ') continue;
        if (ui_text_width(f, out) > room) break;
        cut = i + 1;
    }
    if (!cut) {                                  /* one word wider than the line: cut to it */
        while (s[i] && s[i] != ' ') i++;
        ui_text_fit(f, out, room, out, 96);
        return s[i] ? s + i + 1 : s + i;
    }
    out[cut] = 0;
    return s[cut] ? s + cut + 1 : s + cut;
}
void lk_sc_msg(struct ui_scene *s, struct ui *u, const char *head, const char *why, const char *fix)
{
    const char *part[3] = { head, why, fix };
    char ln[96];
    int h = 0, w = u->c->w, room = w - 2 * LK_VOL_X;
    uint16_t bg = lk_ground(u->t), key;
    ui_node_fill(s, K_GROUND, bx(0, LK_BAND, w - 1, u->c->h - LK_BAND - 1), bg);
    for (int pass = 0; pass < 2; pass++) {       /* first how high it is, then drawn, in the middle between the bands */
        int y = LK_BAND + (u->c->h - 2 * LK_BAND - h) / 2, y0 = y;
        key = K_MSG;
        for (int p = 0; p < 3; p++) {
            const struct ui_font *f = p ? u->ty->body : u->ty->heading;
            const char *t = part[p];
            if (!t || !t[0]) continue;
            if (y > y0) y += p == 1 ? 8 : 6;
            while (*t && key <= K_MSG_LAST) {
                t = wrap(f, t, room, ln);
                if (pass) (void)n_text(s, key, LK_VOL_X, y + 9, ln, f, 0, 0, p == 2 ? lk_mid(u->t) : lk_ink(u->t), bg);
                y += 18;
                key++;
            }
        }
        h = y - y0;
    }
}
