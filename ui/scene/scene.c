/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* The UI scene: build, diff, merge, paint. See munix/ui_scene.h. */
#include <stddef.h>
#include <stdint.h>
#include "munix/ui_scene.h"

static uint8_t sink[256] __attribute__((aligned(8)));   /* a full list's nodes write here (and are dropped) */

void ui_scene_init(struct ui_scene *s, const struct ui_scene_cost *cost)
{
    uint8_t *p = (uint8_t *)s;
    for (size_t i = 0; i < sizeof *s; i++) p[i] = 0;
    s->cost = *cost;
}

void ui_scene_begin(struct ui_scene *s, uint32_t epoch)
{
    s->scroll_dy = 0;
    struct ui_scene_list *l = &s->l[s->cur];
    l->n = l->used = 0;
    l->epoch = epoch;
    l->nmemo = 0;
    s->memo_open = 0;
    s->st_kept = 0;
}

uint32_t ui_hash_str(uint32_t h, const char *str)
{
    if (!str) return ui_hash_u32(h, 0x100u);     /* (no byte is 0x100) */
    for (; *str; str++) h = ui_hash_u32(h, (uint8_t)*str);
    return ui_hash_u32(h, 0u);
}

int ui_scene_memo(struct ui_scene *s, uint16_t key, uint32_t h)
{
    struct ui_scene_list *l = &s->l[s->cur];
    const struct ui_scene_list *pv = &s->l[!s->cur];
    if (s->memo_open || l->nmemo >= UI_SCENE_MEMOS || s->overflow) return 0;   /* plain nodes */
    struct ui_scene_memo *m = &l->memo[l->nmemo++];
    *m = (struct ui_scene_memo){ h, key, (uint8_t)l->n, 0 };
    if (s->have_prev && pv->whole && pv->epoch == l->epoch)
        for (unsigned i = 0; i < pv->nmemo; i++) {
            const struct ui_scene_memo *q = &pv->memo[i];
            if (q->key != key || q->h != h) continue;
            if (!q->n) return 1;
            const struct ui_node *src = &pv->node[q->first];
            int al = (int)_Alignof(void *);
            int at = (l->used + al - 1) & ~(al - 1);
            int lo = src[0].arg, hi = src[q->n - 1].arg + src[q->n - 1].argn;   /* the group's arguments, in order */
            if (l->n + q->n > UI_SCENE_NODES || at + (hi - lo) > UI_SCENE_ARENA) { s->overflow = 1; return 1; }
            const uint32_t *from = (const uint32_t *)(const void *)(pv->arena + lo);   /* argn: whole words */
            uint32_t *to = (uint32_t *)(void *)(l->arena + at);
            for (int k = 0; k < (hi - lo) / 4; k++) to[k] = from[k];
            for (int k = 0; k < q->n; k++) {
                struct ui_node *n = &l->node[l->n++];
                *n = src[k];
                n->arg = (uint16_t)(n->arg - lo + at);   /* (lo and at both aligned: so is every argument) */
                n->flags |= UI_NODE_KEPT;
            }
            l->used = at + (hi - lo);
            m->n = q->n;
            s->st_kept += q->n;
            return 1;
        }
    s->memo_open = (int)l->nmemo;
    return 0;
}

void ui_scene_memo_end(struct ui_scene *s)
{
    if (!s->memo_open) return;
    struct ui_scene_list *l = &s->l[s->cur];
    struct ui_scene_memo *m = &l->memo[s->memo_open - 1];
    m->n = (uint8_t)(l->n - m->first);
    s->memo_open = 0;
}

static unsigned slen(const char *p) { unsigned n = 0; while (p[n]) n++; return n; }

static struct ui_box nb(const struct ui_node *n) { return (struct ui_box){ n->box.x0, n->box.y0, n->box.x1, n->box.y1 }; }

