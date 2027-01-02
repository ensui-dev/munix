/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * What a MUNIX app sees at run time (app ABI 1.0-1.5; specs architecture.md § 5.2-5.5, services.md): the start block
 * its main() gets, the capability slots its permissions fill, and the display and input protocols with inline
 * wrappers over sys_ipc(). The other services (ABI 1.3) are in munix/svc_*.h.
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
#define APP_CAP_PLAYER    2u            /* ABI 1.3: munix/svc_player.h */
#define APP_CAP_MUSIC     3u            /* munix/svc_browser.h */
#define APP_CAP_SETTINGS  4u            /* munix/svc_settings.h */
#define APP_CAP_SYSTEM    5u            /* munix/svc_system.h */
#define APP_CAP_FONT      6u            /* munix/svc_font.h (2026-12-24, F-006) */
#define APP_CAP_DATA      7u            /* munix/svc_data.h */
#define APP_OK            0
/* sys_wait() bits: each says only "look" (read the status page), not what changed */
#define APP_EV_INPUT      0x1u          /* input events are queued */
#define APP_EV_LEASE      0x2u          /* ABI 1.3: the system had the screen, or takes it: lease again, then redraw
                                           EVERYTHING. Nothing drawn before can be taken as still there */
#define APP_EV_PLAYER     0x4u          /* the player's track, state, tags or volume changed */
#define APP_EV_SYSTEM     0x8u          /* battery, USB or screen state changed */
                                        /* (0x10: APP_EV_LIBRARY, munix/svc_library.h) */
#define APP_EV_MEMORY     0x20u         /* ABI 1.4: memory is wanted: sys_mem_info(), then give back what can be spared */

/* ---- display (APP_CAP_DISPLAY) ---------------------------------------------------------------------- */
/* coordinates are in the app's window: (0, 0) top left, win_w x win_h; drawing is clipped to it */
enum {
    APP_GFX_INFO = 1,                   /* -> w1 = width, w2 = height */
    APP_GFX_FILL = 2,                   /* w1 = x | y << 16, w2 = w | h << 16, w3 = RGB565 */
    APP_GFX_TEXT = 3,                   /* w1 = x | y << 16, w2 = fg | bg << 16, w3 = text, w4 = length, w5 = scale */
    APP_GFX_BLIT = 4,                   /* w1 = x | y << 16, w2 = w | h << 16, w3 = RGB565 pixels, row by row */
    /* ABI 1.3, fullscreen apps: the frame-buffer lease (services.md § 3) */
    APP_GFX_LEASE = 5,                  /* -> w1 = frame buffer, w2 = APP_FB_*, w3 = w | h << 16, w4 = board UI id,
                                           w5 = the display page (struct app_display_page) */
    APP_GFX_FLUSH = 6,                  /* w1 = struct app_rect[], w2 = count (<= 4; 0 = the whole screen) */
    APP_GFX_SYNC = 7,                   /* returns once every queued flush is on the panel */
    APP_GFX_RELEASE = 8,                /* also when the screen went off (sys_status.screen_on): the system can use the frame
                                           buffer meanwhile, and sends APP_EV_LEASE when the screen is on again */
};
#define APP_FB_ROWS        0u           /* pixel (x, y) at fb[y * w + x] */
#define APP_FB_COLUMNS_RTL 1u           /* pixel (x, y) at fb[(w - 1 - x) * h + y] (the AP30) */
#define APP_FLUSH_RECTS    4u
struct app_rect { int16_t x0, y0, x1, y1; };     /* inclusive */
/* the display page, read-only to the app */
struct app_display_page {
    uint16_t size, version;
    volatile uint32_t flush_queued, flush_done;  /* equal: no flush is running, drawing needs no APP_GFX_SYNC */
    uint32_t tables_id;                 /* the shared UI tables' id (0 = none offered) */
    const void *tables;                 /* the base's one copy of the board's fonts and themes (ui/core) */
    volatile uint32_t flush_us;         /* the last flush's time on the panel bus (window + DMA), us: a UI measuring
                                           itself (T23); not needed to draw */
};
#define APP_DISPLAY_PAGE_VERSION 1u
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
/* APP_KEY_FN is the system's key: it opens what the system shows over an app, and only the system's own UI gets it. The
   number stays reserved; an app gives it no function */
enum { APP_KEY_UP = 1, APP_KEY_DOWN, APP_KEY_LEFT, APP_KEY_RIGHT, APP_KEY_A, APP_KEY_B, APP_KEY_FN, APP_KEY_PLAY,
       APP_KEY_WHEEL };                /* ABI 1.3: the wheel, when its setting is scroll (services.md § 4) */
