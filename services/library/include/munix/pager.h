/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A folder in name order, a chunk at a time (feature F-005: folders larger than RAM list in full). Nothing is kept
 * but one chunk (at most per_page entries) in the caller's slots, a few sampled keys and a count per range; nothing
 * is written.
 *
 *   open    pass 1: the entries kept, the folders among them, each group's common name prefix. A folder that fits
 *           one chunk stops there. Otherwise pass 2 samples keys (reservoir, a fixed seed: the same folder gives the
 *           same samples), sorted; pass 3 counts the entries of each range between neighbouring samples.
 *   chunk   the range holding a position, in order: one pass that keeps the range's entries (a heap over the slots).
 *           A range larger than per_page is read in pieces in order (a pass each; rare: about two samples per chunk).
 *
 * So any position of a 4096-entry folder is one pass away, the end as much as the start.
 *
 * The order: folders first, then files; within each, the name without case (ASCII letters; other bytes as they
 * are), then the full name's hash, then the place in the directory. The name is compared from the end of the prefix
 * every entry of its group shares, on PG_KEY - 1 bytes from there: one album's "Artist - Album - 01 Title" names,
 * however long their common part, sort by the part that differs. Only names that agree on those PG_KEY - 1 bytes
 * too (in a folder that mixes long prefixes) fall back to the hash order.
 * Portable C (host-tested: tools/tests/test_pager_host.py). Generic (D-028).
 */
#ifndef MUNIX_PAGER_H
#define MUNIX_PAGER_H

#include <stdint.h>
#include "munix/fs.h"

#define PG_KEY   64                              /* key bytes from the group's common prefix on (with the NUL) */
#define PG_NAME  40                              /* a slot's name for display: its start, whole characters */

struct pg_key { char k[PG_KEY]; uint32_t hash; uint16_t ord; uint8_t dir, pad; };
struct pg_slot {
    struct pg_key key;                           /* key.hash: player_name_hash of the full name; key.dir: a folder */
    char name[PG_NAME];
    uint32_t cluster, size;
    uint8_t contiguous, kind, pad[2];            /* kind: what the keep function said (a file's kind, PG_FOLDER) */
};

/* which entries a folder lists: 0 leave out, 1-127 a file (of a kind the caller chooses: the slot keeps it),
   PG_FOLDER a folder */
#define PG_FOLDER 128
typedef int (*pg_keep_fn)(const struct fs_entry *e);

struct pager {
    struct fs_vol *vol;
    struct fs_entry folder;
    pg_keep_fn keep;
    uint32_t total, dirs, left_out;              /* entries kept (at most max), folders among them, entries past that */
    uint32_t max;                                /* the most entries listed (the first max kept in directory order) */
    uint16_t lcp[2];                             /* the common prefix in bytes: [0] files, [1] folders */
    uint16_t per_page;                           /* a chunk's most entries (the caller's slots) */
    uint16_t nsamp, cap;                         /* samples in use; the caller's room for them */
    int err;                                     /* the last pass's fs error (0 = none) */
    struct pg_key *samp;                         /* the caller's: cap sorted samples (range r: samp[r-1] <= key < samp[r]) */
    uint16_t *count;                             /* the caller's: cap + 1 entries per range */
    uint16_t *heap;                              /* the caller's: per_page slot indices for a pass (each pager its own:
                                                    two tasks' passes may interleave while they wait for the card) */
    /* a range larger than per_page, read in pieces: the last piece read (its range, first position, count, last key) */
    int piece_r;
    uint32_t piece_at, piece_n;
    struct pg_key piece_last;
};

/* the folder opened (the passes above). samp / count: the caller's memory for cap samples and cap + 1 counts (cap
   about 2 x max / per_page); heap: per_page entries; max: the most entries listed. d / e: the caller's directory and
   entry scratch. Nothing is shared between two pagers: each may run its passes in its own task. 0, or an fs error */
int pg_open(struct pager *p, struct fs_vol *v, const struct fs_entry *folder, pg_keep_fn keep, unsigned per_page,
            uint32_t max, struct pg_key *samp, uint16_t *count, unsigned cap, uint16_t *heap, struct fs_dir *d,
            struct fs_entry *e);
/* the chunk holding position i (0 .. total - 1) into out[0 .. per_page - 1] in order: its entry count (0 past the
   end), its first position in *first; an fs error (< 0) */
int pg_chunk(struct pager *p, uint32_t i, struct pg_slot *out, uint32_t *first, struct fs_dir *d, struct fs_entry *e);
/* the hash a slot's key carries (FNV-1a of the name in capitals; = player_name_hash, br_name_hash) */
uint32_t pg_name_hash(const char *name);

#endif