void *ui_scene_add(struct ui_scene *s, uint16_t key, struct ui_box box, unsigned flags, ui_paint_fn paint,
                   ui_diff_fn diff, size_t argsize, const char *const *strs, int nstr)
{
    struct ui_scene_list *l = &s->l[s->cur];
    int al = (int)_Alignof(void *);              /* arguments hold pointers: 4 on the Cortex-M3 */
    int at = (l->used + al - 1) & ~(al - 1);
    size_t words = (argsize + 3u) / 4u;          /* zeroed by words: the padding is hashed too */
    if (l->n >= UI_SCENE_NODES || (size_t)at + words * 4u > UI_SCENE_ARENA || argsize > sizeof sink - 8u) {
        s->overflow = 1;
        for (size_t i = 0; i < argsize; i++) sink[i] = 0;
        return sink;
    }
    uint32_t *w = (uint32_t *)(void *)(l->arena + at);
    for (size_t i = 0; i < words; i++) w[i] = 0;
    uint8_t *a = l->arena + at;
    size_t o = argsize, lim = UI_SCENE_ARENA - (size_t)at;
    for (int k = 0; k < nstr; k++) {             /* the strings after the arguments, copied and measured at once */
        const char *q = strs[k] ? strs[k] : "";
        do {
            if (o >= lim) {
                s->overflow = 1;
                for (size_t i = 0; i < argsize; i++) sink[i] = 0;
                return sink;
            }
            a[o++] = (uint8_t)*q;
        } while (*q++);
    }
    while (o & 3u) a[o++] = 0;                   /* to a word for the hash */
    unsigned kd = 0;
    while (kd < s->nkinds && (s->kinds[kd].paint != paint || s->kinds[kd].diff != diff)) kd++;
    if (kd == s->nkinds) {
        if (kd == UI_SCENE_KINDS) {              /* more kinds than the table holds: draw everything this frame */
            s->overflow = 1;
            for (size_t i = 0; i < argsize; i++) sink[i] = 0;
            return sink;
        }
        s->kinds[s->nkinds++] = (struct ui_scene_kind){ paint, diff };
    }
    struct ui_node *n = &l->node[l->n++];
    *n = (struct ui_node){ { (int16_t)box.x0, (int16_t)box.y0, (int16_t)box.x1, (int16_t)box.y1 }, 0, key,
                           (uint16_t)at, (uint16_t)o, (uint8_t)(flags & ~(UI_NODE_TEXT | UI_NODE_KEPT)), (uint8_t)kd };
    l->used = at + (int)o;
    return a;
}

const char *ui_scene_str(const void *arg, size_t argsize, int k)
{
    const char *p = (const char *)arg + argsize;
    while (k-- > 0) p += slen(p) + 1u;
    return p;
}

/* ---- text nodes ---- */
struct txt { const struct ui_font *f; uint16_t col, bg; int16_t x, y; };

static void paint_text(struct ui *u, const void *arg)
{
    const struct txt *t = arg;
    ui_text_bg(u->c, t->x, t->y, ui_scene_str(arg, sizeof *t, 0), t->f, t->col, t->bg);
}

static void grow(struct ui_box *b, int x0, int y0, int x1, int y1)
{
    if (x0 < b->x0) b->x0 = x0;
    if (y0 < b->y0) b->y0 = y0;
    if (x1 > b->x1) b->x1 = x1;
    if (y1 > b->y1) b->y1 = y1;
}

#define NONE ((struct ui_box){ 1, 1, 0, 0 })     /* empty: x1 < x0 */

/* the ink of a character's glyph g at pen (the replacement box's outline for one without a glyph); its advance */
static int glyph_ink(const struct ui_font *f, struct ui_gl g, int pen, int y, struct ui_box *b)
{
    int x0, y0, x1, y1;
    if (!g.g) {
        struct ui_box r = ui_gl_box(f, pen, y + f->ascent);
        x0 = r.x0; y0 = r.y0; x1 = r.x1; y1 = r.y1;
    } else {
        if (!g.g->w) return g.g->adv;
        x0 = pen + g.g->dx; y0 = y + f->ascent - g.g->top; x1 = x0 + g.g->w - 1; y1 = y0 + g.g->h - 1;
    }
    if (b->x1 < b->x0) *b = (struct ui_box){ x0, y0, x1, y1 };
    else grow(b, x0, y0, x1, y1);
    return ui_gl_adv(f, g);
}

