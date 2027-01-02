/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The music library for apps: DRAFT 4 (2026-12-28), served by services/appsrv/library; the favourites and the playlists
 * where a firmware has those parts (else SYS_EINVAL, and none in the counts). Lists by artist, album, genre and title,
 * the favourites and the playlists of a volume. What the library holds and what it is doing is on its status page, read
 * without a call (app_page_read); a list's rows are copied a page at a time.
 * Not part of app ABI 1.3: numbers and structs may still change while it is a draft; only one app uses it.
 *
 * LIB_PLAY goes to the player (APP_CAP_PLAYER), all others to the folder browser's service (APP_CAP_MUSIC). No
 * session: a request names its list whole. An image without a library answers SYS_EINVAL to LIB_STATUS.
 * Permissions: MAPP_P_MUSIC to ask and read; LIB_FAV with add or remove and LIB_UPDATE need MAPP_P_PLAYER too, as
 * LIB_PLAY does.
 *
 * APP_EV_LIBRARY is set when lib_status.c_state moves. The progress of a reading (`read`, `to_read`) moves without an
 * event: while a volume is LIB_ST_FIRST or `busy`, a UI that shows it reads the page every 0.5 s, screen on only.
 *
 * Numbers and rows hold for one state of the library only. A list carries the counter (`gen`) of the state it was
 * read in, and a request with an older one answers SYS_ESTATE: read the counter again, find the row by its identity
 * (LIB_FIND), go on. Identities stay the same over updates, restarts and card swaps.
 */
#ifndef MUNIX_SVC_LIBRARY_H
#define MUNIX_SVC_LIBRARY_H

#include <stdint.h>
#include "munix/app.h"

#ifndef APP_EV_LIBRARY
#define APP_EV_LIBRARY 0x10u            /* (goes to munix/app.h with the service) */
#endif

enum {
    LIB_STATUS = 48,    /* -> w1 = status page, w2 = its size, w3 = LIB_STATUS_VERSION */
    /* w1 = struct lib_list, w2 = the first row, w3 = struct lib_row[], w4 = its size in bytes (LIB_ROWS rows at most)
       -> w1 = rows copied (fewer at the list's end), w2 = the list's length */
    LIB_LIST = 49,
    /* w1 = struct lib_list, w2 = the identity (uint32_t[2]), w3 = the row it last had (a hint: right, it costs
       nothing) -> w1 = its row, or LIB_NOROW */
    LIB_FIND = 50,
    /* w1 = struct lib_list, w2 = uint32_t[LIB_LETTERS_N], w3 = its size -> w1 = LIB_LETTERS_N, or 0: this list isn't
       sorted by name. Entry i is the first row at letter i or after it: a letter without rows has the next one's row
       (the list's length after the last), so the letter of a row is the last i whose entry is not above it */
    LIB_LETTERS = 51,
    /* w1 = struct lib_list, w2 = row, w3 = the low word of the identity the caller saw there: the list plays from that
       row on, to its end (repeat and shuffle as set). Lists of songs only, else SYS_EINVAL, as for a song that can't be
       played (LIB_F_CANT); another song in that row by now: SYS_ESTATE, nothing changes */
    LIB_PLAY = 52,
    /* as LIB_PLAY's w1 to w3, w4 = 0 ask, 1 add, 2 remove -> as BRS_FAV: w1 = it is a favourite now, w2 = 0 no problem,
       1 full, 2 busy, 3 can't be read now, 4 done, but not kept after switching off */
    LIB_FAV = 53,
    /* w1 = volume: reads every file's tags again. The old lists stay in use until the new ones are complete */
    LIB_UPDATE = 54,
    /* w1 = struct lib_search, w2 = struct lib_row[], w3 = its size in bytes (LIB_ROWS rows at most) -> w1 = rows copied, w2
       = `at` for the next request, LIB_NOROW: that was all. A request looks through a part of the library only, so it can
       come back with few rows or none and still have more: go on until there are enough, or the text has changed. Hits
       come in the order in which the songs were read, folder by folder; a song's own title, artists and albums, not
       genres. An image without search answers SYS_EINVAL */
    LIB_SEARCH = 55,
};
#define LIB_ROWS      12u
#define LIB_NOROW     0xFFFFFFFFu
#define LIB_LETTERS_N 38u               /* # (digits, signs), A to Z, the ten kana rows, everything else */

