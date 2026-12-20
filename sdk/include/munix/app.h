/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * What a MUNIX app sees at run time (app ABI 1.0; specs architecture.md § 5.2-5.5): the start block its main()
 * gets, the capability slots its permissions fill, and the two service protocols of v1 (display, input) with
 * inline wrappers over sys_ipc().
 *
 * Every request is one SYS_CALL with a 6-word message; the reply's word 0 is the service's status (APP_OK or a
 * negative SYS_E* value). Pointers in a request must lie inside the app's own memory, or the service refuses them
 * with SYS_EFAULT.
 */
#ifndef MUNIX_APP_H
#define MUNIX_APP_H

#include <stdint.h>
#include "munix/sys.h"
#include "munix/mapp.h"

/* the start block: app_main(const struct app_start *) */
struct app_start {
    uint32_t abi;                       /* the system's SYS_ABI_VERSION */
    uint32_t perms;                     /* MAPP_P_* granted (capability slot n holds permission bit n) */
    uintptr_t heap_base;                /* free memory between the bss and the stack, zeroed */
    uint32_t heap_size;
    uint16_t win_w, win_h;              /* the drawing area (display permission) */
    uintptr_t region_base;              /* the app's memory (its region): syscall pointers must lie inside; the */
    uint32_t region_size;               /* system checks the words just outside it (M11; were reserved, zero) */
    uintptr_t arg;                      /* ABI 1.2: launch data from the system (the VM: the module to run), */
    uint32_t arg_len;                   /* in the app's memory; 0 = none */
};

#define APP_CAP_DISPLAY   0u
#define APP_CAP_INPUT     1u
#define APP_OK            0
#define APP_EV_INPUT      0x1u          /* sys_wait() bit: input events are queued */

/* ---- display (APP_CAP_DISPLAY) ---------------------------------------------------------------------- */
/* coordinates are in the app's window: (0, 0) top left, win_w x win_h; drawing is clipped to it */
enum {
    APP_GFX_INFO = 1,                   /* -> w1 = width, w2 = height */
    APP_GFX_FILL = 2,                   /* w1 = x | y << 16, w2 = w | h << 16, w3 = RGB565 */
    APP_GFX_TEXT = 3,                   /* w1 = x | y << 16, w2 = fg | bg << 16, w3 = text, w4 = length, w5 = scale */
    APP_GFX_BLIT = 4,                   /* w1 = x | y << 16, w2 = w | h << 16, w3 = RGB565 pixels, row by row */
};
#define APP_RGB(r, g, b) ((uint16_t)((((r) & 0xF8u) << 8) | (((g) & 0xFCu) << 3) | ((b) >> 3)))
#define APP_FONT_W 6                    /* text: 5 x 7 glyphs in a 6 x 8 cell, times scale */
#define APP_FONT_H 8

#if defined(__wasm__)
/* the interpreted tier (M11b): the same calls, provided by the VM (apps/wasmvm) as imports of module "munix"; the
   VM checks every pointer against the module's own memory before it passes anything on */
SYS_WASM_IMPORT("gfx_info") int32_t app_gfx_info(int *w, int *h);
SYS_WASM_IMPORT("gfx_fill") int32_t app_gfx_fill(int x, int y, int w, int h, uint32_t c);
SYS_WASM_IMPORT("gfx_text") int32_t app_gfx_text_n(int x, int y, const char *s, uint32_t n, uint32_t fgbg, int scale);
SYS_WASM_IMPORT("gfx_blit") int32_t app_gfx_blit(int x, int y, int w, int h, const uint16_t *px);
static inline int32_t app_gfx_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return app_gfx_text_n(x, y, s, n, (uint32_t)fg | (uint32_t)bg << 16, scale);
}
#else
static inline int32_t app_req(uint32_t cap, sys_msg *m)
{
    int32_t r = sys_ipc(cap, m, m);
    return r != SYS_OK ? r : (int32_t)m->w[0];
}
static inline uint32_t app_xy(int x, int y) { return (uint32_t)(x & 0xFFFF) | (uint32_t)(y & 0xFFFF) << 16; }

