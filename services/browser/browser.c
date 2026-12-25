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

static int ends(const char *n, const char *ext)
{
    int k = 0, e = 0;
    while (n[k]) k++;
    while (ext[e]) e++;
    if (k <= e) return 0;
    for (int i = 0; i < e; i++)
        if (up(n[k - e + i]) != ext[i]) return 0;
    return 1;
}

int br_playable(const char *n)
{
    return ends(n, ".WAV") || ends(n, ".FLAC") || ends(n, ".MP3") || ends(n, ".DSF") || ends(n, ".DFF") ||
           ends(n, ".OPUS");
}

static void copy(char *d, const char *s)
{
    unsigned n = fs_utf8_fit(s, BR_NAMEC - 1), i = 0;   /* whole characters only */
    for (; i < n; i++) d[i] = s[i];
    d[i] = 0;
}

static int keep(const struct fs_entry *e)
{
    if (e->name[0] == '.') return 0;            /* hidden names */
    if (e->attr & FS_ATTR_DIR) return PG_FOLDER;
    return br_playable(e->name) && e->size ? 1 : 0;   /* files the player can't play are left out */
}

static int list(struct browser *b)
{
    const struct br_level *lv = &b->stack[b->depth];
    struct fs_entry d = { .cluster = lv->cluster, .size = lv->size, .contiguous = lv->contiguous, .attr = FS_ATTR_DIR };
    b->n = b->folders = 0;
    b->skipped = 0;
    b->chunk_n = 0;
    b->err = pg_open(&b->pg, b->vol, &d, keep, BR_PAGE, BR_MAX, b->samp, b->count, BR_SAMP, b->heap, &b->dir, &b->ent);
    if (b->err)
        return -1;
    b->n = (int)b->pg.total;
    b->folders = (int)b->pg.dirs;
    b->skipped = b->pg.left_out;
    if (b->n && !br_at(b, 0))
        return -1;
    return 0;
}

const struct pg_slot *br_at(struct browser *b, int i)
{
    if (i < 0 || i >= b->n)
        return 0;
    uint32_t u = (uint32_t)i;
    if (!b->chunk_n || u < b->chunk_first || u >= b->chunk_first + (uint32_t)b->chunk_n) {
        b->chunk_n = 0;
        uint32_t first = 0;
        int c = pg_chunk(&b->pg, u, b->item, &first, &b->dir, &b->ent);
        b->err = c < 0 ? c : 0;
        if (c <= 0 || u < first || u >= first + (uint32_t)c)
            return 0;
        b->chunk_first = first;
        b->chunk_n = c;
    }
    return &b->item[u - b->chunk_first];
}

int br_open_root(struct browser *b, struct fs_vol *vol)
{
    b->vol = vol;
    b->depth = 0;
    b->stack[0] = (struct br_level){ 0, 0, 0, "/" };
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