/* the lists. a, b: numbers (lib_row.num) of the rows they were opened from, else 0 */
enum {
    LIB_L_FAVS = 1,     /* favourites of every volume that is there, the newest first; volume = 0 */
    LIB_L_ARTISTS,      /* sorted by name, as the next four */
    LIB_L_ALBUMS,
    LIB_L_SONGS,
    LIB_L_GENRES,
    LIB_L_PLAYLISTS,
    LIB_L_ARTIST_ALBUMS,    /* a = artist: by year, then name */
    LIB_L_ARTIST_SONGS,     /* a = artist: all songs, album by album in that order */
    LIB_L_ALBUM_SONGS,      /* a = album: by disc and number; always the whole album, whatever it was opened from. A row
                               LIB_F_UNKNOWN in an artist's albums: that artist's songs without an album */
    LIB_L_GENRE_ARTISTS,    /* a = genre: by name */
    LIB_L_GENRE_SONGS,      /* a = genre: artist by artist */
    LIB_L_GENRE_ALBUMS,     /* a = genre, b = artist: the albums with a song of that genre, by year */
    LIB_L_PLAYLIST_SONGS,   /* a = playlist: in its own order */
};
struct lib_list {
    uint8_t list, volume;               /* LIB_L_*; 0 the microSD, 1 the internal volume (as BRS_ROOT) */
    uint16_t gen;                       /* lib_vol.c_lists of that volume; LIB_L_FAVS: lib_status.c_favs */
    uint32_t a, b;
};

enum { LIB_R_SONG = 0, LIB_R_ARTIST, LIB_R_ALBUM, LIB_R_GENRE, LIB_R_PLAYLIST };
#define LIB_F_FAV      0x01u            /* a song that is a favourite */
#define LIB_F_PLAYING  0x02u            /* the song playing, in any list of songs (read again when pl_status
                                           c_track moves) */
#define LIB_F_MISSING  0x04u            /* a favourite whose file isn't found: it can be removed, not played */
#define LIB_F_UNKNOWN  0x08u            /* the row of songs without this tag, always last: `text` is empty, the UI has
                                           the word for it */
#define LIB_F_VARIOUS  0x10u            /* the artist "Various artists" that the library made up: likewise */
#define LIB_F_CANT     0x20u            /* a song that can't be played, `why` says why: it is listed and counted; a list that
                                           plays goes past it, LIB_PLAY from it is SYS_EINVAL. Worked out when the row is
                                           read, by the decoders and rates of the firmware that runs: the index only says
                                           what the file is */
enum {                                  /* lib_row.why. More may follow: a number an app doesn't know is "can't be played" */
    LIB_N_FORMAT = 1,                   /* a format the player has no decoder for */
    LIB_N_SOUND,                        /* a sampling rate or a number of channels that it can't play */
};
/* what to look for; and, to show first what people mean as a rule: only names with a word that begins with the text (in the name or
   in its reading), or only the others that have it. Both or neither: all. A player from before these two takes no notice of
   them and gives all each time: an app on a card that asks for one and then the other finds every name twice there */
enum { LIB_S_SONGS = 1, LIB_S_ARTISTS = 2, LIB_S_ALBUMS = 4, LIB_S_BEGINS = 8, LIB_S_WITHIN = 16 };
struct lib_search {                     /* 40 bytes */
    char text[32];                      /* UTF-8, ended by a zero: found anywhere in a name. Letters, digits, kana and other
                                           scripts count, 24 at most; case, accents, spaces and signs don't ("qxzv" is
                                           QX/ZV), and kana are alike with and without marks, small, and in both kinds.
                                           Signs alone are looked for as they are */
    uint32_t at;                        /* 0: from the start */
    uint16_t gen;                       /* lib_vol.c_lists; another by now: SYS_ESTATE, begin again */
    uint8_t volume, kinds;              /* as lib_list; LIB_S_* */
};
struct lib_row {                        /* 124 bytes */
    uint32_t id[2];                     /* the identity, low word first */
    uint32_t num;                       /* for lib_list.a and .b */
    uint32_t songs;                     /* songs in it (not a song: 0) */
    uint16_t len_s;                     /* a song's length in seconds, 0 unknown */
    uint16_t year;                      /* a song's or an album's, 0 unknown */
    uint16_t track;                     /* a song's number on its disc, 0 unknown */
    uint8_t disc, kind, flags, volume;  /* 0 unknown; LIB_R_*; LIB_F_*; where the file is */
    uint8_t why, pad;                   /* LIB_N_*, with LIB_F_CANT */
    char text[64];                      /* UTF-8, a longer one cut at a character and ended with "..." as one
                                           character (U+2026), inside the size: title or name; a song without a title: its file's
                                           name without the extension */
    char text2[32];                     /* a song's artist, an album's artist, cut likewise; empty: none */
};

