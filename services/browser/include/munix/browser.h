/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Folder browser (alpha gate A-2; the UI shell's folder screen): walks a FAT32 / exFAT volume's folders, listing
 * the current one as sub-folders first, then playable files (WAV, FLAC, MP3, DSF, DFF, Opus), each group sorted by
 * name without case, as the player sorts (munix/pager.h). A folder is listed a chunk at a time (up to BR_PAGE
 * entries in RAM, names cut to PG_NAME - 1 bytes), up to BR_MAX entries (feature F-005): drawing a row of a chunk in
 * RAM reads nothing from the card; any other position is about one pass over the directory away. A product with the
 * room may give the browser a second chunk (br_second_chunk): the two are kept, the least recently used replaced, so
 * a screen that spans two chunks, scrolled back and forth across their border, is read once (F-004). Each file carries the hash the player names tracks by
 * (player_name_hash: FNV-1a of the name in capitals), so a chosen file is found again in the player's own list.
 * Uses its own fs_vol (its own FAT cache), mounted by the caller on a reader that serialises the card (the block
 * server). Portable C (host-tested: tools/tests/test_browser_host.py). Generic (D-028).
 */
#ifndef MUNIX_BROWSER_H
#define MUNIX_BROWSER_H

#include <stdint.h>
#include "munix/fs.h"
#include "munix/pager.h"

#define BR_PAGE  64                              /* entries a chunk holds in RAM */
#define BR_CHUNKS 2                              /* the most chunks kept: its own, and one a product may give */
#define BR_MARGIN 16u                            /* rows a screen and more: how far back (or ahead) of a row just past a
                                                    chunk the next one starts, from that chunk's entry there */
#define BR_MAX   4096                            /* entries per folder; more are counted, not listed */
#define BR_SAMP  64                              /* the pager's samples (2000 entries: about 31 a chunk) */
#define BR_NAMEC 48
#define BR_DEPTH 8                               /* folder levels below the root */


/* name: for display, cut to what a list row keeps; hash: of the whole name (0 at the root) */
struct br_level { uint32_t cluster, size, hash; uint8_t contiguous; char name[BR_NAMEC]; };

struct br_chunk {
    struct pg_slot item[BR_PAGE];                /* entries first .. first + n - 1 */
    uint32_t first;
    int n;                                       /* 0: empty */
    uint32_t used;                               /* when it was last used (the browser's tick) */
};

struct browser {
    struct fs_vol *vol;
    struct fs_dir dir;
    struct fs_entry ent;
    struct br_level stack[BR_DEPTH + 1];         /* [0] = the root */
    int depth;
    struct pager pg;
    struct pg_key samp[BR_SAMP];
    uint16_t count[BR_SAMP + 1];
    uint16_t heap[BR_PAGE];
    struct br_chunk own;                         /* its own chunk */
    struct br_chunk *ch[BR_CHUNKS];              /* the chunks in use: own, and the product's (br_second_chunk) */
    int nch;
    int cur;                                     /* the chunk the last br_at used */
    int lent;                                    /* br_lend(): the second chunk's memory holds the borrower's data */
    uint32_t tick;
    uint32_t chunk_reads;                        /* chunks read from the card (a pass each, or more): for the tests */
    int n, folders;                              /* entries listed; how many of them are folders (they come first) */
    uint32_t skipped;                            /* entries beyond BR_MAX */
    int err;                                     /* the last listing's fs error (0 = none) */
};

/* entry i of the current folder (its chunk read if no chunk in RAM holds it, replacing the least recently used); NULL
   past the end or on a read error. The pointer stays valid until a br_at that reads a chunk (another entry's) */
const struct pg_slot *br_at(struct browser *b, int i);
/* the chunk the last br_at used: its first position and its count (0: none) */
static inline int br_chunk(const struct browser *b, uint32_t *first)
{
    *first = b->ch[b->cur]->first;
    return b->ch[b->cur]->n;
}
/* a second chunk in the product's memory (sizeof(struct br_chunk) bytes, word-aligned, NULL: none), given once after
   the struct is cleared and before the first listing; the browser only ever writes it */
void br_second_chunk(struct browser *b, struct br_chunk *area);
/* The second chunk's memory lent for other data, for code in the browser's own task: NULL without one, else *size bytes
   (BR_PAGE slots, word-aligned). The chunk used last stays in RAM. The browser takes the memory back without asking when a list needs
   a chunk: what was put there may be used only while br_lent() says 1. */
void *br_lend(struct browser *b, uint32_t *size);
static inline int br_lent(const struct browser *b) { return b->lent; }
/* list the volume's root */
int br_open_root(struct browser *b, struct fs_vol *vol);
/* item i: a folder is entered and listed (1); a file: 0; a bad index or a folder too deep: -1 */
int br_enter(struct browser *b, int i);
/* the parent folder, listed again (1); 0 at the root */
int br_up(struct browser *b);
/* the current folder's name ("/" at the root) */
const char *br_title(const struct browser *b);
/* the current folder as an fs_entry (for the player to scan it) */
void br_dir_entry(const struct browser *b, struct fs_entry *e);
/* = player_name_hash (munix/player.h) */
uint32_t br_name_hash(const char *name);
int br_playable(const char *name);

#endif
