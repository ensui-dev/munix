/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Folder browser. See munix/browser.h. */
#include <stdint.h>
#include "munix/browser.h"

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

static int name_cmp(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) { a++; b++; }
    return up(*a) - up(*b);
}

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
    return ends(n, ".WAV") || ends(n, ".FLAC") || ends(n, ".MP3") || ends(n, ".DSF") || ends(n, ".DFF");
}

static void copy(char *d, const char *s)
{
    int i = 0;
    for (; s[i] && i < BR_NAMEC - 1; i++) d[i] = s[i];
    d[i] = 0;
}

/* folders before files, then by name (case ignored) */
static int before(const struct br_item *a, const struct br_item *b)
{
    if (a->dir != b->dir) return a->dir > b->dir;
    return name_cmp(a->name, b->name) < 0;
}

static int list(struct browser *b)
{
    const struct br_level *lv = &b->stack[b->depth];
    struct fs_entry d = { .cluster = lv->cluster, .size = lv->size, .contiguous = lv->contiguous, .attr = FS_ATTR_DIR };
    b->n = b->folders = 0;
    b->skipped = 0;
    b->err = fs_opendir(b->vol, &b->dir, &d);
    if (b->err)
        return -1;
    int r;
    while ((r = fs_readdir(&b->dir, &b->ent)) > 0) {
        int isdir = (b->ent.attr & FS_ATTR_DIR) != 0;
        if (b->ent.name[0] == '.' || (!isdir && (!br_playable(b->ent.name) || !b->ent.size)))
            continue;                            /* hidden names and files the player can't play */
        if (b->n >= BR_MAX) {
            b->skipped++;
            continue;
        }
        struct br_item it;
        copy(it.name, b->ent.name);
        it.hash = br_name_hash(b->ent.name);
        it.cluster = b->ent.cluster;
        it.size = b->ent.size > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)b->ent.size;
        it.dir = (uint8_t)isdir;
        it.contiguous = b->ent.contiguous;
        int k = b->n++;                          /* insertion: the list stays sorted */
        while (k > 0 && before(&it, &b->item[k - 1])) {
            b->item[k] = b->item[k - 1];
            k--;
        }
        b->item[k] = it;
        b->folders += isdir;
    }
    b->err = r < 0 ? r : 0;
    return r < 0 ? -1 : 0;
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
    if (i < 0 || i >= b->n)
        return -1;
    const struct br_item *it = &b->item[i];
    if (!it->dir)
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
