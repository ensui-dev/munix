/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Memory: how an app gets memory while it runs and gives it back ("pool = true" in its component.toml). Each piece here stands
 * for something that is nice to have and can be made again: a cache, a decoded picture. Two rules make it work:
 *   - a piece can be refused, at the start and at any later time, and the app runs on without it;
 *   - when APP_EV_MEMORY comes, the app gives back what it misses least until nothing more is wanted.
 * Keys: A gets a piece, B gives one back, or quits when there is none.
 */
#include "munix/app.h"

#define PIECE 16384u
#define PIECES 12
#define BG APP_RGB(0, 0, 48)
static uint32_t *piece[PIECES];                  /* the oldest first; the last one is missed least */
static int n;
static uint32_t refused, asked, bad;

static char *str(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *dec(char *p, uint32_t v)
{
    char b[10];
    int k = 0;
    do { b[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k) *p++ = b[--k];
    *p = 0;
    return p;
}

static uint32_t word(const uint32_t *w) { return (uint32_t)(uintptr_t)w * 2654435761u; }
static void get(void)
{
    if (n == PIECES) return;
    uint32_t *p = sys_mem_get(PIECE, SYS_MEM_ASK);
    if (!p) { refused++; return; }
    for (uint32_t i = 0; i < PIECE / 4u; i++) {
        bad += p[i] != 0;                        /* a piece comes cleared */
        p[i] = word(&p[i]);
    }
    piece[n++] = p;
}
/* nothing may use a piece any more when it goes back: here the check that it is still as we left it is the last use */
static void put(void)
{
    uint32_t *p = piece[--n];
    piece[n] = 0;
    for (uint32_t i = 0; i < PIECE / 4u; i++) bad += p[i] != word(&p[i]);
    (void)sys_mem_put(p, PIECE);
}

static void line(int y, const char *what, uint32_t v, const char *unit)
{
    char s[40], *p = str(s, what);
    p = str(dec(p, v), unit);
    while (p < s + 30) *p++ = ' ';
    *p = 0;
    app_gfx_text(40, y, s, APP_RGB(220, 220, 220), BG, 1);
}

int app_main(const struct app_start *st)
{
    int w, h;
    struct sys_mem_info m = { 0 };
    (void)st;
    if (app_gfx_info(&w, &h) != APP_OK) return 2;
    app_gfx_fill(0, 0, w, h, BG);
    app_gfx_text(40, 20, "MEMORY", APP_RGB(255, 255, 0), BG, 2);
    app_gfx_text(40, 192, "A: GET 16 KIB   B: GIVE BACK / QUIT", APP_RGB(150, 150, 150), BG, 1);
    if (sys_mem_info(&m) != SYS_OK) app_gfx_text(40, 50, "THIS FIRMWARE HAS NONE TO GIVE", APP_RGB(255, 128, 0), BG, 1);
    for (;;) {
        uint32_t got = 0;
        (void)sys_mem_info(&m);
        line(70, "HELD    ", m.held / 1024u, " KIB");
        line(82, "FREE    ", m.free / 1024u, " KIB");
        line(94, "LARGEST ", m.largest / 1024u, " KIB");
        line(114, "REFUSED ", refused, " TIMES");
        line(126, "ASKED   ", asked, " TIMES");
        line(138, "BAD     ", bad, " WORDS");
        (void)sys_wait(APP_EV_INPUT | APP_EV_MEMORY, SYS_FOREVER, &got);
        if (got & APP_EV_MEMORY) {
            asked++;
            while (n && sys_mem_info(&m) == SYS_OK && m.wanted) put();
        }
        struct app_event e;
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS) continue;
            if (e.key == APP_KEY_A) get();
            if (e.key == APP_KEY_B) {
                if (!n) return bad ? 1 : 0;
                put();
            }
        }
    }
}