void ui_scene_text(struct ui_scene *s, uint16_t key, int x, int y, const char *str, const struct ui_font *f,
                   uint16_t col, uint16_t bg)
{
    struct ui_box b = NONE;
    const char *p = str;
    uint32_t cp;
    int pen = x;
    ui_text_prefetch(f, str);
    while (ui_next_cp(&p, &cp))
        pen += glyph_ink(f, ui_glyph_lookup(f, cp), pen, y, &b);
    struct txt *t = ui_scene_add(s, key, b, 0, paint_text, 0, sizeof(struct txt), &str, 1);
    if ((void *)t != (void *)sink)
        s->l[s->cur].node[s->l[s->cur].n - 1].flags |= UI_NODE_TEXT;
    t->f = f;
    t->col = col;
    t->bg = bg;
    t->x = (int16_t)x;
    t->y = (int16_t)y;
}

#define TXT_MAX 64
/* the ink of the glyphs that differ between two texts on the same line: those not at the same place in the common
   start or the common end */
static int text_diff(const struct txt *a, const struct txt *b, struct ui_box out[2])
{
    if (a->f != b->f || a->col != b->col || a->bg != b->bg || a->y != b->y)
        return -1;
    uint32_t ga[TXT_MAX], gb[TXT_MAX];           /* code points (a fallback glyph is the same for the same one) */
    int16_t xa[TXT_MAX], xb[TXT_MAX];
    int na = 0, nb = 0;
    uint32_t cp;
    const char *p = ui_scene_str(a, sizeof *a, 0);
    for (int pen = a->x; ui_next_cp(&p, &cp); pen += ui_gl_adv(a->f, ui_glyph_lookup(a->f, cp))) {
        if (na == TXT_MAX) return -1;
        ga[na] = cp; xa[na++] = (int16_t)pen;
    }
    p = ui_scene_str(b, sizeof *b, 0);
    for (int pen = b->x; ui_next_cp(&p, &cp); pen += ui_gl_adv(b->f, ui_glyph_lookup(b->f, cp))) {
        if (nb == TXT_MAX) return -1;
        gb[nb] = cp; xb[nb++] = (int16_t)pen;
    }
    int k = 0;
    while (k < na && k < nb && ga[k] == gb[k] && xa[k] == xb[k]) k++;
    int ia = na - 1, ib = nb - 1;
    while (ia >= k && ib >= k && ga[ia] == gb[ib] && xa[ia] == xb[ib]) { ia--; ib--; }
    struct ui_box d = NONE;
    for (int i = k; i <= ia; i++) (void)glyph_ink(a->f, ui_glyph_lookup(a->f, ga[i]), xa[i], a->y, &d);
    for (int i = k; i <= ib; i++) (void)glyph_ink(b->f, ui_glyph_lookup(b->f, gb[i]), xb[i], b->y, &d);
    if (d.x1 < d.x0) return 0;
    out[0] = d;
    return 1;
}

/* ---- damage ---- */
static int empty(const struct ui_box *b) { return b->x1 < b->x0 || b->y1 < b->y0; }
static int meets(const struct ui_box *a, const struct ui_box *b)
{
    return a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1;
}
static int meets2(const struct ui_sbox *a, const struct ui_box *b)
{
    return a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1;
}
static int holds(const struct ui_box *a, const struct ui_box *b)   /* a contains b */
{
    return a->x0 <= b->x0 && a->y0 <= b->y0 && a->x1 >= b->x1 && a->y1 >= b->y1;
}
static struct ui_box join(struct ui_box a, const struct ui_box *b) { grow(&a, b->x0, b->y0, b->x1, b->y1); return a; }
static uint32_t area(const struct ui_box *b) { return (uint32_t)(b->x1 - b->x0 + 1) * (uint32_t)(b->y1 - b->y0 + 1); }

