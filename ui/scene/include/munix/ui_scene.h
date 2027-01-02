/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The UI scene (specs ui.md § Declarative updates): a screen is rebuilt from the state as a list of nodes (a box, a
 * key, what it draws), compared with the previous list, and only the pixels that differ are painted and sent.
 *
 *   build    ui_scene_begin, then ui_scene_add / ui_scene_text per node in painting order (back to front)
 *   diff     nodes matched by key; a changed node damages its old and new boxes, a text node only the glyphs that
 *            differ (their ink boxes), a node with a diff hook what the hook reports (e.g. the progress bar's few
 *            changed pixels); new and dropped nodes damage their boxes
 *   merge    the damage merged into at most UI_SCENE_RECTS rectangles by a cost model of the board (a fixed cost
 *            per rectangle sent, a cost per pixel, and a penalty for repainting an expensive node such as a cover)
 *   scroll   (optional, ui_scene_scroll) the pixels of an area moved by dy in the canvas, and the previous build's
 *            UI_NODE_MOVES nodes in it with them: a moved node that matches its next one (key, hash, box) is not
 *            repainted; what the move cannot account for (the strip that comes in, other nodes' pixels in the
 *            area) is damage. The whole area is sent.
 *   paint    per rectangle, clipped to it: every node whose box meets it, back to front, minus the parts that a
 *            later opaque node covers (no pixel is painted that a later node paints over: no overdraw)
 *   memo     (optional, ui_scene_memo) a group of nodes that depends only on inputs the builder hashes: when the
 *            previous build had the same group with the same hash, its nodes are copied and the builder skips
 *            them (React's memo; UI backlog C-4). The text fitting and measuring is the build's main cost.
 *
 * The rectangles are left in s->rect for the display (disp_touch_rect / APP_GFX_FLUSH). Fixed memory: two node
 * lists and two argument arenas (the previous and the next), no heap. A node's hash covers its argument bytes,
 * so arguments hold values and inline strings, never pointers into per-build memory. Generic (D-028), MIT (D-034).
 */
#ifndef MUNIX_UI_SCENE_H
#define MUNIX_UI_SCENE_H

#include <stddef.h>
#include <stdint.h>
#include "munix/ui.h"

#if !defined(MUNIX_APP)
#include "munix/ui_theme_gen.h"                  /* the product's own sizes (its manifest's [ui] scene) */
#endif
/* The scene's size: the nodes of one screen and the bytes for their arguments and texts, twice each. An app (MUNIX_APP)
   is built apart from the product it runs on, so the product's [ui] scene has no effect on it: it has these, or what
   its own build defines; with a header munix/ui_few_nodes.h of its own (empty) it has 26 nodes. The app's are smaller,
   3.3 KB for 5.0, because its memory is the arena's: the player's fullest screens
   take 21 nodes. One that needs more is drawn whole. */
#if !defined(UI_SCENE_NODES) && defined(MUNIX_APP) && defined(__has_include)
#if __has_include("munix/ui_few_nodes.h")
#define UI_SCENE_NODES 26
#endif
#endif
#ifndef UI_SCENE_NODES
#if defined(MUNIX_APP)
#define UI_SCENE_NODES 32
#else
#define UI_SCENE_NODES 48
#endif
#endif
#ifndef UI_SCENE_ARENA
#if defined(MUNIX_APP)
#define UI_SCENE_ARENA 1024
#else
#define UI_SCENE_ARENA 1536
#endif
#endif
#define UI_SCENE_RECTS 4
#define UI_SCENE_DAMAGE 32

#define UI_NODE_OPAQUE    1u    /* paints every pixel of its box: nodes under it need no repaint there */
#define UI_NODE_EXPENSIVE 2u    /* costly to repaint (a cover's decode): damage is not merged across it */
#define UI_NODE_MOVES     4u    /* draws the same pixels wherever it is moved vertically (a list row): its arguments
                                   start with a 4-byte position word that the hash leaves out, and so does its y; a
                                   ui_scene_scroll moves it with the pixels instead of repainting it (UI backlog C-1) */
#define UI_NODE_ON_BG     8u    /* (with UI_NODE_OPAQUE) its background is what the nodes under it paint there: in a
                                   paint pass they are painted under it and it skips that fill (u->under is 1 while
                                   it paints). One background fill under a list instead of one per row: on a
                                   column-ordered frame buffer a row's band is a run per column. Still opaque for the
                                   diff and the scroll */
#define UI_NODE_OVER      0x10u /* drawn over the screen as it is (an overlay): when it appears, nothing under it is
                                   repainted, only it and the nodes after it in its box; when it goes, its box is
                                   damaged as any node's. For a node whose pixels are its own wherever it paints */
#define UI_NODE_KEPT      0x40u /* (the scene's own: copied by a memo, its hash already made) */
#define UI_NODE_TEXT      0x80u /* (the scene's own: a ui_scene_text node) */

struct ui_node;
typedef void (*ui_paint_fn)(struct ui *u, const void *arg);
/* old and new arguments of the same node (same key and paint): the changed boxes into out (at most 2), their
   count, or -1 for "both whole boxes" */
typedef int (*ui_diff_fn)(struct ui *u, const void *old_arg, const void *new_arg, struct ui_box out[2]);

struct ui_sbox { int16_t x0, y0, x1, y1; };     /* a node's box, inclusive: 8 bytes instead of 16 (UI backlog C-5) */
struct ui_node {                                 /* 20 bytes on the M3 (36 before UI backlog C-5) */
    struct ui_sbox box;
    uint32_t hash;
    uint16_t key, arg, argn;    /* arg: offset of its arguments in the arena, argn: their size */
    uint8_t flags;              /* UI_NODE_*; UI_NODE_TEXT: a ui_scene_text node (glyph-exact diff) */
    uint8_t kind;               /* its paint and diff functions: ui_scene.kinds[kind] */
};
#ifndef UI_SCENE_KINDS
#define UI_SCENE_KINDS 24       /* distinct (paint, diff) pairs a scene meets (the AP30 player has 16) */
#endif
struct ui_scene_kind { ui_paint_fn paint; ui_diff_fn diff; };

#ifndef UI_SCENE_MEMOS
#define UI_SCENE_MEMOS 4
#endif
struct ui_scene_memo { uint32_t h; uint16_t key; uint8_t first, n; };   /* a memo group: its nodes [first, first+n) */

struct ui_scene_list {
    struct ui_node node[UI_SCENE_NODES];
    uint8_t arena[UI_SCENE_ARENA] __attribute__((aligned(8)));
    int n, used;
    uint32_t epoch;
    struct ui_scene_memo memo[UI_SCENE_MEMOS];
    uint8_t nmemo, whole;                        /* whole: built without overflow (its groups can be copied) */
};

/* the board's cost of sending a rectangle (ns): fixed + per pixel; and of repainting an expensive node */
struct ui_scene_cost { uint32_t rect_ns, px_ns, expensive_ns; };

struct ui_scene {
    struct ui_scene_list l[2];
    struct ui_scene_kind kinds[UI_SCENE_KINDS];  /* kept across frames: a node's kind index stays its own */
    unsigned nkinds;
    int cur, have_prev, overflow, full;
    struct ui_scene_cost cost;
    struct ui_box dmg[UI_SCENE_DAMAGE];
    int ndmg;
    struct ui_box rect[UI_SCENE_RECTS];
    int nrect;
    struct ui_box scroll_area;                   /* this build's ui_scene_scroll (scroll_dy 0: none) */
    int scroll_dy;
    int memo_open;                               /* the group being built: its index + 1, 0 = none */
    /* the last commit, for reports */
    uint32_t st_nodes, st_changed, st_painted, st_px;
    uint32_t st_kept;                            /* this build's nodes copied by a memo */
};

/* the AP30 panel's figures (ap30emu, T21: ~125 us per rectangle sent (window, mode change, drain), ~66 ns per pixel;
   a cover ~55 ms) */
#define UI_SCENE_COST_AP30 { 125000u, 66u, 55000000u }

void ui_scene_init(struct ui_scene *s, const struct ui_scene_cost *cost);
/* a new build; epoch: everything the whole look depends on (theme, font, density, screen): a new epoch repaints all */
void ui_scene_begin(struct ui_scene *s, uint32_t epoch);
/* a node: argsize bytes of arguments (zeroed; fill them in), then nstr strings stored after them. Returns the
   argument memory, or NULL when the lists are full (the commit then repaints everything). */
void *ui_scene_add(struct ui_scene *s, uint16_t key, struct ui_box box, unsigned flags, ui_paint_fn paint,
                   ui_diff_fn diff, size_t argsize, const char *const *strs, int nstr);
/* string k of a node's arguments (argsize as given to ui_scene_add) */
const char *ui_scene_str(const void *arg, size_t argsize, int k);
/* a text node: s drawn with ui_text_bg at (x, y) (top of its line); its box is the ink of its glyphs */
void ui_scene_text(struct ui_scene *s, uint16_t key, int x, int y, const char *str, const struct ui_font *f,
                   uint16_t col, uint16_t bg);
/* during a build: the pixels of area (in the canvas) move by dy rows at the commit, with the previous build's
   UI_NODE_MOVES nodes inside it; |dy| must be less than the area's height. Ignored when the commit repaints all. */
void ui_scene_scroll(struct ui_scene *s, struct ui_box area, int dy);
/* the previous build's box of key (same epoch as this build): 1 and *out, else 0. For a builder to find how far
   its rows moved. */
int ui_scene_prev_box(const struct ui_scene *s, uint16_t key, struct ui_box *out);
/* during a build: a group of nodes that depends only on what the builder hashed into h (besides the epoch). 1: the
   previous build's group key had the same h, its nodes were copied: skip building them. 0: build them, then
   ui_scene_memo_end. Groups do not nest (an inner one is built as plain nodes); a group's nodes are contiguous. */
int ui_scene_memo(struct ui_scene *s, uint16_t key, uint32_t h);
void ui_scene_memo_end(struct ui_scene *s);
/* FNV-1a steps for a memo's hash: a word, a string (its end too; NULL apart from "") */
__attribute__((always_inline)) static inline uint32_t ui_hash_u32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
uint32_t ui_hash_str(uint32_t h, const char *str);
#define UI_HASH_INIT 2166136261u
/* diff, merge, paint; returns the rectangles to send (s->rect[0..nrect-1]: the painted ones, and a scrolled area) */
int ui_scene_commit(struct ui_scene *s, struct ui *u);

#endif
