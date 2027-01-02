/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The volume as the library's builder sees it: see munix/libwalk.h. */
#include "munix/libwalk.h"
#include "munix/pager.h"

static const char *const exts[] = { "WAV", "FLAC", "MP3", "DSF", "DFF", "OPUS",         /* LW_* - 1; AIFF and AIF are one */
                                    "M4A", "AAC", "OGG", "WMA", "APE", "AIFF", "AIF", "M3U", "M3U8" };
#define SONGS 13u                                /* of these */

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int same(const char *a, const char *b) { while (*a && up(*a) == up(*b)) { a++; b++; } return up(*a) == up(*b); }

static unsigned format_of(const char *n)
{
    const char *dot = 0;
    for (; *n; n++) if (*n == '.') dot = n;
    for (unsigned i = 0; dot && i < sizeof exts / sizeof *exts; i++) if (same(dot + 1, exts[i])) return i < LW_AIFF ? i + 1u : i < SONGS ? LW_AIFF : LW_LIST;
    return 0;
}

static int stopped(struct lw *w) { return (w->turn && w->turn()) || w->v->gen != w->gen || fs_state(w->v) != FS_READY; }

/* a folder or file for the file system (a struct fs_entry is too large for the stack) */
static const struct fs_entry *arg(struct lw *w, uint32_t cluster, uint32_t size, int contiguous)
{
    w->arg.cluster = cluster;
    w->arg.size = size;
    w->arg.contiguous = contiguous != 0;
    w->arg.attr = FS_ATTR_DIR;                   /* (fs_extents doesn't look) */
    return &w->arg;
}

/* something could not be read. If the start of the volume's folders can't be read either, it is not that folder or file
   but the volume (a card pulled out): nothing found from here on would be true */
static int bad(struct lw *w)
{
    if (stopped(w)) return LB_WALK_STOP;
    int e = fs_opendir(w->v, &w->dir, arg(w, 0, 0, 0));
    if (!e) e = fs_readdir(&w->dir, &w->ent);
    return e < 0 || stopped(w) ? LB_WALK_STOP : LB_WALK_BAD;
}

static int w_open(void *c, const struct li_folder *f)
{
    struct lw *w = (struct lw *)c;
    uint32_t run = li_sectors(f);
    if (stopped(w)) return LB_WALK_STOP;
    w->top = !f->cluster;
    if (fs_opendir(w->v, &w->dir, arg(w, f->cluster, run * 512u, run != 0))) return bad(w);
    fs_dir_filter(&w->dir, exts, w->lists ? sizeof exts / sizeof *exts : SONGS);
    if (w->turn) fs_dir_turn(&w->dir, w->turn);
    return 0;
}

static int w_next(void *c, struct lb_ent *e)
{
    struct lw *w = (struct lw *)c;
    const struct fs_entry *f = &w->ent;
    for (;;) {
        int r = fs_readdir(&w->dir, &w->ent);
        if (r < 0) return bad(w);
        if (!r) return LB_WALK_END;
        if (pg_hidden(f, w->top)) continue;
        *e = (struct lb_ent){ .name = f->name, .cluster = f->cluster, .contiguous = f->contiguous };
        if (f->attr & FS_ATTR_DIR) {
            if (w->top && pg_is(f->name, "Android")) continue;      /* (what apps keep: a card from such a player) */
            uint64_t n = (f->size + 511u) / 512u;
            if (f->contiguous && n > 0x7FFFFFu) continue;        /* (exFAT: 256 MB at most) */
            e->dir = 1;
            if (f->cluster == w->v->root) e->cluster = 0;        /* (damage: the top folder again) */
            e->run = f->contiguous ? (uint32_t)n : 0;
            return 1;                                            /* (its time says nothing about what is in it) */
        }
        e->format = (uint8_t)format_of(f->name);
        if (!e->format || !f->size || !f->cluster || f->size > 0xFFFFFFFFu) continue;
        e->list = e->format == LW_LIST;
        if (e->list && !w->lists) continue;
        e->size = (uint32_t)f->size;
        e->time = f->time;
        return 1;
    }
}