static void damage(struct ui_scene *s, struct ui *u, struct ui_box b)
{
    struct ui_canvas *c = u->c;
    if (b.x0 < 0) b.x0 = 0;
    if (b.y0 < 0) b.y0 = 0;
    if (b.x1 > c->w - 1) b.x1 = c->w - 1;
    if (b.y1 > c->h - 1) b.y1 = c->h - 1;
    if (empty(&b)) return;
    for (int i = 0; i < s->ndmg; i++) {
        if (holds(&s->dmg[i], &b)) return;
        if (holds(&b, &s->dmg[i])) { s->dmg[i] = b; return; }
    }
    if (s->ndmg == UI_SCENE_DAMAGE) { s->full = 1; return; }
    s->dmg[s->ndmg++] = b;
}

static uint64_t cost(const struct ui_scene *s, const struct ui_scene_list *l, const struct ui_box *b)
{
    uint64_t c = s->cost.rect_ns + (uint64_t)s->cost.px_ns * area(b);
    for (int i = 0; i < l->n; i++)
        if ((l->node[i].flags & UI_NODE_EXPENSIVE) && meets2(&l->node[i].box, b))
            c += s->cost.expensive_ns;
    return c;
}

/* pairs merged while that is cheaper (or overlapping), and until at most UI_SCENE_RECTS remain */
static void merge(struct ui_scene *s, const struct ui_scene_list *l)
{
    if (s->ndmg > 12) {                          /* many small changes: one box (the search would cost more) */
        struct ui_box b = s->dmg[0];
        for (int i = 1; i < s->ndmg; i++) b = join(b, &s->dmg[i]);
        s->dmg[0] = b;
        s->ndmg = 1;
    }
    uint64_t c[UI_SCENE_DAMAGE];
    for (int i = 0; i < s->ndmg; i++) c[i] = cost(s, l, &s->dmg[i]);
    while (s->ndmg > 1) {
        int bi = -1, bj = -1;
        int64_t best = 0;
        struct ui_box bu = { 0, 0, 0, 0 };
        for (int i = 0; i < s->ndmg; i++)
            for (int j = i + 1; j < s->ndmg; j++) {
                struct ui_box un = join(s->dmg[i], &s->dmg[j]);
                int64_t d = (int64_t)cost(s, l, &un) - (int64_t)(c[i] + c[j]);
                if (meets(&s->dmg[i], &s->dmg[j])) d = INT64_MIN / 2;   /* never paint or send a pixel twice */
                if (bi < 0 || d < best) { best = d; bi = i; bj = j; bu = un; }
            }
        if (best >= 0 && s->ndmg <= UI_SCENE_RECTS) break;
        s->dmg[bi] = bu;
        c[bi] = cost(s, l, &bu);
        s->dmg[bj] = s->dmg[--s->ndmg];
        c[bj] = c[s->ndmg];
    }
}

static uint32_t node_hash(const struct ui_scene_list *l, const struct ui_node *n)
{
    uint32_t h = 2166136261u;
    const uint32_t *a = (const uint32_t *)(const void *)(l->arena + n->arg);   /* argn is a multiple of 4 */
    unsigned mv = (n->flags & UI_NODE_MOVES) != 0;   /* a moving node: not its position word, not its y */
    for (unsigned i = mv; i < n->argn / 4u; i++) h = (h ^ a[i]) * 16777619u;
    if (mv) {
        h = (h ^ (uint32_t)(uint16_t)n->box.x0) * 16777619u;
        h = (h ^ (uint32_t)((uint16_t)n->box.x1 | (uint32_t)(uint16_t)(n->box.y1 - n->box.y0) << 16)) * 16777619u;
    } else {
        h = (h ^ ((uint32_t)n->box.x0 | (uint32_t)n->box.y0 << 16)) * 16777619u;
        h = (h ^ ((uint32_t)n->box.x1 | (uint32_t)n->box.y1 << 16)) * 16777619u;
    }
    return h ^ ((uint32_t)n->kind * 0x9E3779B1u);
}

/* the parts of node i inside rectangle r that no later opaque node covers (painter's order: those pixels would be
   painted over), as at most VIS_MAX boxes; past that the node is painted whole (correct, only slower) */