enum {
    LIB_ST_NONE = 0,    /* the volume isn't there. `on_card` 1: a card is in all the same, and `problem` says what is the
                           matter with it, LIB_P_NONE while that isn't sure yet (2 s) */
    LIB_ST_USB,         /* a computer has it */
    LIB_ST_OPENING,     /* its index is being looked for: under 0.2 s as a rule [est], show nothing yet */
    LIB_ST_FIRST,       /* no lists yet: songs are being read for the first time (`read` of `to_read`) */
    LIB_ST_READY,       /* the lists can be used; `busy`: changes are being looked for or read */
    LIB_ST_EMPTY,       /* read to the end, no music */
    LIB_ST_FAILED,      /* no lists, `problem` says why. The folder browser works all the same */
};
enum {
    LIB_P_NONE = 0,
    LIB_P_ROOM,         /* not enough free space: `need_mb` */
    LIB_P_PIECES,       /* enough, but not in one piece */
    LIB_P_READONLY,     /* can't be written to */
    LIB_P_EJECT,        /* pulled out of a computer without ejecting: eject or repair it there */
    LIB_P_WRITE,        /* failed while the index was written */
    LIB_P_LEFT_OUT,     /* more songs than fit: `left_out` of them are only in their folders */
    LIB_P_FOLDER,       /* the index's folder has no free entry */
    LIB_P_HOME,         /* the player's internal storage, where the lists are kept, can't be used */
    LIB_P_DAMAGED,      /* the folders where the lists are kept are damaged: a computer can repair them */
    LIB_P_READ,         /* the card can't be read (`on_card` is always 1) */
    LIB_P_SILENT,       /* only with LIB_ST_NONE, like the next: a card is in, but it doesn't answer */
    LIB_P_UNKNOWN,      /* it answers, but there is no file system on it that the player knows: damaged, or made for another
                           device. Nothing on it was changed */
};
enum { LIB_FP_NONE = 0, LIB_FP_FULL, LIB_FP_NOT_KEPT };    /* LIB_FP_NOT_KEPT stays until the change is kept */
/* lib_vol.busy, with LIB_ST_FIRST, LIB_ST_READY or LIB_ST_EMPTY */
enum {
    LIB_B_NO = 0,
    LIB_B_WORKING,      /* songs are being looked for or read */
    LIB_B_PAUSE,        /* waiting for the music to pause or stop: writing to the card could make gaps in it. `read`
                           stands still meanwhile */
    LIB_B_CABLE,        /* a computer is connected: goes on by itself once the cable is out */
};
struct lib_vol {                        /* 36 bytes */
    uint16_t c_lists;                   /* moves when the lists change: at an update's end, with a card swap */
    uint8_t state, problem;             /* LIB_ST_*, LIB_P_*; a problem can come with LIB_ST_READY (old lists) */
    uint8_t busy, on_card;              /* LIB_B_*; 1: `problem` is about the card, 0: about the player's own storage */
    uint32_t read, to_read;             /* songs read, songs to read; the same: the lists are being sorted. to_read 0: the
                                           folders are looked through, and `read` songs were found so far (always 0 from an
                                           older library); then it begins again at 0 */
    uint32_t songs, left_out;
    uint16_t artists, albums, genres, playlists;
    uint16_t need_mb;                   /* LIB_P_ROOM, LIB_P_PIECES: the size of the index's file */
    uint16_t bad_folders;               /* folders that couldn't be read, or not to their end: songs in them may be missing.
                                           Tried again at each start */
};
#define LIB_STATUS_VERSION 2u
struct lib_status {                     /* 88 bytes */
    volatile uint32_t seq;              /* odd while the page is written */
    uint16_t size, version;
    uint16_t c_state;                   /* moves with everything below but `read` and `to_read` */
    uint16_t c_favs;                    /* moves with every change of the favourites' list; 0: the list isn't served
                                        (never 0 once it is) */
    uint16_t favs;                      /* favourites whose volume is there */
    uint8_t fav_problem, pad;           /* LIB_FP_* */
    struct lib_vol vol[2];
};
_Static_assert(sizeof(struct lib_list) == 12 && sizeof(struct lib_row) == 124 && sizeof(struct lib_vol) == 36 && sizeof(struct lib_search) == 40 &&
               sizeof(struct lib_status) == 88, "the library's structs, as apps read them");

