/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The player's search finds kanji by their readings (munix/kanjiread.h). Code, table and marks lie in the player's work memory
   while a request runs; whoever needs that memory gets it, and the search goes on without the readings. */
#include "munix/hooks.h"
#include "munix/kanjiread.h"
#include "munix/library_task.h"
#include "munix/piece.h"
#include "ap30_player.h"
#include "ap30_workram.h"

enum { OPEN, TEXT, HAS, ENTRIES };
struct work {
    struct ls_more more;
    const struct res_store *s;
    uint32_t table;                              /* its first sector in the image */
    struct kanjiread r;
    uint32_t code[] __attribute__((aligned(8)));
};
_Static_assert(sizeof(struct work) + 1536u <= AP30_WORKRAM_BYTES, "the code has room behind its data");

static struct { uint32_t left; volatile uint8_t stop; } K;       /* left: the turn in which everything would still be ready, or 0 */

static int sector(void *ctx, uint32_t n, void *dst)
{
    const struct work *w = ctx;
    return w->s->read(w->s->ctx, w->table + n, 1, dst);
}
static int ready(struct work *w)
{
    struct res_blob b;
    w->s = ap30_slot();
    if (!w->s || res_find(w->s, "kanji.mkrd", &b, w->r.c)) return 0;
    w->table = b.lba;
    const struct piece *p = piece_load(w->s, "kanjiread", w->code, AP30_WORKRAM_BYTES - sizeof *w, ENTRIES);
    if (!p) return 0;
    w->more.text = PIECE_FN(p, TEXT, int (*)(void *, const struct ls_text *));
    w->more.has = PIECE_FN(p, HAS, int (*)(void *, const char *));
    w->more.ctx = &w->r;
    w->r.read = sector;
    w->r.ctx = w;
    w->r.stop = &K.stop;
    w->r.next = ls_char;
    return !PIECE_FN(p, OPEN, int (*)(struct kanjiread *))(&w->r);
}
static int rows(struct lib_reader *q, struct lib_search *s, struct lib_row *r, uint32_t *n)
{
    struct lend *l = ap30_workram();
    struct work *w = lend_take(l, &K.stop);
    const struct ls_more *more = 0;
    if (w) {
        if (l->turns == K.left || ready(w)) more = &w->more;
        K.left = more ? l->turns + 1u : 0;
    }
    int e = ls_rows_by(q, s, r, n, more);
    if (w) lend_back(l);
    return e;
}
static void start(void) { ap30_library()->app.q.search = rows; }
SVC_PART(search_kanji, PART_LATE, start);        /* (by name: after "library" and "search", whose function it replaces) */