/* tags_read_fn, through the file's pieces, nbuf sectors at once: a command costs far more than its length */
static int rd(void *c, uint32_t off, void *dst, uint32_t n)
{
    struct lw *w = (struct lw *)c;
    uint32_t done = 0;
    while (done < n && !w->lost) {
        uint32_t sec = (off + done) / 512u;
        if (sec < w->at || sec >= w->at + w->n) {
            uint32_t s = sec - sec % w->nbuf;
            w->at = s;
            w->n = 0;
            for (uint32_t i = 0; i < w->nx && w->n < w->nbuf; i++) {
                if (s >= w->x[i].sectors) { s -= w->x[i].sectors; continue; }
                uint32_t k = w->x[i].sectors - s;
                if (k > w->nbuf - w->n) k = w->nbuf - w->n;
                if ((w->turn && w->turn()) || w->v->read(w->v->ctx, w->x[i].lba + s, k, w->buf + 128u * w->n)) { w->lost = 1; w->n = 0; return -1; }
                w->n += k;
                s = 0;
            }
            if (sec >= w->at + w->n) break;      /* past the pieces known */
        }
        uint32_t o = off + done - w->at * 512u, k = w->n * 512u - o;
        if (k > n - done) k = n - done;
        __builtin_memcpy((uint8_t *)dst + done, (const uint8_t *)w->buf + o, k);
        done += k;
    }
    return w->lost ? -1 : (int)done;
}

int lw_file(void *c, const struct lb_ent *e)
{
    struct lw *w = (struct lw *)c;
    uint32_t all;
    w->at = w->n = w->nx = 0;
    int r = fs_extents(w->v, arg(w, e->cluster, e->size, e->contiguous), w->x, LW_EXTENTS, &w->nx, &all);
    w->lost = r && r != FS_ENOSPC && !w->nx;
    return w->lost ? -1 : 0;
}
int lw_read(void *c, uint32_t off, void *dst, uint32_t n) { return rd(c, off, dst, n) == (int)n ? 0 : -1; }

/* a file whose tags can't be read is a song all the same, without them or with those read before */
static int w_tags(void *c, const struct lb_ent *e, struct lb_tags *t)
{
    struct lw *w = (struct lw *)c;
    struct tags_format fm;
    if (stopped(w)) return LB_WALK_STOP;
    if (!lw_file(w, e)) {
        tags_read_lib(rd, w, e->size, &w->tag, &t->text, w->text);
        t->track = w->tag.track;
        t->year = w->tag.year;
        t->ext = e->format >= LW_M4A;
        if (!w->lost && !t->ext && tags_format(rd, w, e->size, &fm) && fm.rate) {
            uint32_t s = fm.frames / fm.rate;
            t->len_s = (uint16_t)(s > 0xFFFFu ? 0xFFFFu : s);
            t->sound = (uint8_t)lr_sound(fm.rate, fm.ch);
        }
        if (!w->lost && (e->format == LW_OPUS || e->format == LW_M4A)) {
            uint32_t s = tags_seconds(rd, w, e->size, w->text);
            t->len_s = (uint16_t)(s > 0xFFFFu ? 0xFFFFu : s);
        }
    }
    if (stopped(w)) return LB_WALK_STOP;
    if (!w->lost) return 0;
    /* (the folder's pass goes on after this: only its own sectors are looked at, by a read of the top folder's first) */
    uint32_t lba = w->v->data_lba + (w->v->root - 2u) * w->v->spc;
    return w->v->read(w->v->ctx, lba, 1, w->buf) ? LB_WALK_STOP : 0;
}

void lw_init(struct lw *w, struct lb_walk *o)
{
    w->gen = w->v->gen;
    *o = (struct lb_walk){ .open = w_open, .next = w_next, .tags = w_tags, .ctx = w };
}