static inline int32_t app_gfx_info(int *w, int *h)
{
    sys_msg m = { { APP_GFX_INFO, 0, 0, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_DISPLAY, &m);
    if (r == APP_OK) { *w = (int)m.w[1]; *h = (int)m.w[2]; }
    return r;
}
static inline int32_t app_gfx_fill(int x, int y, int w, int h, uint16_t c)
{
    sys_msg m = { { APP_GFX_FILL, app_xy(x, y), app_xy(w, h), c, 0, 0 } };
    return app_req(APP_CAP_DISPLAY, &m);
}
static inline int32_t app_gfx_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
    uint32_t n = 0;
    while (s[n]) n++;
    sys_msg m = { { APP_GFX_TEXT, app_xy(x, y), (uint32_t)fg | (uint32_t)bg << 16, (uint32_t)(uintptr_t)s, n,
                    (uint32_t)scale } };
    return app_req(APP_CAP_DISPLAY, &m);
}
static inline int32_t app_gfx_blit(int x, int y, int w, int h, const uint16_t *px)
{
    sys_msg m = { { APP_GFX_BLIT, app_xy(x, y), app_xy(w, h), (uint32_t)(uintptr_t)px, 0, 0 } };
    return app_req(APP_CAP_DISPLAY, &m);
}
/* text of a known length (no NUL needed); fgbg = fg | bg << 16 */
static inline int32_t app_gfx_text_n(int x, int y, const char *s, uint32_t n, uint32_t fgbg, int scale)
{
    sys_msg m = { { APP_GFX_TEXT, app_xy(x, y), fgbg, (uint32_t)(uintptr_t)s, n, (uint32_t)scale } };
    return app_req(APP_CAP_DISPLAY, &m);
}

#endif /* __wasm__ */

/* ---- input (APP_CAP_INPUT) ----------------------------------------------------------------------------- */
/* stable key codes (not the board's): the system keeps Power, the wheel and the kill chord (Power + B) */
enum { APP_KEY_UP = 1, APP_KEY_DOWN, APP_KEY_LEFT, APP_KEY_RIGHT, APP_KEY_A, APP_KEY_B, APP_KEY_FN, APP_KEY_PLAY };
enum { APP_IN_PRESS = 1, APP_IN_LONG, APP_IN_REPEAT, APP_IN_RELEASE };
enum { APP_IN_GET = 1 };                /* -> w1 = 1 and w2 = key, w3 = type, w4 = time (ms); or w1 = 0: none */

struct app_event { uint8_t key, type; uint32_t t_ms; };

#if defined(__wasm__)
SYS_WASM_IMPORT("input_get") int32_t app_input_get(struct app_event *e);   /* 1 = got one, 0 = none, < 0 error */
#else
/* 1 = *e filled, 0 = queue empty, < 0 = error */
static inline int32_t app_input_get(struct app_event *e)
{
    sys_msg m = { { APP_IN_GET, 0, 0, 0, 0, 0 } };
    e->key = e->type = 0;
    e->t_ms = 0;
    int32_t r = app_req(APP_CAP_INPUT, &m);
    if (r != APP_OK)
        return r;
    if (!m.w[1])
        return 0;
    e->key = (uint8_t)m.w[2];
    e->type = (uint8_t)m.w[3];
    e->t_ms = m.w[4];
    return 1;
}
#endif /* __wasm__ */
/* wait up to ms (SYS_FOREVER) for input; 1 = events queued, 0 = timeout */
static inline int app_input_wait(uint32_t ms)
{
    uint32_t got = 0;
    (void)sys_wait(APP_EV_INPUT, ms, &got);
    return (got & APP_EV_INPUT) != 0;
}

#if defined(__wasm__)
__attribute__((export_name("app_main")))
#endif
int app_main(const struct app_start *start);     /* the app; its return value is the exit code */

#endif
