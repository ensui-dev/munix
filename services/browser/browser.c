/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Folder browser. See munix/browser.h. */
#include <stdint.h>
#include "munix/browser.h"

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }


uint32_t br_name_hash(const char *name)
{
    uint32_t h = 2166136261u;
    for (; *name; name++)
        h = (h ^ (uint32_t)up((unsigned char)*name)) * 16777619u;
    return h ? h : 1u;
}

/* a playable file: its extension (after the last dot, at most 4 bytes, without case) one the player decodes. One
   walk over the name, then one comparison: listing a folder calls this for every entry (ap30emu: six end-of-name
   checks a file took 15 ms of a 2,100-file pass) */
int br_playable(const char *n)
{
    const char *dot = 0;
    for (const char *c = n; *c; c++)
        if (*c == '.') dot = c;
    if (!dot || dot == n) return 0;             /* no extension, or a name that is only one (".flac") */
    uint32_t x = 0;
    unsigned k = 0;
    for (const char *c = dot + 1; *c; c++, k++) {
        if (k == 4) return 0;
        x = x << 8 | (uint32_t)up((unsigned char)*c);
    }
    switch (k) {
    case 3: return x == 0x574156u /* WAV */ || x == 0x4D5033u /* MP3 */ || x == 0x445346u /* DSF */ ||
                   x == 0x444646u /* DFF */;
    case 4: return x == 0x464C4143u /* FLAC */ || x == 0x4F505553u /* OPUS */;
    default: return 0;
    }
}

static void copy(char *d, const char *s)
{
    unsigned n = fs_utf8_fit(s, BR_NAMEC - 1), i = 0;   /* whole characters only */
    for (; i < n; i++) d[i] = s[i];
    d[i] = 0;
}

/* what the player decodes, for the file system's filter (fs_dir_filter): other files are left out before their names
   are built; br_playable still checks what passes */
static const char *const br_exts[] = { "WAV", "FLAC", "MP3", "DSF", "DFF", "OPUS" };

static int keep(const struct fs_entry *e)
{
    if (pg_hidden(e, 0)) return 0;
    if (e->attr & FS_ATTR_DIR) return PG_FOLDER;
    return e->size ? 1 : 0;                      /* the filter (br_exts) passed only what the player plays */
}

static int keep_top(const struct fs_entry *e) { return pg_hidden(e, 1) ? 0 : keep(e); }     /* of a volume's top folder */

static int list(struct browser *b)
{
    const struct br_level *lv = &b->stack[b->depth];
    struct fs_entry d = { .cluster = lv->cluster, .size = lv->size, .contiguous = lv->contiguous, .attr = FS_ATTR_DIR };
    b->n = b->folders = 0;
    b->skipped = 0;
    if (!b->nch) {                               /* the first listing: its own chunk (a second one given before) */
        b->ch[0] = &b->own;
        b->nch = b->ch[1] ? 2 : 1;
    }
    for (int k = 0; k < b->nch; k++) b->ch[k]->n = 0;
    b->cur = 0;
    /* the top in the same walk as the samples: a large folder's first screen is two passes away, not four (F-004);
       the ranges are counted when a row past the top is first read */
    b->pg.exts = br_exts;                        /* (set before every open: the struct may have been cleared) */
    b->pg.nexts = sizeof br_exts / sizeof br_exts[0];
    int n0 = pg_open_first(&b->pg, b->vol, &d, b->depth ? keep : keep_top, BR_PAGE, BR_MAX, b->samp, b->count, BR_SAMP, b->heap, &b->dir,
                           &b->ent, b->ch[0]->item);
    b->err = n0 < 0 ? n0 : 0;
    if (b->err)
        return -1;
    b->n = (int)b->pg.total;
    b->folders = (int)b->pg.dirs;
    b->skipped = b->pg.left_out;
    b->ch[0]->first = 0;
    b->ch[0]->n = n0;
    b->ch[0]->used = ++b->tick;
    b->chunk_reads++;
    return 0;
}