enum { APP_IN_PRESS = 1, APP_IN_LONG, APP_IN_REPEAT, APP_IN_RELEASE,
       APP_IN_TURN };                  /* APP_KEY_WHEEL turned: app_event.detents */
enum { APP_IN_GET = 1,                  /* -> w1 = 1 and w2 = key, w3 = type, w4 = time (ms), w5 = detents; or w1 = 0 */
       APP_IN_WHEEL };                  /* w1 = 1: something that scrolls is on the screen; 0: no longer */

struct app_event { uint8_t key, type; int16_t detents; uint32_t t_ms; };   /* detents (ABI 1.3, in what was
                                                                          padding): APP_IN_TURN only, + = up */

#if defined(__wasm__)
SYS_WASM_IMPORT("input_get") int32_t app_input_get(struct app_event *e);   /* 1 = got one, 0 = none, < 0 error */
#else
/* 1 = *e filled, 0 = queue empty, < 0 = error */
static inline int32_t app_input_get(struct app_event *e)
{
    sys_msg m = { { APP_IN_GET, 0, 0, 0, 0, 0 } };
    e->key = e->type = 0;
    e->t_ms = 0;
    e->detents = 0;
    int32_t r = app_req(APP_CAP_INPUT, &m);
    if (r != APP_OK)
        return r;
    if (!m.w[1])
        return 0;
    e->key = (uint8_t)m.w[2];
    e->type = (uint8_t)m.w[3];
    e->t_ms = m.w[4];
    e->detents = (int16_t)m.w[5];
    return 1;
}

/* The wheel is the volume, which the system turns itself. An app that shows something that scrolls asks for its turns
   (APP_KEY_WHEEL) with on = 1, and gives them back with 0 as soon as nothing does. It gets them only while the screen is
   on and the user's setting of the wheel allows it; the system forgets the wish when the app ends. APP_OK, or < 0 (a
   system that doesn't know the call): the volume stays the system's. */
static inline int32_t app_input_wheel(int on)
{
    sys_msg m = { { APP_IN_WHEEL, on != 0, 0, 0, 0, 0 } };
    return app_req(APP_CAP_INPUT, &m);
}
/* the lease (ABI 1.3): the frame buffer and its page; 0 = granted */
struct app_lease { uint16_t *fb; uint32_t format; int w, h; uint32_t board_id; const struct app_display_page *page; };
static inline int32_t app_gfx_lease(struct app_lease *l)
{
    sys_msg m = { { APP_GFX_LEASE, 0, 0, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_DISPLAY, &m);
    if (r == APP_OK) {
        l->fb = (uint16_t *)(uintptr_t)m.w[1];
        l->format = m.w[2];
        l->w = (int)(m.w[3] & 0xFFFFu);
        l->h = (int)(m.w[3] >> 16);
        l->board_id = m.w[4];
        l->page = (const struct app_display_page *)(uintptr_t)m.w[5];
    }
    return r;
}
static inline int32_t app_gfx_flush(const struct app_rect *r, unsigned n)
{
    sys_msg m = { { APP_GFX_FLUSH, (uint32_t)(uintptr_t)r, n, 0, 0, 0 } };
    return app_req(APP_CAP_DISPLAY, &m);
}
/* before drawing: waits only if a flush is still running (one memory read otherwise) */
static inline int32_t app_gfx_sync(const struct app_lease *l)
{
    if (l->page && l->page->flush_done == l->page->flush_queued)
        return APP_OK;
    sys_msg m = { { APP_GFX_SYNC, 0, 0, 0, 0, 0 } };
    return app_req(APP_CAP_DISPLAY, &m);
}
static inline int32_t app_gfx_release(void)
{
    sys_msg m = { { APP_GFX_RELEASE, 0, 0, 0, 0, 0 } };
    return app_req(APP_CAP_DISPLAY, &m);
}
/* a status page copied consistently: its first word is a sequence, odd while the service writes it (services.md
   § 1); 1 = copied, 0 = it kept changing */
static inline int app_page_read(const volatile void *page, void *out, uint32_t size)
{
    const volatile uint32_t *p = (const volatile uint32_t *)page;
    uint32_t *o = (uint32_t *)out;
    for (int tries = 0; tries < 8; tries++) {
        uint32_t s0 = p[0];
        if (s0 & 1u) { sys_yield(); continue; }
        for (uint32_t i = 0; i < size / 4u; i++) o[i] = p[i];
        if (p[0] == s0) return 1;
    }
    return 0;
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
