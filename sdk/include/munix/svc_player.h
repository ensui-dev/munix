/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * The player service for apps (since app ABI 1.3, permission MAPP_P_PLAYER, capability APP_CAP_PLAYER; specs services.md
 * § 5). Commands are one call each; everything the player shows is on its status page, read without a call
 * (app_page_read). APP_EV_PLAYER is set on a change of the track, state, tags, volume or DSP chain, not of the
 * position: a UI reads the position when it redraws its progress.
 */
#ifndef MUNIX_SVC_PLAYER_H
#define MUNIX_SVC_PLAYER_H

#include <stdint.h>
#include "munix/app.h"

enum {
    PL_STATUS = 1,      /* -> w1 = status page, w2 = its size, w3 = PL_STATUS_VERSION */
    PL_CMD = 2,         /* w1 = PL_C_*, w2 = argument */
    PL_OPEN = 3,        /* w1 = name hash of a file in the caller's browser folder (0: its first file) */
    PL_DSP_INFO = 4,    /* w1 = stage index -> w1 = FourCC (0: past the last), w2 = parameter size, w3 = PL_DSP_ON */
    PL_DSP_SET = 5,     /* w1 = FourCC, w2 = parameters, w3 = length (0 = off); SYS_ENOSYS: not in this image */
    /* where the open track is (2026-12-27): w1 = uint32_t[PL_PATH_MAX] -> w1 = the folder's levels below the root
       (0: the root), w2 = its volume (BRS_ROOT's numbering); the array has each level's name hash, from the root on,
       as struct brs_item gives them. SYS_ESTATE: no track; SYS_ENOSYS: not in this image */
    PL_WHERE = 6,
};
#define PL_PATH_MAX 8u                  /* the browser goes no deeper */
/* PL_CMD (as the player's own commands) */
enum { PL_C_NEXT = 1, PL_C_PREV, PL_C_SEEK, PL_C_PAUSE, PL_C_REPEAT, PL_C_MUTE, PL_C_VOLUME };
/* PL_C_REPEAT and struct pl_status repeat: what follows a song by itself. The argument: 0 = the next choice in the order off,
   list, song; 1 + PL_REPEAT_* = that one. An older player knows two: any argument switches between LIST and SONG */
enum { PL_REPEAT_LIST = 0,      /* the next song, after the last one the first */
       PL_REPEAT_SONG = 1,      /* the song again */
       PL_REPEAT_OFF = 2 };     /* the next song; after the last one the player stands at the first, paused */
#define PL_DSP_ON 1u
#define PL_DSP_MAX 128u                 /* the longest parameter block PL_DSP_SET takes */
/* "PEQB": the EQ stage (coreb/dsp/peq). Its parameters are the EQ settings key's bytes (munix/svc_settings.h
   SETK_EQ), little-endian: u8 on, u8 bands (0-10), i16 preamp (0.1 dB, -240..0), then per band u8 type (0 peak,
   1 low shelf, 2 high shelf), u32 frequency (Hz, 20..24000), i16 gain (0.1 dB, -120..120), u16 Q x 100 (10..2000).
   on = 0 or no bands with a 0 dB preamp: off, bit-perfect. */
#define PL_DSP_EQ 0x42514550u

/* PL_ST_FAILED: the player could not start (struct pl_status fail says why) and plays nothing until a restart */
enum { PL_ST_STOPPED = 0, PL_ST_PLAYING, PL_ST_PAUSED, PL_ST_CARD_OUT, PL_ST_FAILED };
enum { PL_FAIL_NONE = 0, PL_FAIL_COREB, PL_FAIL_NO_VOLUME };   /* COREB: core B, the module store or no module left */
/* struct pl_status open_fail: why the last folder asked for did not open, until the next one opens or the card goes.
   Without it a folder that can't be read looks like one without music: PL_ST_STOPPED, 0 tracks */
enum { PL_OPEN_OK = 0, PL_OPEN_VOLUME,  /* its volume can't be read */
       PL_OPEN_FOLDER };                /* the folder can't be read */
/* struct pl_status dsp_off: why the EQ runs fewer bands than chosen for the file playing, or none */
enum { PL_DSPOFF_NONE = 0,              /* the chosen bands run (or none are chosen) */
       PL_DSPOFF_FORMAT,                /* this format leaves core B no time for them (today DSD128, and stereo FLAC with more
                                           than 16 bits above 96 kHz while HIFIACC is off or failed) */
       PL_DSPOFF_BUDGET,                /* some left out for time (a costlier decoder, today Opus; a high rate) */
       PL_DSPOFF_MISSING };             /* core B's half couldn't be loaded: none runs, whatever is chosen */
/* The volume is a level, 0 to 100: 0 is silent, 1 to 100 are -80 to -1 dB in steps the DAC has exactly: 1 dB up to
   level 41 (-40 dB), 0.5 dB up to 81 (-20 dB), 1 dB above. The user sets the highest level the wheel reaches (the
   limit, munix/svc_settings.h SETK_VOL_LIMIT). pl_vol_hdb: a level's attenuation in half dB, the DAC's own unit */
