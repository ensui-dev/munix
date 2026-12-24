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
    struct ui_scene_list *l = &s->l[s->cur];
    l->n = l->used = 0;
    l->epoch = epoch;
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
                           (uint16_t)at, (uint16_t)o, (uint8_t)(flags & ~UI_NODE_TEXT), (uint8_t)kd };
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

static void glyph_ink(const struct ui_font *f, unsigned g, int pen, int y, struct ui_box *b)
{
    const struct ui_glyph *gl = &f->glyph[g];
    if (!gl->w) return;
    int x0 = pen + gl->dx, y0 = y + f->ascent - gl->top;
    if (b->x1 < b->x0) *b = (struct ui_box){ x0, y0, x0 + gl->w - 1, y0 + gl->h - 1 };
    else grow(b, x0, y0, x0 + gl->w - 1, y0 + gl->h - 1);
}

void ui_scene_text(struct ui_scene *s, uint16_t key, int x, int y, const char *str, const struct ui_font *f,
                   uint16_t col, uint16_t bg)
{
    struct ui_box b = NONE;
    const char *p = str;
    unsigned g;
    int pen = x;
    while (ui_next_char(&p, &g)) {
        glyph_ink(f, g, pen, y, &b);
        pen += f->glyph[g].adv;
    }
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
    uint8_t ga[TXT_MAX], gb[TXT_MAX];
    int16_t xa[TXT_MAX], xb[TXT_MAX];
    int na = 0, nb = 0;
    unsigned g;
    const char *p = ui_scene_str(a, sizeof *a, 0);
    for (int pen = a->x; ui_next_char(&p, &g); pen += a->f->glyph[g].adv) {
        if (na == TXT_MAX) return -1;
        ga[na] = (uint8_t)g; xa[na++] = (int16_t)pen;
    }
    p = ui_scene_str(b, sizeof *b, 0);
    for (int pen = b->x; ui_next_char(&p, &g); pen += b->f->glyph[g].adv) {
        if (nb == TXT_MAX) return -1;
        gb[nb] = (uint8_t)g; xb[nb++] = (int16_t)pen;
    }
    int k = 0;
    while (k < na && k < nb && ga[k] == gb[k] && xa[k] == xb[k]) k++;
    int ia = na - 1, ib = nb - 1;
    while (ia >= k && ib >= k && ga[ia] == gb[ib] && xa[ia] == xb[ib]) { ia--; ib--; }
    struct ui_box d = NONE;
    for (int i = k; i <= ia; i++) glyph_ink(a->f, ga[i], xa[i], a->y, &d);
    for (int i = k; i <= ib; i++) glyph_ink(b->f, gb[i], xb[i], b->y, &d);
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
    for (unsigned i = 0; i < n->argn / 4u; i++) h = (h ^ a[i]) * 16777619u;
    h = (h ^ (uint32_t)(n->box.x0 | n->box.y0 << 16)) * 16777619u;
    h = (h ^ (uint32_t)(n->box.x1 | n->box.y1 << 16)) * 16777619u;
    return h ^ ((uint32_t)n->kind * 0x9E3779B1u);
}

/* the parts of node i inside rectangle r that no later opaque node covers (painter's order: those pixels would be
   painted over), as at most VIS_MAX boxes; past that the node is painted whole (correct, only slower) */
#define VIS_MAX 8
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
    for (int i = 0; i < nx->n; i++) nx->node[i].hash = node_hash(nx, &nx->node[i]);
    s->ndmg = 0;
    s->st_changed = 0;
    s->full = !s->have_prev || s->overflow || pv->epoch != nx->epoch;
    if (!s->full) {
        uint8_t map[MAP] = { 0 }, seen[UI_SCENE_NODES] = { 0 };
        for (int i = 0; i < pv->n; i++) {
            unsigned k = (pv->node[i].key * 2654435761u) >> 25;
            while (map[k]) k = (k + 1u) & (MAP - 1u);
            map[k] = (uint8_t)(i + 1);
        }
        for (int i = 0; i < nx->n && !s->full; i++) {
            const struct ui_node *n = &nx->node[i];
            int j = find(map, pv, n->key);
            if (j < 0) { damage(s, u, nb(n)); s->st_changed++; continue; }
            seen[j] = 1;
            const struct ui_node *p = &pv->node[j];
            if (p->hash == n->hash) continue;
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
            if (!seen[j]) { damage(s, u, nb(&pv->node[j])); s->st_changed++; }
    }
    if (s->full) {
        s->dmg[0] = (struct ui_box){ 0, 0, c->w - 1, c->h - 1 };
        s->ndmg = 1;
    } else {
        merge(s, nx);
    }
    s->nrect = s->ndmg;
    s->st_nodes = (uint32_t)nx->n;
    s->st_painted = s->st_px = 0;
    int cx0 = c->cx0, cy0 = c->cy0, cx1 = c->cx1, cy1 = c->cy1;
    uint8_t opq[UI_SCENE_NODES];
    int nopq = 0;
    for (int i = 0; i < nx->n; i++)
        if (nx->node[i].flags & UI_NODE_OPAQUE) opq[nopq++] = (uint8_t)i;
    for (int r = 0; r < s->nrect; r++) {
        struct ui_box b = s->dmg[r];
        s->rect[r] = b;
        s->st_px += area(&b);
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
                s->kinds[n->kind].paint(u, nx->arena + n->arg);
                s->st_painted++;
            }
        }
    }
    c->cx0 = cx0; c->cy0 = cy0; c->cx1 = cx1; c->cy1 = cy1;
    s->cur = !s->cur;
    s->have_prev = 1;
    s->overflow = 0;
    return s->nrect;
}