#define VIS_MAX 8
#define OVER_MAX 2                               /* new UI_NODE_OVER nodes in one commit (more: damaged) */
static int visible(const struct ui_scene_list *l, int i, const struct ui_box *r, const uint8_t *opq, int nopq,
                   struct ui_box out[VIS_MAX])
{
    struct ui_box b = nb(&l->node[i]);
    if (b.x0 < r->x0) b.x0 = r->x0;
    if (b.y0 < r->y0) b.y0 = r->y0;
    if (b.x1 > r->x1) b.x1 = r->x1;
    if (b.y1 > r->y1) b.y1 = r->y1;
    out[0] = b;
    int n = 1;
    for (int k = 0; k < nopq && n; k++) {
        if (opq[k] <= i) continue;
        const struct ui_box ob = nb(&l->node[opq[k]]), *o = &ob;
        struct ui_box next[VIS_MAX];
        int m = 0, full = 0;
        for (int p = 0; p < n && !full; p++) {
            struct ui_box q = out[p];
            if (!meets(&q, o)) {
                if (m == VIS_MAX) { full = 1; break; }
                next[m++] = q;
                continue;
            }
            /* q minus o: the bands above and below o, then the parts left and right of it */
            struct ui_box cut[4];
            int nc = 0;
            if (q.y0 < o->y0) cut[nc++] = (struct ui_box){ q.x0, q.y0, q.x1, o->y0 - 1 };
            if (q.y1 > o->y1) cut[nc++] = (struct ui_box){ q.x0, o->y1 + 1, q.x1, q.y1 };
            int my0 = q.y0 > o->y0 ? q.y0 : o->y0, my1 = q.y1 < o->y1 ? q.y1 : o->y1;
            if (q.x0 < o->x0) cut[nc++] = (struct ui_box){ q.x0, my0, o->x0 - 1, my1 };
            if (q.x1 > o->x1) cut[nc++] = (struct ui_box){ o->x1 + 1, my0, q.x1, my1 };
            if (m + nc > VIS_MAX) { full = 1; break; }
            for (int c = 0; c < nc; c++) next[m++] = cut[c];
        }
        if (full) { out[0] = b; return 1; }
        for (int p = 0; p < m; p++) out[p] = next[p];
        n = m;
    }
    return n;
}

void ui_scene_scroll(struct ui_scene *s, struct ui_box area, int dy)
{
    if (dy == 0 || empty(&area) || (dy < 0 ? -dy : dy) > area.y1 - area.y0) return;
    s->scroll_area = area;
    s->scroll_dy = dy;
}

int ui_scene_prev_box(const struct ui_scene *s, uint16_t key, struct ui_box *out)
{
    const struct ui_scene_list *pv = &s->l[!s->cur], *nx = &s->l[s->cur];
    if (!s->have_prev || s->overflow || pv->epoch != nx->epoch) return 0;
    for (int i = 0; i < pv->n; i++)
        if (pv->node[i].key == key) { *out = nb(&pv->node[i]); return 1; }
    return 0;
}

/* the canvas pixels of a move dy rows (a: clipped to the canvas): per column when columns are contiguous (the
   AP30 frame buffer), per row when rows are, else per pixel; in the order that never reads a moved pixel */
static void move_pixels(struct ui_canvas *c, const struct ui_box *a, int dy)
{
    int h = a->y1 - a->y0 + 1 - (dy < 0 ? -dy : dy), d0 = dy < 0 ? a->y0 : a->y0 + dy, s0 = d0 - dy;
    if (c->ystep == 1 || c->ystep == -1) {
        for (int x = a->x0; x <= a->x1; x++) {
            uint16_t *col = c->origin + x * c->xstep;
            if (c->ystep == 1) __builtin_memmove(col + d0, col + s0, (size_t)h * 2u);
            else __builtin_memmove(col - (d0 + h - 1), col - (s0 + h - 1), (size_t)h * 2u);
        }
    } else {
        for (int k = 0; k < h; k++) {
            int y = dy < 0 ? d0 + k : d0 + h - 1 - k;
            uint16_t *dst = c->origin + y * c->ystep + a->x0 * c->xstep, *src = dst - dy * c->ystep;
            if (c->xstep == 1) { __builtin_memcpy(dst, src, (size_t)(a->x1 - a->x0 + 1) * 2u); continue; }
            for (int x = 0; x <= a->x1 - a->x0; x++) dst[x * c->xstep] = src[x * c->xstep];
        }
    }
}

