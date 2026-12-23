/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Folder browser (alpha gate A-2; the UI shell's folder screen): walks a FAT32 / exFAT volume's folders, listing
 * the current one as sub-folders first, then playable files (WAV, FLAC, MP3, DSF, DFF), each group sorted by name
 * without case, as the player sorts. The list is kept in RAM (BR_MAX entries, names cut to BR_NAMEC - 1 bytes), so
 * drawing a row reads nothing from the card. Each file carries the hash the player names tracks by
 * (player_name_hash: FNV-1a of the name in capitals), so a chosen file is found again in the player's own list.
 * Uses its own fs_vol (its own FAT cache), mounted by the caller on a reader that serialises the card (the block
 * server). Portable C (host-tested: tools/tests/test_browser_host.py). Generic (D-028).
 */
#ifndef MUNIX_BROWSER_H
#define MUNIX_BROWSER_H

#include <stdint.h>
#include "munix/fs.h"

#define BR_MAX   256                             /* entries per folder; more are counted, not listed */
#define BR_NAMEC 48
#define BR_DEPTH 8                               /* folder levels below the root */

struct br_item {
    char name[BR_NAMEC];
    uint32_t hash;                               /* player_name_hash of the full name */
    uint32_t cluster, size;
    uint8_t dir, contiguous;
};

struct br_level { uint32_t cluster, size; uint8_t contiguous; char name[BR_NAMEC]; };

struct browser {
    struct fs_vol *vol;
    struct fs_dir dir;
    struct fs_entry ent;
    struct br_level stack[BR_DEPTH + 1];         /* [0] = the root */
    int depth;
    struct br_item item[BR_MAX];
    int n, folders;                              /* items listed; how many of them are folders (they come first) */
    uint32_t skipped;                            /* entries beyond BR_MAX */
    int err;                                     /* the last listing's fs error (0 = none) */
};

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
