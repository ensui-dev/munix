/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Snake: steer with the D-pad, eat the apples, don't hit the wall or yourself. A starts a new game, B quits.
 * The best score is kept (munix/svc_data.h).
 * Draws only what changes each step (the new head, the old tail, the apple), the apple as a sprite blit.
 */
#include "munix/app.h"
#include "munix/svc_data.h"

#define CELL 10
#define GW 24
#define GH 16
#define BG    APP_RGB(0, 24, 0)
#define FIELD APP_RGB(0, 0, 0)
#define BODY  APP_RGB(80, 220, 80)
#define HEAD  APP_RGB(200, 255, 120)
#define TEXT  APP_RGB(220, 220, 220)

static int ox, oy;                              /* field origin in the window */
static uint16_t body[GW * GH];                  /* ring of cells, y * GW + x; head at (tail + len - 1) */
static uint32_t tail, len;
static uint8_t occupied[GW * GH];
static int dx = 1, dy, ndx = 1, ndy;
static uint16_t apple;
static uint32_t score, best, rng = 0x12345678u;
static uint16_t sprite[CELL * CELL];
static int over;
/* what is kept. known: it was loaded, or there was none; before that nothing is saved, or a low score could replace a high one */
static struct { uint32_t version, best; } kept;
static int known;

static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static void cell(uint32_t c, uint16_t col) { app_gfx_fill(ox + (int)(c % GW) * CELL, oy + (int)(c / GW) * CELL, CELL, CELL, col); }
static uint32_t head(void) { return body[(tail + len - 1u) % (GW * GH)]; }

static void make_sprite(void)
{
    for (int y = 0; y < CELL; y++)
        for (int x = 0; x < CELL; x++) {
            int cx = 2 * x - (CELL - 1), cy = 2 * y - (CELL - 1), r2 = cx * cx + cy * cy;
            sprite[y * CELL + x] = r2 <= 81 ? (r2 <= 16 && x < CELL / 2 && y < CELL / 2 ? APP_RGB(255, 160, 160)
                                                                                          : APP_RGB(230, 30, 30))
                                            : FIELD;
        }
    sprite[1 * CELL + 5] = sprite[0 * CELL + 5] = APP_RGB(120, 80, 0);  /* the stalk */
}

static void place_apple(void)
{
    if (len >= GW * GH)
        return;
    do apple = (uint16_t)(rnd() % (GW * GH)); while (occupied[apple]);
    app_gfx_blit(ox + (apple % GW) * CELL, oy + (apple / GW) * CELL, CELL, CELL, sprite);
}

static char *dec(char *p, uint32_t v)
{
    char b[10];
    int n = 0;
    do { b[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = b[--n];
    *p = 0;
    return p;
}

static void status(const char *msg)
{
    char s[48], *p = s;
    const char *a = "SCORE ", *b = "  BEST ";
    while (*a) *p++ = *a++;
    p = dec(p, score);
    while (*b) *p++ = *b++;
    p = dec(p, best);
    while (p < s + 22) *p++ = ' ';
    *p = 0;
    app_gfx_text(ox, oy - 12, s, TEXT, BG, 1);
    app_gfx_text(ox + 140, oy - 12, msg, over ? APP_RGB(255, 80, 80) : TEXT, BG, 1);
}

static void new_game(void)
{
    for (unsigned i = 0; i < GW * GH; i++)
        occupied[i] = 0;
    app_gfx_fill(ox, oy, GW * CELL, GH * CELL, FIELD);
    tail = 0;
    len = 3;
    for (uint32_t i = 0; i < len; i++) {
        body[i] = (uint16_t)((GH / 2) * GW + 4 + i);
        occupied[body[i]] = 1;
        cell(body[i], i + 1 == len ? HEAD : BODY);
    }
    dx = ndx = 1;
    dy = ndy = 0;
    score = 0;
    over = 0;
    place_apple();
    status("A: NEW  B: QUIT");
}

static void step(void)
{
    if ((ndx != -dx || ndy != -dy) && (ndx || ndy)) { dx = ndx; dy = ndy; }
    uint32_t h = head();
    int x = (int)(h % GW) + dx, y = (int)(h / GW) + dy;
    if (x < 0 || x >= GW || y < 0 || y >= GH) { over = 1; status("GAME OVER - A  "); return; }
    uint32_t n = (uint32_t)(y * GW + x);
    int grow = n == apple;
    if (!grow) {                                /* the tail moves first, so the head may take its cell */
        uint32_t t = body[tail];
        occupied[t] = 0;
        cell(t, FIELD);
        tail = (tail + 1u) % (GW * GH);
        len--;
    }
    if (occupied[n]) { over = 1; status("GAME OVER - A  "); return; }
    cell(h, BODY);
    body[(tail + len) % (GW * GH)] = (uint16_t)n;
    len++;
    occupied[n] = 1;
    cell(n, HEAD);
    if (grow) {
        score++;
        if (score > best) best = score;
        status("A: NEW  B: QUIT");
        place_apple();
    }
}

static void load(void)
{
    int32_t n = app_data_load(&kept, sizeof kept);
    known = n == APP_DATA_ENONE || (n == (int32_t)sizeof kept && kept.version == 1u);
    if (n != (int32_t)sizeof kept || kept.version != 1u) kept.best = 0;
    if (kept.best > best) best = kept.best;
}
/* when a game is over, never in one. What didn't work is tried again after the next */
static void save(void)
{
    if (!known) load();
    if (!known || best <= kept.best) return;
    uint32_t was = kept.best;
    kept.version = 1;
    kept.best = best;
    if (app_data_save(&kept, sizeof kept) < 0) kept.best = was;
}

int app_main(const struct app_start *st)
{
    (void)st;
    int w, h;
    if (app_gfx_info(&w, &h) != APP_OK)
        return 2;
    ox = (w - GW * CELL) / 2;
    oy = (h - GH * CELL) / 2 + 6;
    rng ^= sys_time_ms() * 2654435761u;
    make_sprite();
    app_gfx_fill(0, 0, w, h, BG);
    app_gfx_text(ox + 60, 4, "S N A K E", APP_RGB(120, 255, 120), BG, 1);
    load();
    new_game();
    uint32_t next = sys_time_ms() + 150u;      /* wrap-safe: compare differences */
    for (;;) {
        int32_t left = (int32_t)(next - sys_time_ms());
        if (left > 0)
            app_input_wait((uint32_t)left);
        struct app_event e;
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS)
                continue;
            if (e.key == APP_KEY_UP) { ndx = 0; ndy = -1; }
            if (e.key == APP_KEY_DOWN) { ndx = 0; ndy = 1; }
            if (e.key == APP_KEY_LEFT) { ndx = -1; ndy = 0; }
            if (e.key == APP_KEY_RIGHT) { ndx = 1; ndy = 0; }
            if (e.key == APP_KEY_A) { if (!over) save(); new_game(); next = sys_time_ms() + 150u; }
            if (e.key == APP_KEY_B) { save(); return (int)score; }
        }
        uint32_t now = sys_time_ms();
        if ((int32_t)(now - next) >= 0) {
            if (!over) {
                step();
                if (over) save();
            }
            uint32_t ms = 150u - (score * 4u < 90u ? score * 4u : 90u);
            next += ms;
            if ((int32_t)(now - next) > 0) next = now;
        }
    }
}