#if !defined(__wasm__)
static inline const volatile struct lib_status *lib_status_page(void)
{
    sys_msg m = { { LIB_STATUS, 0, 0, 0, 0, 0 } };
    if (app_req(APP_CAP_MUSIC, &m) != APP_OK || m.w[3] != LIB_STATUS_VERSION) return 0;
    return (const volatile struct lib_status *)(uintptr_t)m.w[1];
}
/* the rows first..first+n-1 into r; returns how many, or < 0; *len = the list's length */
static inline int32_t lib_rows(const struct lib_list *l, uint32_t first, uint32_t n, struct lib_row *r, uint32_t *len)
{
    sys_msg m = { { LIB_LIST, (uint32_t)(uintptr_t)l, first, (uint32_t)(uintptr_t)r, n * (uint32_t)sizeof *r, 0 } };
    int32_t e = app_req(APP_CAP_MUSIC, &m);
    if (e != APP_OK) return e;
    *len = m.w[2];
    return (int32_t)m.w[1];
}
static inline int32_t lib_find(const struct lib_list *l, const uint32_t id[2], uint32_t hint, uint32_t *row)
{
    sys_msg m = { { LIB_FIND, (uint32_t)(uintptr_t)l, (uint32_t)(uintptr_t)id, hint, 0, 0 } };
    int32_t e = app_req(APP_CAP_MUSIC, &m);
    if (e == APP_OK) *row = m.w[1];
    return e;
}
/* the next hits from s->at on into r, n at most; *next: where to go on, LIB_NOROW at the end. How many, or < 0 */
static inline int32_t lib_search_rows(const struct lib_search *s, uint32_t n, struct lib_row *r, uint32_t *next)
{
    sys_msg m = { { LIB_SEARCH, (uint32_t)(uintptr_t)s, (uint32_t)(uintptr_t)r, n * (uint32_t)sizeof *r, 0, 0 } };
    int32_t e = app_req(APP_CAP_MUSIC, &m);
    if (e != APP_OK) return e;
    *next = m.w[2];
    return (int32_t)m.w[1];
}
/* LIB_LETTERS_N, 0 = not sorted by name, < 0 = error */
static inline int32_t lib_letters(const struct lib_list *l, uint32_t first[LIB_LETTERS_N])
{
    sys_msg m = { { LIB_LETTERS, (uint32_t)(uintptr_t)l, (uint32_t)(uintptr_t)first, 4u * LIB_LETTERS_N, 0, 0 } };
    int32_t e = app_req(APP_CAP_MUSIC, &m);
    return e != APP_OK ? e : (int32_t)m.w[1];
}
static inline int32_t lib_play(const struct lib_list *l, uint32_t row, const struct lib_row *seen)
{
    sys_msg m = { { LIB_PLAY, (uint32_t)(uintptr_t)l, row, seen->id[0], 0, 0 } };
    return app_req(APP_CAP_PLAYER, &m);
}
/* op: 0 ask, 1 add, 2 remove; 1 = a favourite now, 0 = none, < 0 = error; *problem as LIB_FAV's w2 */
static inline int32_t lib_fav(const struct lib_list *l, uint32_t row, const struct lib_row *seen, uint32_t op,
                              uint32_t *problem)
{
    sys_msg m = { { LIB_FAV, (uint32_t)(uintptr_t)l, row, seen->id[0], op, 0 } };
    int32_t e = app_req(APP_CAP_MUSIC, &m);
    if (e != APP_OK) return e;
    *problem = m.w[2];
    return (int32_t)m.w[1];
}
static inline int32_t lib_update(uint32_t volume)
{
    sys_msg m = { { LIB_UPDATE, volume, 0, 0, 0, 0 } };
    return app_req(APP_CAP_MUSIC, &m);
}
#endif
#endif