const struct pg_slot *br_at(struct browser *b, int i)
{
    if (i < 0 || i >= b->n)
        return 0;
    uint32_t u = (uint32_t)i;
    int k = -1, victim = 0;
    for (int j = 0; j < b->nch; j++) {
        struct br_chunk *c = b->ch[j];
        if (c->n && u >= c->first && u < c->first + (uint32_t)c->n) { k = j; break; }
        if (!c->n || (b->ch[victim]->n && c->used < b->ch[victim]->used)) victim = j;   /* empty, else the oldest */
    }
    if (k < 0) {
        /* a row just past a chunk in RAM (scrolling): the next chunk from that chunk's entry BR_MARGIN rows back (or
           ahead), by its key, so it holds the whole screen and the rows beyond; anywhere else, the pager's chunk */
        const struct pg_slot *near = 0;
        uint32_t npos = 0;
        int down = 1;
        for (int j = 0; j < b->nch && !near; j++) {
            const struct br_chunk *h = b->ch[j];
            if (!h->n) continue;
            uint32_t end = h->first + (uint32_t)h->n;
            if (u >= end && u - BR_MARGIN >= h->first && u - BR_MARGIN < end) {
                npos = u - BR_MARGIN; near = &h->item[npos - h->first]; down = 1;
            } else if (u < h->first && u + BR_MARGIN >= h->first && u + BR_MARGIN < end) {
                npos = u + BR_MARGIN; near = &h->item[npos - h->first]; down = 0;
            }
        }
        struct br_chunk *c = b->ch[victim];
        struct pg_key key;                      /* (the victim may be the chunk the key is in) */
        if (near) key = near->key;
        if (victim) b->lent = 0;                /* taken back */
        c->n = 0;
        uint32_t first = 0;
        int got = near ? pg_chunk_near(&b->pg, &key, npos, down, c->item, &first, &b->dir, &b->ent)
                       : pg_chunk(&b->pg, u, c->item, &first, &b->dir, &b->ent);
        b->chunk_reads++;
        b->err = got < 0 ? got : 0;
        if (got <= 0 || u < first || u >= first + (uint32_t)got)
            return 0;
        c->first = first;
        c->n = got;
        k = victim;
    }
    b->cur = k;
    b->ch[k]->used = ++b->tick;
    return &b->ch[k]->item[u - b->ch[k]->first];
}

void br_second_chunk(struct browser *b, struct br_chunk *area)
{
    b->ch[1] = area;
    b->nch = 0;                                  /* (counted again at the next listing) */
}

void *br_lend(struct browser *b, uint32_t *size)
{
    struct br_chunk *c = b->ch[1];
    *size = c ? (uint32_t)sizeof c->item : 0u;    /* (not its count, which stays the browser's: 0) */
    if (!c)
        return 0;
    if (b->nch == 2 && c->n && b->cur == 1) {    /* it holds the rows on the screen: they move to the browser's own */
        b->own = *c;
        b->cur = 0;
    }
    c->n = 0;
    b->lent = 1;
    return c->item;
}

int br_open_root(struct browser *b, struct fs_vol *vol)
{
    b->vol = vol;
    b->depth = 0;
    b->stack[0] = (struct br_level){ .name = "/" };
    return list(b);
}

int br_enter(struct browser *b, int i)
{
    const struct pg_slot *it = br_at(b, i);
    if (!it)
        return -1;
    if (!it->key.dir)
        return 0;
    if (b->depth >= BR_DEPTH)
        return -1;
    struct br_level *lv = &b->stack[b->depth + 1];  /* the level filled in before the depth names it (another task may */
    lv->cluster = it->cluster;                       /* read the current folder, brapp_folder) */
    lv->size = it->size;
    lv->hash = it->key.hash;
    lv->contiguous = it->contiguous;
    copy(lv->name, it->name);
    b->depth++;
    list(b);
    return 1;
}

int br_up(struct browser *b)
{
    if (!b->depth)
        return 0;
    b->depth--;
    list(b);
    return 1;
}

const char *br_title(const struct browser *b) { return b->stack[b->depth].name; }

void br_dir_entry(const struct browser *b, struct fs_entry *e)
{
    const struct br_level *lv = &b->stack[b->depth];
    *e = (struct fs_entry){ .cluster = lv->cluster, .size = lv->size, .contiguous = lv->contiguous, .attr = FS_ATTR_DIR };
    copy(e->name, lv->name);
}
