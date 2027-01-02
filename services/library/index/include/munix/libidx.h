/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * What is in the music library's index (MUNIX specs library.md § The index): the parts of a copy (munix/idxfile.h) and
 * their entries, little-endian. Songs are numbered folder by folder as the walk finds them; artists, albums and genres
 * in the order of their names. Songs without such a tag count as one more name after the last ("unknown"). Songs and rows
 * have numbers up to LI_FIRST_MAX; folders and each kind of name 16 bits, of which 0xFFFF is LR_NONE: names above that
 * count as unknown, folders above that are left out.
 */
#ifndef MUNIX_LIBIDX_H
#define MUNIX_LIBIDX_H

#include <stdint.h>
#include "munix/librec.h"

enum {
    LI_FOLDERS = 0,     /* struct li_folder; a folder comes before those in it */
    LI_SONGS,           /* struct lib_rec: artist, album, genre are the names' numbers or LR_NONE */
    LI_TEXTS,           /* titles and names, each ended by a zero, at multiples of 4 */
    LI_ARTISTS,         /* struct li_name; for each kind of name: all in order, then "unknown", then an end mark */
    LI_ALBUMS,
    LI_GENRES,
    LI_BY_TITLE,        /* uint32_t: the songs' numbers in the order of the list */
    LI_BY_ARTIST,
    LI_BY_ALBUM,
    LI_BY_GENRE,
    LI_SHOWN,           /* uint16_t: the artists that have songs of their own in LI_BY_ARTIST (the number of artists:
                           unknown); others only sing on somebody's album */
    LI_ART_ALBUMS,      /* struct li_run: LI_BY_ARTIST album by album */
    LI_GEN_ALBUMS,      /* struct li_run: LI_BY_GENRE likewise */
    LI_LETTERS,         /* uint32_t[4][COL_LETTERS]: the first row at a letter or after it; title, artist (rows of
                           LI_SHOWN), album, genre */
    LI_BY_NAME,         /* struct li_named: the songs by their file names' hashes, equal ones by number */
    LI_LISTS,           /* struct li_list: the playlists by name. This and the next: only from a builder with playlists */
    LI_LIST_SONGS,      /* uint32_t: their songs' numbers, list by list */
    LI_PARTS,
    LI_NAMES = LI_PARTS,        /* the three kinds of names as the builder first wrote them, without `first`: not for reading */
    LI_ALL = LI_NAMES + 3
};

struct li_folder {                      /* 32 bytes */
    uint32_t id[2];                     /* munix/libid.h, low word first */
    uint32_t sig[2];                    /* of its entries' names, sizes, times and places */
    uint32_t name, cluster;             /* pg_name_hash; 0: the top folder */
    uint32_t run;                       /* bits 0-19 sectors, of a folder in one piece without a chain (exFAT), else 0;
                                           20-24 how deep it lies, 0 the top folder; 25 LI_HAS_LISTS; 26-31 bits 16-21 of its first song */
    uint16_t parent, first;             /* number (the top folder: its own); its first song: to the next folder's */
};
#define LI_DEPTH 32u                    /* folders deeper than this are left out */
#define LI_HAS_LISTS (1u << 25)         /* there are playlists in it */
#define LI_FIRST_MAX 0x3FFFFFu
static inline uint32_t li_sectors(const struct li_folder *f) { return f->run & 0xFFFFFu; }
static inline uint32_t li_depth(const struct li_folder *f) { return f->run >> 20 & 31u; }
static inline uint32_t li_first(const struct li_folder *f) { return f->first | f->run >> 26 << 16; }

struct li_name {                        /* 32 bytes */
    uint32_t id[2];                     /* nm_hash of the name; an album's: also of its album artist or folder */
    uint32_t text;                      /* bits 0-21 place in LI_TEXTS / 4, 22-29 an album's year - 1900 (0: unknown),
                                           an artist's letter; LI_TAGGED */
    uint32_t first;                     /* its first row in the order of its kind: up to the next name's */
    uint32_t link;                      /* artist, genre: its first in LI_ART_ALBUMS, LI_GEN_ALBUMS, up to the next
                                           name's. Album: its artist, or LR_NONE */
    uint32_t zero[3];
};
#define LI_READING 1                    /* in LI_TEXTS, the first byte of a text that is the reading of the one in front of it: where
                                           names are put in order and looked for, never shown */
#define LI_YEAR   22u                   /* and the letter: from this bit on */
#define LI_TAGGED 0x40000000u           /* the album's artist comes from an album artist tag */

struct li_list {                        /* 128 bytes */
    uint32_t id[2];                     /* munix/libid.h, as a song's */
    uint32_t first, n;                  /* its rows in LI_LIST_SONGS */
    uint32_t missing;                   /* entries that name no song of this volume */
    char name[64];                      /* the file's, without its extension */
    uint32_t zero[11];
};
#define LI_LISTS_MAX 256u               /* more are left out */

struct li_named { uint32_t name, num; };        /* pg_name_hash of the file's name; the song */
struct li_run { uint16_t artist, album; uint32_t first; };      /* LR_NONE: unknown; first: its first row */

struct li_meta {                        /* in the header (IX_META bytes) */
    uint32_t serial, sectors;           /* the volume's */
    uint32_t folders, songs, artists, albums, genres;           /* names without "unknown" */
    uint32_t shown, art_albums, gen_albums;     /* entries of these parts */
    uint32_t left_out;                  /* songs there was no room for */
    uint32_t various;                   /* the number of the artist "Various artists" */
    uint32_t bad_folders, left_folders; /* couldn't be read (to the end); too deep or too many */
    uint32_t lists, left_lists;         /* playlists; those there was no room for, or that can't be read */
    uint32_t zero[16];
};
_Static_assert(sizeof(struct li_folder) == 32 && sizeof(struct li_name) == 32 && sizeof(struct li_run) == 8 &&
               sizeof(struct li_meta) == 128 && sizeof(struct li_list) == 128, "as stored");

#endif