static struct ui_box cut_to(struct ui_box b, const struct ui_box *r)
{
    if (b.x0 < r->x0) b.x0 = r->x0;
    if (b.y0 < r->y0) b.y0 = r->y0;
    if (b.x1 > r->x1) b.x1 = r->x1;
    if (b.y1 > r->y1) b.y1 = r->y1;
    return b;
}

/* the move: pixels, the previous nodes, and the damage it leaves (the previous list's boxes change in place) */
static void scroll(struct ui_scene *s, struct ui *u, struct ui_scene_list *pv, uint8_t stale[UI_SCENE_NODES])
{
    struct ui_canvas *c = u->c;
    struct ui_box a = s->scroll_area, scr = { 0, 0, c->w - 1, c->h - 1 };
    int dy = s->scroll_dy;
    a = cut_to(a, &scr);
    if (empty(&a) || (dy < 0 ? -dy : dy) > a.y1 - a.y0) { s->scroll_dy = 0; return; }
    s->scroll_area = a;
    /* other nodes' pixels in the area moved too: their visible parts there, where they were and where they went */
    uint8_t opq[UI_SCENE_NODES];
    int nopq = 0;
    for (int i = 0; i < pv->n; i++)
        if (pv->node[i].flags & UI_NODE_OPAQUE) opq[nopq++] = (uint8_t)i;
    for (int i = 0; i < pv->n; i++) {
        const struct ui_node *n = &pv->node[i];
        if (!meets2(&n->box, &a)) continue;
        struct ui_box nbx = nb(n);
        if ((n->flags & UI_NODE_MOVES) && holds(&a, &nbx)) continue;
        struct ui_box piece[VIS_MAX];
        int np = visible(pv, i, &a, opq, nopq, piece);
        for (int k = 0; k < np; k++) {
            damage(s, u, piece[k]);
            struct ui_box m = { piece[k].x0, piece[k].y0 + dy, piece[k].x1, piece[k].y1 + dy };
            damage(s, u, cut_to(m, &a));
        }
    }
    /* the strip the move leaves behind */
    damage(s, u, dy < 0 ? (struct ui_box){ a.x0, a.y1 + dy + 1, a.x1, a.y1 } : (struct ui_box){ a.x0, a.y0, a.x1, a.y0 + dy - 1 });
    move_pixels(c, &a, dy);
    /* the moving nodes inside the area go with their pixels; one that leaves the area is stale (never matched) */
    for (int i = 0; i < pv->n; i++) {
        struct ui_node *n = &pv->node[i];
        struct ui_box nbx = nb(n);
        if (!(n->flags & UI_NODE_MOVES) || !holds(&a, &nbx)) {
            if ((n->flags & UI_NODE_MOVES) && meets2(&n->box, &a)) stale[i] = 1;
            continue;
        }
        n->box.y0 = (int16_t)(n->box.y0 + dy);
        n->box.y1 = (int16_t)(n->box.y1 + dy);
        nbx = nb(n);
        if (!holds(&a, &nbx)) stale[i] = 1;
    }
}

#define MAP 128u
static int find(const uint8_t map[MAP], const struct ui_scene_list *l, uint16_t key)
{
    for (unsigned k = (key * 2654435761u) >> 25, i = 0; i < MAP; i++, k = (k + 1u) & (MAP - 1u)) {
        if (!map[k]) return -1;
        if (l->node[map[k] - 1].key == key) return map[k] - 1;
    }
    return -1;
}

