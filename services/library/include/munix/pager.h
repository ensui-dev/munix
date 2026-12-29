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
 *   chunk   a full chunk around a position, in order, anchored on the range holding it: the per_page entries from
 *           the range's start (going down), or ending at its end (going up, i before the last chunk given: read
 *           with the heap reversed), so a chunk extends the way the reader moves and is always full (a range is
 *           about half a chunk: about two samples per chunk). One pass keeps the entries (a heap over the slots).
 *           Chunks may overlap: the caller keeps them by position. A range larger than per_page is read in pieces
 *           in order (a pass each; rare).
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

/* a folder's id, equal for the player and the browser: its volume (0 the microSD, 1 the internal one) and its first
   cluster (0: the volume's top, on every file system). Never 0 (no folder). Another card can give the same id to
   another folder: good only while the volume stays */
static inline uint32_t pg_folder_id(unsigned volume, uint32_t cluster) { return (uint32_t)volume << 31 | (cluster + 1u); }

struct pager {
    /* set by the caller before pg_open / pg_open_first (the opens keep them): the file extensions the folder's walk
       lets through (fs_dir_filter: files of other extensions are left out before their names are built; the keep
       function still decides); NULL: every file */
    const char *const *exts;
    uint32_t nexts;
    int (*turn)(void);                           /* fs_dir_turn's, for every pass; NULL: none. Set like exts */
    struct fs_vol *vol;
    struct fs_entry folder;
    pg_keep_fn keep;
    uint32_t total, dirs, left_out;              /* entries kept (at most max), folders among them, entries past that */
    uint32_t max;                                /* the most entries listed (the first max kept in directory order) */
    uint16_t lcp[2];                             /* the common prefix in bytes: [0] files, [1] folders */
    uint16_t per_page;                           /* a chunk's most entries (the caller's slots) */
    uint16_t nsamp, cap;                         /* samples in use; the caller's room for them */
    uint8_t counted;                             /* count[] is filled (0: pg_open_first left pass 3 for later) */
    uint8_t pad8;
    uint32_t top_n;                              /* pg_open_first: the entries of its top, and the last one's key */
    struct pg_key top_last;
    uint32_t last_first, last_n;                 /* the last chunk given: which way the reader moves */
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
/* As pg_open, for a list that shows its top first (the browser, F-004): pass 1, then one pass that collects the
   first per_page entries in order into out (positions 0 .. n - 1: the same as pg_chunk gives them) and samples the
   keys; the ranges' counts (pass 3) are made when pg_chunk is first asked for a position past the top, in the same
   pass as that chunk when it is the end or the chunk right after the top (anywhere else, a pass before it). So a
   large folder's top is two passes away instead of four, and its end or next chunk one more. Returns n (0 for an
   empty folder), or an fs error */
int pg_open_first(struct pager *p, struct fs_vol *v, const struct fs_entry *folder, pg_keep_fn keep,
                  unsigned per_page, uint32_t max, struct pg_key *samp, uint16_t *count, unsigned cap,
                  uint16_t *heap, struct fs_dir *d, struct fs_entry *e, struct pg_slot *out);
/* the chunk holding position i (0 .. total - 1) into out[0 .. per_page - 1] in order: its entry count (0 past the
   end), its first position in *first; an fs error (< 0) */
int pg_chunk(struct pager *p, uint32_t i, struct pg_slot *out, uint32_t *first, struct fs_dir *d, struct fs_entry *e);
/* a chunk holding the entry whose name has this hash (pg_name_hash), for a reader that knows the name and not the
   position (a file picked in a list, a resume point): one pass that finds it, up to it only, then one that reads the
   chunk from its range's start (one more per chunk's worth of entries before it, when a range is larger than a
   chunk). Its entry count (0: no such entry), its first position in *first; an fs error (< 0) */
int pg_chunk_of(struct pager *p, uint32_t hash, struct pg_slot *out, uint32_t *first, struct fs_dir *d,
                struct fs_entry *e);
/* The chunk next to a known entry, for a reader that moves a screen at a time (the browser): going down the per_page
   entries after key k (the entry at position kpos), going up the per_page before it; one pass, no counts needed.
   Its entry count, its first position in *first; an fs error (< 0) */
int pg_chunk_near(struct pager *p, const struct pg_key *k, uint32_t kpos, int down, struct pg_slot *out,
                  uint32_t *first, struct fs_dir *d, struct fs_entry *e);
/* the hash a slot's key carries (FNV-1a of the name in capitals; = player_name_hash, br_name_hash) */
uint32_t pg_name_hash(const char *name);
/* not to be shown nor taken for music: names with a dot in front, what is marked as hidden or as the system's, and at the
   top of a volume the folders a computer makes for itself and the firmware's own (FS_HOME) */
int pg_hidden(const struct fs_entry *e, int top);
int pg_is(const char *name, const char *is);     /* the same name, without case (ASCII) */

#endif