#define PL_VOL_MAX       100u
#define PL_VOL_LIMIT_DEF 81u
#define PL_VOL_SILENT    0xFFu
static inline uint32_t pl_vol_hdb(uint32_t level)
{
    if (!level) return PL_VOL_SILENT;
    if (level > PL_VOL_MAX) level = PL_VOL_MAX;
    return level <= 41u ? 2u * (81u - level) : level <= 81u ? 121u - level : 2u * (101u - level);
}
#define PL_STATUS_VERSION 1u
/* fav: the song at c_track is a favourite; a change to the list isn't written yet; changes won't survive switching off;
   not known yet (svc_browser.h BRS_FAV looks it up); an image without favourites: always PL_FAV_UNKNOWN */
enum { PL_FAV_YES = 1, PL_FAV_WAITS = 2, PL_FAV_UNKEPT = 4, PL_FAV_UNKNOWN = 8 };
struct pl_status {
    volatile uint32_t seq;              /* odd while the player writes the page */
    uint16_t size, version;
    /* change counters: a UI redraws the parts whose counter moved */
    uint16_t c_track, c_state, c_tags, c_vol, c_dsp, c_err;
    uint8_t state, repeat, muted, vol_db;   /* vol_db: attenuation, whole dB (vol_hdb is exact) */
    uint16_t track, tracks;             /* the track's index in its folder, the folder's playable files */
    uint32_t pos_ms, len_ms;            /* the position (every 100 ms at most) and the length (0: unknown) */
    uint32_t fmt, rate;                 /* FourCC of the format, the rate in Hz */
    uint8_t bits, channels, dsp_on, fail;  /* fail: PL_FAIL_*, with PL_ST_FAILED */
    char title[32], artist[32], album[32];   /* UTF-8 from the tags, cut at a character; empty: none */
    char file[40];                      /* the file's name */
    char folder[48];                    /* the folder's name, cut at a character; empty at a volume's top */
    uint32_t underruns, skipped;        /* for a diagnostics screen: underruns since boot; skipped since the last folder or
                                           list was opened */
    uint8_t dsp_off, card_swaps;        /* PL_DSPOFF_*; c_dsp moves with it and with dsp_on (size tells a reader) */
                                        /* card_swaps: a counter, +1 each time the card went (c_state moves with it):
                                           it may be back before the page shows PL_ST_CARD_OUT (M-057) */
    uint8_t open_fail, pad2;            /* PL_OPEN_*; c_err moves with it. Always 0 from a player older than it */
    uint32_t folder_id;                 /* which folder it is, as svc_browser.h's BRS_ID and folder rows give it (0:
                                           none); c_track moves with it (since 2026-12-26: size tells a reader) */
    /* c_vol moves with each of these (since 2026-12-27: size tells a reader) */
    uint8_t vol_level, vol_hdb, vol_limit;  /* the level, pl_vol_hdb of it, the highest level allowed */
    uint8_t vol_refused;                /* a counter: +1 for each step up that the limit refused */
    /* favourites (since 2026-12-27: size tells a reader); c_fav moves with fav and with each change to the list */
    uint8_t fav, c_fav, pad3[2];        /* fav: PL_FAV_* */
    uint32_t file_hash;                 /* of the file's whole name, as struct brs_item hash gives it (0: no song) */
    /* the song that follows by itself (since 2026-12-28: size tells a reader); c_next moves with it */
    uint16_t c_next;
    uint8_t place_soon, pad4;           /* 1: track and tracks are the folder's and will be replaced by those of the list
                                           the song belongs to, in a moment; 3 s at most, after a start only. Better show
                                           no place meanwhile. c_track moves with it. Always 0 from an older player */
    char next[32];                      /* its title, without one its file's name; cut at a character. Empty: none, or not
                                           known yet (a song just begun, the edge of the loaded part of a large folder) */
};

_Static_assert(sizeof(struct pl_status) == 296, "the player's page, as apps read it");
#if !defined(__wasm__)
static inline const volatile struct pl_status *pl_status_page(void)
{
    sys_msg m = { { PL_STATUS, 0, 0, 0, 0, 0 } };
    if (app_req(APP_CAP_PLAYER, &m) != APP_OK || m.w[3] != PL_STATUS_VERSION)
        return 0;
    return (const volatile struct pl_status *)(uintptr_t)m.w[1];
}
static inline int32_t pl_cmd(uint32_t cmd, int32_t arg)
{
    sys_msg m = { { PL_CMD, cmd, (uint32_t)arg, 0, 0, 0 } };
    return app_req(APP_CAP_PLAYER, &m);
}
static inline int32_t pl_open(uint32_t name_hash)
{
    sys_msg m = { { PL_OPEN, name_hash, 0, 0, 0, 0 } };
    return app_req(APP_CAP_PLAYER, &m);
}
static inline int32_t pl_where(uint32_t path[PL_PATH_MAX], uint32_t *volume)   /* the levels, or < 0 */
{
    sys_msg m = { { PL_WHERE, (uint32_t)(uintptr_t)path, 0, 0, 0, 0 } };
    int32_t r = app_req(APP_CAP_PLAYER, &m);
    if (r != APP_OK) return r;
    *volume = m.w[2];
    return (int32_t)m.w[1];
}
static inline int32_t pl_dsp_set(uint32_t id, const void *params, uint32_t len)
{
    sys_msg m = { { PL_DSP_SET, id, (uint32_t)(uintptr_t)params, len, 0, 0 } };
    return app_req(APP_CAP_PLAYER, &m);
}
#endif
#endif
