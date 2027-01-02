/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The library's file: see munix/libfile.h. */
#include "munix/libfile.h"
#include "munix/pager.h"

#define TEMP   "NEW.TMP"
#define MARK   0x324C584Du              /* "MXL2"; "MXLI" was a file whose rest wasn't cleared (M-111): that is done again */

static int f_rd(void *c, uint32_t s, uint32_t n, void *d)
{
    const struct lf *l = (const struct lf *)c;
    if (!l->lba || l->gen != l->v->gen || s >= l->sectors || n > l->sectors - s) return -1;
    int e = l->v->read(l->v->ctx, l->lba + s, n, d);
    return e ? e : l->gen != l->v->gen;          /* (mounted anew: not ours) */
}
static int f_wr(void *c, uint32_t s, uint32_t n, const void *d)
{
    struct lf *l = (struct lf *)c;
    return l->f.sectors && l->gen == l->v->gen ? fsw_over(l->w, &l->f, s, n, d) : -1;
}

static void top(struct fs_entry *e) { e->cluster = 0; e->contiguous = 0; e->size = 0; e->attr = FS_ATTR_DIR; }
/* in's entry of that name (in and e may be the same): 1 = *e is it, 0 = it isn't there */
static int look(struct lf *l, struct fs_dir *d, const struct fs_entry *in, const char *name, unsigned dir, struct fs_entry *e)
{
    int r = fs_opendir(l->v, d, in);
    if (r) return r;
    while ((r = fs_readdir(d, e)) > 0)
        if ((e->attr & FS_ATTR_DIR) == dir && pg_is(e->name, name)) return 1;
    return r;
}

/* the file's name: its volume's serial number and size in one */
static void name_of(const struct lf *l, char s[13])
{
    uint32_t k = l->serial ^ l->vsectors * 0x9E3779B1u;
    for (unsigned i = 0; i < 8u; i++) s[i] = "0123456789ABCDEF"[k >> (28u - 4u * i) & 15u];
    __builtin_memcpy(s + 8, ".IDX", 5);
}
uint32_t lf_size(uint32_t songs)
{
    if (songs > LF_SONGS(LF_MAX)) songs = LF_SONGS(LF_MAX);
    uint32_t n = ((songs + songs / 8u) / 750u + 2u) / 2u * 2048u;    /* whole MiB */
    return n < LF_MIN ? LF_MIN : n > LF_MAX ? LF_MAX : n;
}

/* the mark's sector: written last when a file was made, so a cut before that is seen */
static void mark(const struct lf *l, uint32_t *b)
{
    b[0] = MARK;
    b[1] = l->serial;
    b[2] = l->vsectors;
    b[3] = l->copy;
    b[4] = l->sectors;
    b[5] = l->asked;
    b[6] = ~(b[0] ^ b[1] ^ b[2] ^ b[3] ^ b[4] ^ b[5]);
}
static int marked(struct lf *l, uint32_t *b)
{
    uint32_t want[7];
    int e = f_rd(l, l->sectors - 1u, 1, b);
    if (e) return e;
    l->asked = b[5];
    mark(l, want);
    for (unsigned i = 0; i < 7u; i++) if (b[i] != want[i]) return LF_NONE;
    return LF_OK;
}
static int sized(struct lf *l, uint32_t n)       /* 0: not a size of ours */
{
    if (n < LF_MIN || n > LF_MAX || n % 2048u) return 0;
    l->sectors = n;
    l->copy = LF_COPY(n);
    return 1;
}

int lf_open(struct lf *l, struct fs_dir *dir, struct fs_entry *ent)
{
    struct fs_extent x;
    uint32_t n = 0, all;
    char name[13];
    l->io = (struct ix_io){ f_rd, f_wr, l };
    l->lba = l->f.sectors = 0;
    l->gen = l->v->gen;
    name_of(l, name);
    top(ent);
    int r = look(l, dir, ent, FS_HOME, FS_ATTR_DIR, ent);
    if (r > 0) r = look(l, dir, ent, name, 0, ent);
    if (r <= 0) return r ? r : LF_NONE;
    if (ent->size > (uint64_t)LF_MAX * 512u || (uint32_t)ent->size % 512u || !sized(l, (uint32_t)(ent->size / 512u))) return LF_NONE;
    r = fs_extents(l->v, ent, &x, 1, &n, &all);
    if (r == FS_ENOSPC || (!r && (n != 1u || x.sectors < l->sectors))) return LF_NONE;   /* in pieces */
    if (r) return r;
    l->lba = x.lba;
    r = marked(l, dir->buf);                     /* (the folder's pass is over) */
    if (r) l->lba = 0;
    return r;
}

/* a file of that name goes, if there is one */
static int away(struct lf *l, const struct fs_entry *in, const char *name)
{
    int e = fsw_delete_steps(l->w, in, name);
    if (e == FSW_EPARAM) e = fsw_delete(l->w, in, name);         /* (a computer's own way to write the entry) */
    return e == FSW_ENOENT ? 0 : e;
}

