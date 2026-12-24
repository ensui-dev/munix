/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Folder browser (alpha gate A-2; the UI shell's folder screen): walks a FAT32 / exFAT volume's folders, listing
 * the current one as sub-folders first, then playable files (WAV, FLAC, MP3, DSF, DFF), each group sorted by name
 * without case, as the player sorts (munix/pager.h). A folder is listed a chunk at a time (up to BR_PAGE entries in
 * RAM, names cut to PG_NAME - 1 bytes), up to BR_MAX entries (feature F-005): drawing a row of the chunk in RAM
 * reads nothing from the card; any other position is about one pass over the directory away. Each file carries the hash the player names tracks by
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
#define BR_MAX   4096                            /* entries per folder; more are counted, not listed */
#define BR_SAMP  64                              /* the pager's samples (2000 entries: about 31 a chunk) */
#define BR_NAMEC 48
#define BR_DEPTH 8                               /* folder levels below the root */


struct br_level { uint32_t cluster, size; uint8_t contiguous; char name[BR_NAMEC]; };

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
    struct pg_slot item[BR_PAGE];                /* the chunk in RAM: entries chunk_first .. + chunk_n - 1 */
    uint32_t chunk_first;
    int chunk_n;                                 /* 0: none */
    int n, folders;                              /* entries listed; how many of them are folders (they come first) */
    uint32_t skipped;                            /* entries beyond BR_MAX */
    int err;                                     /* the last listing's fs error (0 = none) */
};

/* entry i of the current folder (its chunk read if it is not the one in RAM); NULL past the end or on a read error */
const struct pg_slot *br_at(struct browser *b, int i);
/* the chunk in RAM: its first position and its count (0: none) */
static inline int br_chunk(const struct browser *b, uint32_t *first) { *first = b->chunk_first; return b->chunk_n; }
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
