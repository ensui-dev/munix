/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * A song in the music library's index, and its place in the lists (MUNIX specs library.md § Track record, § Order of the
 * lists). The names' numbers here are the final ones (munix/names.h): a smaller number is an earlier name, LR_NONE (no
 * such tag) comes last. So the orders need no text but the file's name. Portable C (host-tested:
 * tools/tests/test_librec_host.py).
 */
#ifndef MUNIX_LIBREC_H
#define MUNIX_LIBREC_H

#include <stdint.h>

#define LR_NONE 0xFFFFu
#define LR_TITLE_MAX 0x3FFFFFu          /* the title's place, in units of 4 bytes: 16 MB of texts */
#define LR_KEY 16u

struct lib_rec {                        /* as stored: 32 bytes, little-endian */
    uint32_t name, size, time;          /* pg_name_hash; bytes; as the volume has it, but bits 0-4 (its seconds) are the
                                           sound (lr_sound) */
    uint32_t cluster;                   /* bits 0-29 the first cluster, 30-31 bits 20-21 of the title's place */
    uint16_t folder, artist, album, genre;               /* numbers of the folder and of the names' entries */
    uint32_t where;                     /* bits 0-19 of the title's place, 20-23 the format, 24-31 year - 1900 (0: unknown) */
    uint16_t pos;                       /* bits 0-9 track, 10-14 disc, 15 the file lies in one piece (exFAT's mark) */
    uint16_t len_s;                     /* 0: unknown */
};

struct lib_song {                       /* the same in the clear */
    uint32_t title, cluster;            /* its place, in units of 4 bytes; the file's first cluster */
    uint16_t year, track;               /* 0: unknown */
    uint8_t disc, format, contiguous;
};
/* what doesn't fit counts as unknown: a year outside 1901-2154, a track above 1,023, a disc above 31. 0 = ok, -1: the
   title's place, the cluster or the format doesn't fit */
int lr_pack(struct lib_rec *r, const struct lib_song *s);
static inline uint32_t lr_title(const struct lib_rec *r) { return (r->where & 0xFFFFFu) | r->cluster >> 30 << 20; }
void lr_unpack(const struct lib_rec *r, struct lib_song *s);

/* sampling rate and channels in 5 bits, and back: rate 0 unknown, 1 one without a number here; ch 2: one or two, 3: more */
#define LR_SOUND 31u
unsigned lr_sound(uint32_t rate, unsigned ch);
void lr_sound_of(unsigned sound, uint32_t *rate, unsigned *ch);

struct lr_place {                       /* what a song's place in the lists depends on */
    uint16_t artist, album, genre;      /* final numbers; artist: the album artist, else the artist */
    uint16_t album_year;                /* the album's, not the song's: an album stays together */
    uint16_t disc, track;               /* 0: unknown (no disc counts as disc 1, no track comes behind the others) */
    const uint8_t *file;                /* col_key of the file's name, for songs that are equal so far */
};
enum { LR_ARTISTS = 0, LR_ALBUMS, LR_GENRES };
/* the key for extsort whose order is the list's:
   LR_ARTISTS  artist; album by year (none: last), then name; disc, track; file
   LR_ALBUMS   album; disc, track; file
   LR_GENRES   genre; then as LR_ARTISTS */
void lr_key(const struct lr_place *p, unsigned order, uint8_t key[LR_KEY]);

/* strlen: the firmware has none (and -fno-builtin keeps the compiler from making a call to it out of the loop) */
static inline uint32_t lr_strlen(const char *s) { const char *p = s; while (*p) p++; return (uint32_t)(p - s); }

#endif
