/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * T47's app: how fast an app runs (docs/t47.md). The same source in three forms: native, checked native code, and for the VM. It plays the
 * real Snake (apps/snake/snake.c, taken in as it is) with a fixed seed and fixed moves, so the same work is done every time.
 */
#if defined(__GNUC__) && !defined(__clang__)     /* both native forms the same way: checked apps are built with -O2, others for size */
#pragma GCC optimize("O2,no-tree-loop-distribute-patterns")
#endif
#include "munix/app.h"

static int draws = 1;
static int32_t t_fill(int x, int y, int w, int h, uint16_t c) { return draws ? app_gfx_fill(x, y, w, h, c) : 0; }
static int32_t t_text(int x, int y, const char *s, uint16_t f, uint16_t b, int k) { return draws ? app_gfx_text(x, y, s, f, b, k) : 0; }
static int32_t t_blit(int x, int y, int w, int h, const uint16_t *p) { return draws ? app_gfx_blit(x, y, w, h, p) : 0; }
int snake_main(const struct app_start *st);
#define app_gfx_fill t_fill
#define app_gfx_text t_text
#define app_gfx_blit t_blit
#define app_main snake_main
#include "../../../../apps/snake/snake.c"
#undef app_gfx_fill
#undef app_gfx_text
#undef app_gfx_blit
#undef app_main

#define LOGIC_STEPS 3000u
#define GAME_STEPS  300u

static char line[41];
static uint32_t at;
static void str(const char *s) { while (*s && at < 40u) line[at++] = *s++; }
static void num(uint32_t v)
{
    char b[11];
    (void)dec(b, v);
    str(b);
}
static void end(void) { (void)sys_log(line, at); at = 0; }
static void one(const char *name, uint32_t v) { str(name); num(v); end(); }

/* a round through every cell of the field: it never ends in a wall or in itself */
static void steer(void)
{
    uint32_t h = head(), x = h % GW, y = h / GW;
    ndx = ndy = 0;
    if (!x) { if (y) ndy = -1; else ndx = 1; }
    else if (y & 1u) { if (x > 1u || y == GH - 1u) ndx = -1; else ndy = 1; }
    else if (x < GW - 1u) ndx = 1;
    else ndy = 1;
}
static void begin(void) { rng = 0x2F6E2B1u; best = 0; new_game(); }
static uint32_t state(void)
{
    uint32_t s = score * 31u + len;
    for (uint32_t i = 0; i < len; i++) s = s * 31u + body[(tail + i) % (GW * GH)];
    return s * 31u + rng;
}

static uint16_t took[GAME_STEPS];
static void game(void)
{
    static const uint16_t upto[] = { 250, 500, 1000, 2000, 4000, 8000 };
    uint32_t n[7] = { 0 };
    for (uint32_t i = 0; i < GAME_STEPS; i++) {
        steer();
        uint64_t t = sys_time_us();
        step();
        uint32_t d = (uint32_t)(sys_time_us() - t), k = i;
        if (d > 65535u) d = 65535u;
        for (; k && took[k - 1u] > d; k--) took[k] = took[k - 1u];       /* in order, for the median */
        took[k] = (uint16_t)d;
        for (k = 0; k < 6u && d >= upto[k]; k++) { }
        n[k]++;
        sys_sleep(5);                            /* the picture is on its way meanwhile, as between two steps of a game */
    }
    str("STEP+DRAW US "); num(took[0]); str(" "); num(took[GAME_STEPS / 2u]); str(" "); num(took[GAME_STEPS - 1u]); end();
    str("HIST");
    for (uint32_t k = 0; k < 7u; k++) { str(" "); num(n[k]); }
    end();
}

static uint8_t a[4096], b[4096];
static __attribute__((noinline)) uint32_t fib(uint32_t n) { return n < 2u ? n : fib(n - 1u) + fib(n - 2u); }
static void pieces(void)
{
    static volatile uint32_t keep = 12345u;
    uint32_t x = keep;
    uint64_t t = sys_time_us();
    for (int i = 0; i < 20000; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; }
    keep = x;
    uint32_t t1 = (uint32_t)(sys_time_us() - t);
    t = sys_time_us();
    keep = fib(keep ? 18u : 17u);
    uint32_t t2 = (uint32_t)(sys_time_us() - t);
    t = sys_time_us();
    for (uint32_t r = 0; r < 5u; r++) for (uint32_t i = 0; i < 4096u; i++) b[i] = (uint8_t)(a[4095u - i] + b[i] + r);
    keep = b[77];
    uint32_t t3 = (uint32_t)(sys_time_us() - t);
    t = sys_time_us();
    for (int i = 0; i < 1000; i++) (void)sys_time_us();
    uint32_t t4 = (uint32_t)(sys_time_us() - t);
    str("MIX "); num(t1); str(" CALLS "); num(t2); str(" BYTES "); num(t3); end();
    one("1000 SYSTEM CALLS US ", t4);
}

int app_main(const struct app_start *st)
{
    (void)st;
    int w, h;
    if (app_gfx_info(&w, &h) != APP_OK) return 2;
    ox = (w - GW * CELL) / 2;
    oy = (h - GH * CELL) / 2 + 6;
    make_sprite();

    draws = 0;
    begin();
    uint64_t t = sys_time_us();
    for (uint32_t i = 0; i < LOGIC_STEPS; i++) { steer(); step(); }
    uint32_t d = (uint32_t)(sys_time_us() - t), sum = state();
    one("3000 STEPS, NO DRAWING US ", d);
    str("STATE "); num(sum); str(" SCORE "); num(score); str(over ? " OVER" : " GOES ON"); end();

    draws = 1;
    (void)app_gfx_fill(0, 0, w, h, BG);
    begin();
    sys_sleep(50);
    game();
    pieces();

    /* each press of A draws one cell; the system measures how long that takes until the panel has it. B ends the app */
    (void)sys_log("READY", 5);
    for (uint32_t k = 0;;) {
        struct app_event e;
        (void)app_input_wait(1000);
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS) continue;
            if (e.key == APP_KEY_B) return 0;
            if (e.key == APP_KEY_A) cell(200, k++ & 1u ? HEAD : BODY);
        }
    }
}