int ui_scene_commit(struct ui_scene *s, struct ui *u)
{
    struct ui_scene_list *nx = &s->l[s->cur], *pv = &s->l[!s->cur];
    struct ui_canvas *c = u->c;
    ui_scene_memo_end(s);                        /* (a group left open ends here) */
    for (int i = 0; i < nx->n; i++)
        if (!(nx->node[i].flags & UI_NODE_KEPT)) nx->node[i].hash = node_hash(nx, &nx->node[i]);
    s->ndmg = 0;
    s->st_changed = 0;
    s->full = !s->have_prev || s->overflow || pv->epoch != nx->epoch;
    if (s->full) s->scroll_dy = 0;
    uint8_t over[OVER_MAX];
    int nover = 0;
    if (!s->full) {
        uint8_t map[MAP] = { 0 }, seen[UI_SCENE_NODES] = { 0 }, stale[UI_SCENE_NODES] = { 0 };
        if (s->scroll_dy) scroll(s, u, pv, stale);
        for (int i = 0; i < pv->n; i++) {
            if (stale[i]) continue;              /* (damaged below as unseen) */
            unsigned k = (pv->node[i].key * 2654435761u) >> 25;
            while (map[k]) k = (k + 1u) & (MAP - 1u);
            map[k] = (uint8_t)(i + 1);
        }
        for (int i = 0; i < nx->n && !s->full; i++) {
            const struct ui_node *n = &nx->node[i];
            int j = find(map, pv, n->key);
            if (j < 0) {
                if ((n->flags & UI_NODE_OVER) && nover < OVER_MAX) over[nover++] = (uint8_t)i;   /* (painted last) */
                else damage(s, u, nb(n));
                s->st_changed++;
                continue;
            }
            seen[j] = 1;
            const struct ui_node *p = &pv->node[j];
            if (p->hash == n->hash && p->box.x0 == n->box.x0 && p->box.y0 == n->box.y0 && p->box.x1 == n->box.x1 &&
                p->box.y1 == n->box.y1)
                continue;
            s->st_changed++;
            struct ui_box out[2];
            int k = -1;
            if ((n->flags & UI_NODE_TEXT) && (p->flags & UI_NODE_TEXT))
                k = text_diff((const void *)(pv->arena + p->arg), (const void *)(nx->arena + n->arg), out);
            else if (n->kind == p->kind && s->kinds[n->kind].diff)
                k = s->kinds[n->kind].diff(u, pv->arena + p->arg, nx->arena + n->arg, out);
            if (k < 0) { damage(s, u, nb(p)); damage(s, u, nb(n)); }
            for (int m = 0; m < k; m++) damage(s, u, out[m]);
        }
        for (int j = 0; j < pv->n && !s->full; j++)
            if (!seen[j]) {                      /* a node moved out of the scrolled area: only its part inside
                                                    (outside it, no pixel moved) */
                damage(s, u, stale[j] ? cut_to(nb(&pv->node[j]), &s->scroll_area) : nb(&pv->node[j]));
                s->st_changed++;
            }
    }
    if (s->full) {
        s->dmg[0] = (struct ui_box){ 0, 0, c->w - 1, c->h - 1 };
        s->ndmg = 1;
    } else if (s->scroll_dy) {
        /* the scrolled area is sent whole: inside it, joining boxes saves nothing and paints more. Only the
           damage outside it is merged (by the sending cost); the boxes inside are painted as they are. */
        struct ui_box in[UI_SCENE_DAMAGE];
        int nin = 0, nout = 0;
        for (int i = 0; i < s->ndmg; i++) {
            if (holds(&s->scroll_area, &s->dmg[i])) in[nin++] = s->dmg[i];
            else s->dmg[nout++] = s->dmg[i];
        }
        s->ndmg = nout;
        merge(s, nx);
        for (int i = 0; i < nin; i++) s->dmg[s->ndmg++] = in[i];
    } else {
        merge(s, nx);
    }
    s->nrect = s->ndmg;
    s->st_nodes = (uint32_t)nx->n;
    s->st_painted = s->st_px = 0;
    int cx0 = c->cx0, cy0 = c->cy0, cx1 = c->cx1, cy1 = c->cy1;
    uint8_t opq[UI_SCENE_NODES];
    int nopq = 0;
    for (int i = 0; i < nx->n; i++)              /* (a node on the background does not hide what is under it) */
        if ((nx->node[i].flags & (UI_NODE_OPAQUE | UI_NODE_ON_BG)) == UI_NODE_OPAQUE) opq[nopq++] = (uint8_t)i;
    for (int r = 0; r < s->nrect; r++) {
        struct ui_box b = s->dmg[r];
        if (r < UI_SCENE_RECTS) s->rect[r] = b;
        if (!s->scroll_dy) s->st_px += area(&b);
        if (b.x0 < cx0) b.x0 = cx0;
        if (b.y0 < cy0) b.y0 = cy0;
        if (b.x1 > cx1) b.x1 = cx1;
        if (b.y1 > cy1) b.y1 = cy1;
        for (int i = 0; i < nx->n; i++) {
            const struct ui_node *n = &nx->node[i];
            if (!meets2(&n->box, &b))
                continue;
            struct ui_box piece[VIS_MAX];
            int np = visible(nx, i, &b, opq, nopq, piece);
            if (np > 1) {                        /* dense pieces: one paint over their bounding box (a paint has a
                                                    fixed cost: the text fitted, the geometry; the extra pixels are
                                                    painted over by the later opaque nodes anyway) */
                struct ui_box bb = piece[0];
                uint32_t sum = area(&piece[0]);
                for (int k = 1; k < np; k++) { bb = join(bb, &piece[k]); sum += area(&piece[k]); }
                if (2u * sum >= area(&bb)) { piece[0] = bb; np = 1; }
            }
            for (int k = 0; k < np; k++) {
                c->cx0 = piece[k].x0; c->cy0 = piece[k].y0; c->cx1 = piece[k].x1; c->cy1 = piece[k].y1;
                u->under = (n->flags & UI_NODE_ON_BG) != 0;
                s->kinds[n->kind].paint(u, nx->arena + n->arg);
                u->under = 0;
                s->st_painted++;
            }
        }
    }
    c->cx0 = cx0; c->cy0 = cy0; c->cx1 = cx1; c->cy1 = cy1;
    if (s->scroll_dy) {                          /* send the moved area, and what was painted outside it */
        struct ui_box a = s->scroll_area;
        int k = 0;
        struct ui_box out[UI_SCENE_RECTS];
        out[k++] = a;
        for (int r = 0; r < s->nrect; r++) {
            if (holds(&a, &s->dmg[r])) continue;
            if (k < UI_SCENE_RECTS) out[k++] = s->dmg[r];
            else out[k - 1] = join(out[k - 1], &s->dmg[r]);
        }
        for (int r = 0; r < k; r++) { s->rect[r] = out[r]; s->st_px += area(&out[r]); }
        s->nrect = k;
    }
    /* new UI_NODE_OVER nodes: painted over what the screen holds, then the nodes after them in their box (a piece
       hidden by a later opaque node is left to it), and their boxes sent */
    for (int o = 0; o < nover && !s->full; o++) {
        const struct ui_box ob = nb(&nx->node[over[o]]);
        for (int i = over[o]; i < nx->n; i++) {
            if (!meets2(&nx->node[i].box, &ob))
                continue;
            struct ui_box piece[VIS_MAX];
            int np = visible(nx, i, &ob, opq, nopq, piece);
            for (int k = 0; k < np; k++) {
                c->cx0 = piece[k].x0; c->cy0 = piece[k].y0; c->cx1 = piece[k].x1; c->cy1 = piece[k].y1;
                u->under = (nx->node[i].flags & UI_NODE_ON_BG) != 0;
                s->kinds[nx->node[i].kind].paint(u, nx->arena + nx->node[i].arg);
                u->under = 0;
                s->st_painted++;
            }
        }
        c->cx0 = cx0; c->cy0 = cy0; c->cx1 = cx1; c->cy1 = cy1;
        struct ui_box b = ob;
        if (b.x0 < cx0) b.x0 = cx0;
        if (b.y0 < cy0) b.y0 = cy0;
        if (b.x1 > cx1) b.x1 = cx1;
        if (b.y1 > cy1) b.y1 = cy1;
        if (s->nrect < UI_SCENE_RECTS) s->rect[s->nrect++] = b;
        else s->rect[s->nrect - 1] = join(s->rect[s->nrect - 1], &b);
        s->st_px += area(&b);
    }
    nx->whole = !s->overflow;
    s->cur = !s->cur;
    s->have_prev = 1;
    s->overflow = 0;
    return s->nrect;
}