int lf_check(struct lf *l, const struct fsw_checker *c, struct fsw_check *k, struct fs_dir *dir, struct fs_entry *ent, uint32_t *buf, uint32_t n, int (*turn)(void))
{
    char name[13];
    int e = fsw_open(l->w, l->v, l->write, buf, n);
    if (e != FSW_EDIRTY || !c->start) return e;
    if ((e = c->start(k, l->w, l->v, buf, n)) != 0) return e;
    name_of(l, name);
    for (unsigned i = 0; i < 3u; i++) {          /* the folder, and what may be written to in it */
        top(ent);
        e = look(l, dir, ent, FS_HOME, FS_ATTR_DIR, ent);
        if (e > 0 && i) e = look(l, dir, ent, i == 1u ? name : TEMP, 0, ent);
        if (e < 0 || (e && ent->cluster && (e = c->own(k, ent)) != 0)) return e;
    }
    while ((e = c->step(k, 4)) > 0) if (turn && turn()) return FSW_ESTALE;
    return e;
}

int lf_make(struct lf *l, struct fs_dir *dir, struct fs_entry *ent, uint32_t *win, uint32_t nwin, uint32_t want, int *fresh)
{
    char name[13];
    uint32_t made = 0;                           /* the size asked for, of a file made just now */
    *fresh = 0;
    l->f.sectors = 0;
    int e = fsw_open(l->w, l->v, l->write, win, nwin);
    if (e) return e;
    name_of(l, name);
    top(ent);
    e = look(l, dir, ent, FS_HOME, FS_ATTR_DIR, ent);
    if (e < 0) return e;
    if (!e && (e = fsw_mkdir(l->w, 0, FS_HOME, ent)) != 0) return e;
    e = fsw_find(l->w, ent, name, &l->f);
    int old = e == FSW_EPIECES || e == FSW_EPARAM || (!e && (!sized(l, l->f.sectors) || l->sectors < want));
    if (old || e == FSW_ENOENT) {
        /* At every moment at most one file has the real name, and it is complete: what goes and what comes is TEMP
           meanwhile, so a cut leaves TEMP at worst, and that is taken away before anything else (munix/fsw.h) */
        l->lba = l->f.sectors = 0;
        e = away(l, ent, TEMP);
        if (!e && old) {
            e = fsw_rename(l->w, ent, name, TEMP);
            e = e == FSW_EPARAM ? away(l, ent, name) : e ? e : away(l, ent, TEMP);
        }
        if (e) return e;
        uint32_t n = made = want < LF_MIN ? LF_MIN : want;
        while ((e = fsw_create_steps(l->w, ent, TEMP, n, &l->f)) == FSW_ENOSPC || e == FSW_EPIECES) {
            if (n == LF_MIN) break;
            n = n / 4096u * 2048u;               /* half of it, or the smallest */
            if (n < LF_MIN) n = LF_MIN;
        }
        (void)sized(l, n);
        l->gen = l->v->gen;
        /* what lies there may be an older index of this very volume, mark and all: the mark goes before the name comes */
        for (uint32_t i = 0; i < 128u; i++) win[i] = 0;
        if (!e) e = f_wr(l, n - 1u, 1, win);
        if (!e) e = fsw_rename(l->w, ent, TEMP, name);
    }
    if (e) { l->f.sectors = 0; return e; }
    l->lba = l->f.lba;
    l->gen = l->v->gen;
    l->bare = 0;
    if (!made && marked(l, win) == LF_OK) return LF_OK;
    l->asked = made ? made : l->sectors;
    *fresh = 1;                                  /* (also with a mark that can't be read: one that was cut off) */
    l->bare = 1;
    if (made || l->clean_lba != l->lba || l->clean_gen != l->gen) l->clean = 0;
    l->clean_lba = l->lba;
    l->clean_gen = l->gen;
    return LF_OK;
}

int lf_clear(struct lf *l, const struct ix_io *io, uint32_t *win, uint32_t nwin)
{
    uint32_t last = l->sectors - 1u, n = last - l->clean < nwin ? last - l->clean : nwin;
    for (uint32_t i = 0; i < 128u * nwin; i++) win[i] = 0;
    if (n) {
        int e = io->wr(io->ctx, l->clean, n, win);
        if (e) return e;
        l->clean += n;
        return 1;
    }
    mark(l, win);
    int e = io->wr(io->ctx, last, 1, win);
    if (!e) e = marked(l, win);
    if (!e) l->bare = 0, l->clean = 0;           /* (made anew one day: from the start) */
    return e == LF_NONE ? FS_EIO : e;
}

int lf_remove(struct lf *l, struct fs_dir *dir, struct fs_entry *ent, uint32_t *win, uint32_t nwin)
{
    char name[13];
    if (lf_open(l, dir, ent)) return 0;
    int e = fsw_open(l->w, l->v, l->write, win, nwin);
    if (e) return e;
    name_of(l, name);
    top(ent);
    e = look(l, dir, ent, FS_HOME, FS_ATTR_DIR, ent);
    return e <= 0 ? e : away(l, ent, name);
}
