/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The screens of a small firmware. A page is a table entry: what it draws (or its rows), what its keys do, and when it
 * looks different next. The owner's loop is the same for every firmware:
 *
 *   for (;;) {
 *       k_wait(BIT_INPUT, ui_pages_wait(&p, now_ms()) * K_TICKS_PER_MS, &got);
 *       while (input_get(&e)) ui_pages_event(&p, the key's enum ui_ev, e.type == INPUT_REPEAT, e.t_ms);
 *       int n = ui_pages_draw(&p, now_ms());                  (after disp_wait(): it draws into the frame buffer)
 *       for (int i = 0; i < n; i++) disp_touch_rect(scene.rect[i].x0, ...);
 *       if (n) disp_flush();
 *   }
 *
 * A page is built as a list of nodes (munix/ui_nodes.h) each time, and only what differs from the last time is drawn
 * and sent (munix/ui_scene.h), so build() just says what the screen shows now. Pages are constant tables; the stack
 * keeps only where the user is in each. Drawing needs about 2 KB of the calling task's stack. The scene's size is the
 * product's, [ui] scene = { nodes = 48, arena = 1536 } when it says nothing (5.9 KB of RAM); 16 and 512 (2.6 KB) do for
 * pages of a few texts, 24 and 1024 with lists. Too small a scene still draws right, but all of it each time.
 */
#ifndef MUNIX_UI_PAGES_H
#define MUNIX_UI_PAGES_H

#include <stdint.h>
#include "munix/ui_nav.h"
#include "munix/ui_nodes.h"

#define UI_PAGES_DEPTH 6
#define UI_PAGE_ROWS 12                          /* rows visible at most */
#define UI_PAGE_KEYS 0xFE00u                     /* a page's own nodes: keys 1 .. UI_PAGE_KEYS - 1 */

struct ui_pages;

/* a settings row: a value with choices (change), or a way to another page (page), or something it does (OK: act) */
struct ui_row {
    const char *label;
    void (*value)(void *ctx, char *b, unsigned n);           /* NULL: none shown */
    void (*change)(void *ctx, int dir);                      /* Left -1, Right and OK +1 */
    const struct ui_page *page;
    void (*act)(struct ui_pages *p, void *ctx);
};

struct ui_page {
    const char *title;                           /* the status bar's; NULL: the product's name */
    void *ctx;                                   /* given to every function of the page */
    /* what the page shows between the bars now; returns the ms until that changes by itself, UI_WAKE_NEVER: only
       through an event */
    uint32_t (*build)(struct ui_pages *p, void *ctx, uint32_t now_ms);
    /* an event: 1 the page did something with it, 0 what it does everywhere (lists: move, open; Back: leave) */
    int (*event)(struct ui_pages *p, void *ctx, enum ui_ev ev, int arg, uint32_t t_ms);
    /* what the keys do now, into h; returns how many (at most UI_HINTS). NULL: no hints. While p->popup is open the
       keys are the popup's: say what Back does then ("B Keep them"), or return 0 */
    int (*hints)(struct ui_pages *p, void *ctx, struct ui_hint h[UI_HINTS]);
    /* a page of rows instead of build: a table ... */
    const struct ui_row *rows;
    int nrows;
    /* ... or a list made as it is shown: how many, row i into *it (its texts in the two buffers), OK on row i */
    int (*count)(void *ctx);
    void (*item)(void *ctx, int i, struct ui_item *it, char label[64], char value[24]);
    void (*open)(struct ui_pages *p, void *ctx, int i);
};

struct ui_pages {
    struct ui_scene *s;
    struct ui_canvas c;
    struct ui u;                                 /* the theme's colours and fonts, for build() */
    struct { const struct ui_page *page; int sel, first; } at[UI_PAGES_DEPTH];
    int depth;                                   /* at[depth] is shown */
    uint32_t hold_t0, due;                       /* when the held key went down; when the page changes by itself */
    uint8_t dirty, timed, off, battery, row_size;
    uint8_t look;                                /* another look: everything is drawn again */
    const struct ui_popup *popup;                /* over the page; it takes the keys until it is closed */
    void (*popup_node)(struct ui_scene *, struct ui *, uint16_t, const struct ui_popup *);   /* its drawing: linked
                                                    only into a firmware that calls ui_pages_popup */
};

/* px: the display's frame buffer; the first page. row_size: 0 compact, 1 normal, 2 large */
void ui_pages_init(struct ui_pages *p, struct ui_scene *s, uint16_t *px, const struct ui_theme *t, int font_style,
                   int row_size, const struct ui_page *first);
/* arg: Up / Down / Left / Right 1 when the key is held and repeats, else 0; the wheel its detents (+ = up) */
void ui_pages_event(struct ui_pages *p, enum ui_ev ev, int arg, uint32_t t_ms);
/* draws what changed: the number of rectangles of s->rect[] to send, 0 none */
int ui_pages_draw(struct ui_pages *p, uint32_t now_ms);
/* the ms until ui_pages_draw has something to do: 0 now, UI_WAKE_NEVER after an event */
uint32_t ui_pages_wait(const struct ui_pages *p, uint32_t now_ms);

void ui_pages_push(struct ui_pages *p, const struct ui_page *page);    /* at the deepest place it takes this one's */
void ui_pages_back(struct ui_pages *p);                                /* the first page stays */
void ui_pages_changed(struct ui_pages *p);                             /* the state behind the page changed */
void ui_pages_battery(struct ui_pages *p, unsigned pct);
void ui_pages_theme(struct ui_pages *p, const struct ui_theme *t, int font_style, int row_size);
/* a popup over the page: Back closes it, every other event goes to the page's event() alone; NULL: closes it */
void ui_pages_popup(struct ui_pages *p, const struct ui_popup *popup);
/* the screen is off (0): nothing is built or drawn until it is on again */
void ui_pages_screen(struct ui_pages *p, int on);

#endif
