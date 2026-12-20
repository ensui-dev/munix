/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * Hello: the smallest useful MUNIX app. Shows the start block (ABI, heap), counts key presses, shows the time,
 * fills the heap with a pattern and reads it back. Keys: A changes the colour, B quits (exit code 0).
 */
#include "munix/app.h"

static const char hexd[] = "0123456789ABCDEF";
static char *dec(char *p, uint32_t v)
{
    char b[10];
    int n = 0;
    do { b[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n) *p++ = b[--n];
    *p = 0;
    return p;
}
static char *str(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }
static char *hex(char *p, uint32_t v, int w) { while (w--) *p++ = hexd[(v >> (4 * w)) & 15u]; *p = 0; return p; }

static const uint16_t colours[] = { APP_RGB(255, 255, 0), APP_RGB(0, 255, 255), APP_RGB(255, 128, 255),
                                    APP_RGB(128, 255, 128) };
static uint32_t presses;                        /* .bss */
static const char *last_key = "-";
static int colour;                              /* .data would hold a non-zero initialiser */
static const char *const key_names[] = { "?", "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "FN", "PLAY" };

int app_main(const struct app_start *st)
{
    int w = 0, h = 0;
    char line[48], *p;
    if (app_gfx_info(&w, &h) != APP_OK)
        return 2;
    (void)sys_log("HELLO STARTED", 13);

    /* the heap is ours: write a pattern over all of it, read it back */
    uint32_t *heap = (uint32_t *)st->heap_base, nw = st->heap_size / 4u, bad = 0;
    for (uint32_t i = 0; i < nw; i++) heap[i] = i * 2654435761u;
    for (uint32_t i = 0; i < nw; i++) bad += heap[i] != i * 2654435761u;

    app_gfx_fill(0, 0, w, h, APP_RGB(0, 0, 48));
    app_gfx_text(40, 20, "HELLO FROM AN APP", colours[colour], APP_RGB(0, 0, 48), 2);
    p = str(line, "ABI "); p = dec(p, st->abi >> 16); p = str(p, "."); p = dec(p, st->abi & 0xFFFFu);
    p = str(p, "  WINDOW "); p = dec(p, (uint32_t)w); p = str(p, "X"); dec(p, (uint32_t)h);
    app_gfx_text(40, 50, line, APP_RGB(200, 200, 200), APP_RGB(0, 0, 48), 1);
    p = str(line, "HEAP "); p = hex(p, (uint32_t)st->heap_base, 8); p = str(p, " "); p = dec(p, st->heap_size / 1024u);
    p = str(p, " KIB "); p = str(p, bad ? "BAD WORDS " : "CHECKED OK");
    if (bad) dec(p, bad);
    app_gfx_text(40, 62, line, bad ? APP_RGB(255, 64, 64) : APP_RGB(0, 255, 0), APP_RGB(0, 0, 48), 1);
    app_gfx_text(40, 180, "A: COLOUR   B: QUIT", APP_RGB(150, 150, 150), APP_RGB(0, 0, 48), 1);
    app_gfx_text(40, 192, "POWER + B (1 S): STOP ANY APP", APP_RGB(150, 150, 150), APP_RGB(0, 0, 48), 1);

    for (;;) {
        uint32_t s = sys_time_ms() / 1000u;
        p = str(line, "UP "); p = dec(p, s / 60u); p = str(p, ":"); if (s % 60u < 10u) p = str(p, "0");
        p = dec(p, s % 60u); p = str(p, "  KEYS "); p = dec(p, presses); p = str(p, "  LAST "); p = str(p, last_key);
        str(p, "     ");
        app_gfx_text(40, 90, line, colours[colour], APP_RGB(0, 0, 48), 1);
        app_input_wait(250);
        struct app_event e;
        while (app_input_get(&e) == 1) {
            if (e.type != APP_IN_PRESS)
                continue;
            presses++;
            last_key = e.key < sizeof key_names / sizeof key_names[0] ? key_names[e.key] : "?";
            if (e.key == APP_KEY_A) {
                colour = (colour + 1) % 4;
                app_gfx_text(40, 20, "HELLO FROM AN APP", colours[colour], APP_RGB(0, 0, 48), 2);
            }
            if (e.key == APP_KEY_B) {
                (void)sys_log("HELLO: BYE", 10);
                return 0;
            }
        }
    }
}
