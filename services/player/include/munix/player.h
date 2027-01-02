/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Player service (M8b engine as a service; M10b part 2; specs architecture.md § 3.4, § 7.1-7.2): plays the audio
 * files of one folder on a FAT32 / exFAT volume, decoded on core B by the codec modules, through the CS43198 on
 * I2S1 with DMAC1. Gapless joins (same rate), re-clock at a rate change, pause on the exact frame, skip, seek.
 *
 * The service runs in its own task (player_task). It owns core B, the mailbox doorbells (IRQ 9, 11), I2C1, I2S1,
 * the DAC and its audio lines, DMAC1 channel 5. Sector reads go through cfg->read, so the image decides how the card
 * is shared; the player mounts its own read-only view of the volume (its own FAT cache).
 *
 * Commands may come from any task (player_cmd: flags the player task picks up within a few ms). Status and
 * counters are plain reads of player_st (no lock: values a page shows, not decisions).
 */
#ifndef MUNIX_PLAYER_H
#define MUNIX_PLAYER_H

#include <stdint.h>
#include "munix/kernel.h"

#define PLAYER_NAMEC  40

/* One track as player_track() copies it out. The player keeps a 16-byte entry per track and the details (rate,
 * frames, tags, picture) of the few in use: for the others those fields read 0 / empty and tags is 0. */
struct player_track {
    char name[PLAYER_NAMEC];                    /* cut at PLAYER_NAMEC - 1 */
    uint32_t hash;                              /* player_name_hash of the full name */
    uint8_t tags;                               /* 1: the details below are known (its tags were read) */
    uint32_t cluster, size, fmt;
    uint8_t contiguous, bad, ch, bits;
    const char *why;                            /* bad: why it is skipped */
    uint32_t rate, frames;                      /* once core B has opened it */
    char title[32], artist[32], album[32];      /* from its tags (UTF-8, cut at a character; empty = none) */
    uint16_t track_no, year;
    uint8_t pic_kind;                           /* its embedded picture (munix/tags.h TAGS_PIC_*, 0 = none): */
    uint32_t pic_off, pic_len;                  /* where it is in the file, for a cover */
};

/* a codec module: embedded (start / end), or start NULL and size bytes read on demand through player_cfg.mod_read;
   size 0: not in this image, its formats can't be played */
struct player_mod { const uint8_t *start, *end; uint32_t size; };

/* A DSP stage on core B (module ABI 1.4; specs services.md § 10): its container and its core-A half, which turns the
 * stage's settings into the parameter block core B runs. The player places the stages at start-up, in this order,
 * and asks for new parameters on every new output rate and after player_dsp_changed(). */
struct player_dsp_env {
    uint32_t fs;                                /* the output rate */
    uint32_t coreb_hz;                          /* core B's clock */
    int heavy;                                  /* 1: core B has no time left beside the decoder (DSD128) */
    uint32_t dsp_permille;                      /* the share of core B the stages may take, chosen by the player from
                                                   the decoder's cost (Opus: less); 0: the stage's own default */
};
struct player_dsp {
    uint32_t id;                                /* its FourCC (= the module's), as apps name it (PL_DSP_*) */
    const uint8_t *start, *end;                 /* the stage's .mmod, or start NULL: read from the store (res) */
    /* the parameter block for env into out (max bytes): its length, or < 0 = leave the stage as it is */
    int (*params)(const struct player_dsp_env *env, void *out, uint32_t max);
    /* the stage's settings from an app (PL_DSP_SET, munix/svc_player.h: in the caller's form, len bytes, len 0 = off):
       0 taken (the stage calls player_dsp_changed), < 0 refused; may be NULL (apps cannot set it) */
    int (*set)(const void *p, uint32_t len);
    uint16_t set_max;                           /* the longest block set takes (PL_DSP_INFO) */
    /* how many of its settings the last params() left out for want of core B's time (0: none); may be NULL. The
       player tells apps why (player_stats.dsp_off) */
    uint32_t (*cut)(void);
    const char *res;                            /* start NULL: the .mmod's name for player_cfg.res_read */
};
/* player_stats.dsp_off: why the stages run less than chosen. The app ABI's PL_DSPOFF_* (munix/svc_player.h) are the
   same numbers, checked where both are seen (the player's app service) */
#define PLAYER_DSPOFF_NONE   0u                 /* all that is chosen runs */
#define PLAYER_DSPOFF_FORMAT 1u                 /* this file's format leaves no time for them (DSD128) */
#define PLAYER_DSPOFF_BUDGET 2u                 /* some left out for time (a costlier decoder: Opus; a high rate) */
#define PLAYER_DSPOFF_MISSING 3u                /* a stage couldn't be loaded, whatever is chosen */
/* for the app servers: stage i's id, its settings' size and whether it runs (PL_DSP_ON); -1 past the last */
int player_dsp_info(unsigned i, uint32_t *id, uint32_t *size, uint32_t *flags);
/* settings for the stage with this id: 0 taken, -1 no such stage (or it takes none), -2 refused */
int player_dsp_set(uint32_t id, const void *p, uint32_t len);

struct pg_key;                                   /* munix/pager.h */
struct fs_extent;                                /* munix/fs.h */
struct fs_vol;
struct deadspot;
#define PLAYER_TRACK_BYTES 16u                   /* one track's entry in player_cfg.tracks */
#define PLAYER_SRC_FIND 0xFFFFFFFFu
struct pg_slot;
struct player_src { uint32_t w[8]; };           /* a list and a song in it, as the image's list_open reads them */
#define PLAYER_CHUNK 128u                        /* the most tracks of a folder held at a time (a chunk) */
struct player_cfg {
    int (*read)(uint32_t lba, uint32_t n, void *dst);   /* card sectors (DMA-capable dst); 0 = ok, blk.h's BLK_ENODATA:
                                                           the card is there but has no data for this place */
    /* the volumes, mounted by the image (fs_mount, or fs_mount_shared when others use them too): 0 the card's, 1 a second
       one or NULL. They must stay where they are */
    struct fs_vol *vol[2];
    struct deadspot *dead;                      /* the card's places that `read` refuses (munix/deadspot.h); NULL: none */
    /* a second volume (volume 1, e.g. the internal user volume; read2 NULL: none): player_open_on plays folders on
       it, the card's swaps then leave playback alone. start_vol: the volume the start-up folder is on. */
    int (*read2)(uint32_t lba, uint32_t n, void *dst);
    unsigned start_vol;
    uint8_t *stage;                             /* sector staging buffer, stage_sect * 512 bytes */
    uint32_t stage_sect;
    const char *folder;                         /* a folder in the root, e.g. "MUSIC"; the root if missing */
    const struct fs_entry *folder_dir;          /* or the folder itself at any depth (cluster != 0; folder = its name
                                                   for the log): a resume point deeper than the root's folders */
    const struct player_mod *mods;              /* up to 6; loaded into the two core-B slots on demand */
    unsigned nmods;
    /* modules not embedded (start NULL): n bytes (a multiple of 512) at offset of module i's container into dst (the
       stage buffer for its header at start-up, else the core-B code slot it goes to: HIGHRAM0); 0 = read */
    int (*mod_read)(void *ctx, unsigned i, uint32_t offset, void *dst, uint32_t n);
    /* a stage not embedded (player_dsp.res): the whole blob of this name into dst, max bytes (a multiple of 512): its
       length, or < 0. Called when core B has started, with an empty code slot (HIGHRAM0) as dst */
    int (*res_read)(void *ctx, const char *name, void *dst, uint32_t max);
    void *mod_ctx;
    const struct player_dsp *const *dsp;        /* DSP stages (up to COREB_DSP_STAGES), run in this order; may be
                                                   NULL: none, the decoded samples go to the output untouched */
    unsigned ndsp;
    uint32_t coreb_hz;                          /* core-B clock to ask for (100 MHz with a 200 MHz system) */
    uint32_t accel_mode;                        /* COREB_ACC_CPU (0) / _HIFI / _VERIFY: FLAC on HIFIACC (design_review A3) */
    int vol_level;                              /* the starting volume, 0..100 (munix/svc_player.h pl_vol_hdb) */
    int vol_limit;                              /* the highest level the wheel reaches, 1..100; 0: the default, 81 */
    uint8_t repeat;                             /* what follows a song at first: PLAYER_REPEAT_*, anything else is LIST */
    void (*log)(const char *line);              /* log lines (may be NULL) */
    void (*phase)(uint32_t p);                  /* breadcrumbs for a reset record (may be NULL) */
    const volatile uint32_t *hushed;            /* goes up after somebody else has switched the amplifier's line off (the
                                                   watchdog's warning): still running, the player switches it on again,
                                                   without a click. NULL: nobody does */
    int resume_paused;                          /* with a resume point: come back paused there (Play starts it) */
    uint32_t resume_hash, resume_frame;         /* start at this track (player_name_hash of its name) and frame
                                                   instead of the first file; 0 = from the start (M11 "reboot to
                                                   music") */
    /* card swaps (may be NULL: the card is never removed): whether a card is in (the player debounces it), and,
       after an insertion, identify it and find the volume and mount it in vol[0] (0 = ready). Removed: playback
       stops where it is (no track is marked bad for the failed reads); back: rescan, and the same file
       resumes at the same frame (playing or paused as before), else the folder starts from its first file.
       card_present may return 2 for a card that never left the slot and answers again: attached at once, without the
       0.5 s an insertion gets to settle; 3 for one that never left either, but has to get that time. */
    int (*card_present)(void);
    int (*card_attach)(void);
    /* 1: other work on the volume is under way that was begun while nothing played (munix/pace.h): a start waits for its
       end, 0.6 s at most. 0: there is no such work */
    int (*busy)(unsigned vol);
    /* 1: at start-up, scan the folder but play nothing (unless a resume point is set), and wait for player_open or
       Play (the UI shell's case); 0: play the folder from its first file (the test images) */
    int start_idle;
    /* the pager's samples for folders larger than 128 tracks (munix/pager.h; NULL: two samples): npage_keys keys and
       npage_keys + 1 counts. A folder of up to PLAYER_MAX_TRACKS plays a chunk of up to 128 at a time; more samples
       make the chunks smaller and a move between them cheaper (about two samples per chunk is best) */
    struct pg_key *page_keys;
    uint16_t *page_counts;
    unsigned npage_keys;
    /* the folder's tables (tracks NULL: the player's own, in its .bss; an image with the option player.own_tables
       off must give them): tracks = ntracks entries of PLAYER_TRACK_BYTES, word-aligned (a chunk holds up to
       PLAYER_CHUNK, so more are never used); names = names_size bytes for their names (at most 65536; PLAYER_CHUNK *
       PLAYER_NAMEC never leaves a name out); runs = nruns_max extents of the track being fed (a file in more pieces
       is TOO FRAGMENTED). Their contents at start are never read (a NOLOAD buffer, a warm reset's leftovers): the
       player reads only entries it has written since. Written by the CPU only, never by DMA. */
    void *tracks;
    unsigned ntracks;
    char *names;
    uint32_t names_size;
    struct fs_extent *runs;
    unsigned nruns_max;
    /* lists of songs from any folders (player_open_list; NULL: folders only). Both are called in the player's task and
       read through the caller's own code; between two reads they call player_turn and give up when it says so.
       list_open: s is what plays from now on; *total = its songs, *row = where to begin: found by the song s names when
       *row is PLAYER_SRC_FIND, else kept inside the list. list_rows: rows first .. first + n - 1 into out, as the
       pager's slots (key.hash = the file's name hash, name = what to show until its tags are read, kind = 1 + its
       format's place in munix/player_fmt's order): how many. < 0: can't be read now */
    int (*list_open)(const struct player_src *s, uint32_t *row, uint32_t *total);
    int (*list_rows)(uint32_t first, unsigned n, struct pg_slot *out);
};

enum player_cmd { PLAYER_NEXT = 1, PLAYER_PREV, PLAYER_SEEK, PLAYER_PAUSE, PLAYER_REPEAT, PLAYER_MUTE, PLAYER_VOLUME,
                  PLAYER_VOL_LIMIT, PLAYER_OFF, PLAYER_OUTPUT };
/* what follows a song by itself: the next one and after the last the first again; the song once more; the next one, and after
   the last nothing: it stands at the first song, paused */
enum { PLAYER_REPEAT_LIST = 0, PLAYER_REPEAT_SONG = 1, PLAYER_REPEAT_OFF = 2 };

/* the task body; arg = const struct player_cfg *, which must outlive it */
void player_task(void *arg);
/* PLAYER_SEEK: arg > 0 forward 10 s, < 0 back; PLAYER_MUTE: arg 0 / 1; PLAYER_VOLUME: arg = wheel detents (+ =
   louder), a step each, two when they come fast (munix/player_vol.h); PLAYER_VOL_LIMIT: arg = the highest level from
   now on (a louder volume comes down to it at once), not for apps: the settings hand it on; the others ignore arg.
   PLAYER_REPEAT: arg 0: the next choice in the order off, list, song; 1 + PLAYER_REPEAT_*: that one, also before the first song.
   PLAYER_OFF: before the power goes. The music fades out, then the DAC, the amplifier and their lines go down in an
   order that shouldn't click, and nothing plays again until the next start. arg: enum player_off_order. It is done when
   player_st.off is 1, about 0.2 s later while music plays; the caller waits for that with a limit of its own, as a card
   read or a stopped core B may come first. The place stays, as paused. Not for apps.
   PLAYER_OUTPUT: where the sound goes, with that output's own volume: arg = PLAYER_OUT_ARG(output, limit, level). The
   music fades out and is paused where it is, whatever was asked for just before; then player_st.output says the new one,
   and the old one is silent. A PLAYER_PAUSE sent after it, also before that, goes on with the music. The last of several
   counts. The Bluetooth module takes its sound from the DAC's analog output: so the DAC plays on with the level and limit
   given for it, and only the headphones' line is muted, all the time. Neither output ever plays the other's level. Not
   for apps */
enum player_off_order { PLAYER_OFF_DAC_FIRST = 0,        /* the data sheet's: the DAC's output, then the amplifier */
                        PLAYER_OFF_AMP_FIRST };          /* as the stock firmware: the amplifier, then the DAC */
enum { PLAYER_OUT_CABLE = 0, PLAYER_OUT_BT = 1 };
#define PLAYER_OUT_ARG(output, limit, level) ((int)((uint32_t)(output) << 16 | (uint32_t)(limit) << 8 | (uint32_t)(level)))
void player_cmd(enum player_cmd c, int arg);
/* the track and frame at the play head (before its first sample is heard: the track about to play, at its start);
   0 = nothing playing */
int player_head(int *track, uint32_t *frame);
/* the tracks of the folder: how many, and a copy of one (0; -1 past the last). Safe from any task. */
#define PLAYER_MAX_TRACKS 4096                  /* a folder's most tracks (the browser's BR_MAX) */
int player_count(void);
/* a file of that format (as pg_slot.kind), sampling rate (0: unknown) and number of channels can be played: 0, else why not,
   by the decoders and rates of this image. Before the player has looked at its decoders: 0. Any task */
enum { PLAYER_CANT_FORMAT = 1, PLAYER_CANT_SOUND };
int player_cant(unsigned kind, uint32_t rate, unsigned ch);
/* the folder-wide number of track 0 of the page in the player's list (0 for a folder of one page) */
int player_base(void);
int player_track(int i, struct player_track *out);
/* What plays now, from one state of the player: the track at the play head (player_head's frame, player_track's copy)
   and its place in the whole folder. The player renumbers its tracks when it takes another part of a large folder, also
   while a track plays, so a track number from one call may not be the same track in the next: a reader outside the
   player's task uses this. 1; 0 = nothing plays; -1 = the numbers are changing: keep what was read before, ask again
   at the next poll. */
extern volatile uint32_t player_tracks_seq;      /* odd while the numbers change */
static inline int player_now(int *place, uint32_t *frame, struct player_track *x)
{
    for (int tries = 0; tries < 4; tries++) {
        uint32_t s = player_tracks_seq;
        __asm volatile("" ::: "memory");
        if (s & 1u) return -1;
        int t = -1;
        int on = player_head(&t, frame) && t >= 0 && player_track(t, x) == 0;
        *place = on ? t + player_base() : -1;
        __asm volatile("" ::: "memory");
        if (player_tracks_seq == s) return on;
    }
    return -1;
}
/* a DSP stage's settings changed (its core-A half calls this): every stage's parameters are rebuilt and sent to core
   B within a poll while the output runs (at once at the next output start otherwise) */
void player_dsp_changed(void);
/* for the pace of a volume's device (munix/pace.h): how long the sound in hand lasts without a read from it. Any task */
struct pace_hand;
void player_hand(unsigned vol, struct pace_hand *h);
/* play another folder (its fs_entry: cluster, size, contiguous; name for the log) from the track whose name has
   this hash (player_name_hash), else from its first track. Taken by the player task within its next poll: the
   playing streams are stopped, the folder scanned, the track opened. */
struct fs_entry;
void player_open(const struct fs_entry *dir, uint32_t name_hash);
/* the same on volume vol (0 the card's, 1 cfg->read2's): the player remounts when it is not the one it plays from */
void player_open_on(unsigned vol, const struct fs_entry *dir, uint32_t name_hash);
/* the same as at start-up (M-059: a card that came after a start without one): from this frame of the track, and with
   paused = 1 it waits there for Play. dir NULL: the configured folder (folder_dir, folder, else the root). A track that
   is not there: the folder's first, from its start, paused. An empty folder is taken too, with nothing to play. */
void player_open_at(unsigned vol, const struct fs_entry *dir, uint32_t name_hash, uint32_t frame, int paused);
/* play a list from the song the source names, on volume vol. Next, Previous and the end of a song follow the list; a list
   that can't be read: open_fail, and nothing plays */
void player_open_list(unsigned vol, const struct player_src *s);
/* the song playing (or paused) from its folder goes on as the one s names, if it is that very file: Next and Previous then
   follow the list. For a start-up, where the music comes before the library */
void player_adopt_list(const struct player_src *s);
int player_adopting(void);                       /* it still waits for a moment to do so */
int player_chosen(void);                         /* a folder or a list was opened since the start (not player_open_at) */
/* 1: a list is about to be taken up in place of the folder; Next and Previous wait, and are done in it (in the folder,
   when it didn't come) after the 0 that must follow. Opening something else voids them */
void player_hold(int on);
/* the own folder of the song at `place` in the list, for player_stats.folder_id (0 until then); nothing if another plays */
void player_song_folder(int place, uint32_t folder_id);
int player_listing(void);                        /* a list plays, not a folder */
int player_turn(void);                           /* for list_rows: keeps the playback going; not 0: stop */
/* FNV-1a of a file name, case-folded: how a resume point names its track */
uint32_t player_name_hash(const char *name);

enum { PLAYER_OPEN_OK = 0, PLAYER_OPEN_VOLUME, PLAYER_OPEN_FOLDER };    /* its volume, or the folder, can't be read */

struct player_stats {
    volatile int state;                         /* 0 starting, 1 running, < 0 failed at start (see log; -1 core B or a
                                                   module, -2 no volume, -3 no track tables) */
    volatile int resumed;                       /* 1: started at the configured resume point */
    volatile int card_out;                      /* 1: the card is out (playback held at its position) */
    volatile int vol;                           /* the volume playing from: 0 the card's, 1 the second */
    volatile uint32_t wbase, wtotal;            /* a folder of pages (F-005): the page's first track, the tracks */
    volatile uint32_t card_swaps, card_resumes; /* removals seen; insertions that found the same file again */
    volatile int coreb_ok, out_on, paused, muted, repeat, vol_db;   /* vol_db: vol_level's attenuation, whole dB */
    volatile uint8_t vol_level, vol_limit;
    volatile uint8_t vol_refused;               /* counts the steps up that the limit refused */
    volatile uint32_t coreb_hz, out_fs, mclk_hz, in_wr, played;
    char folder[16];                            /* the folder as the log and the test pages show it: '/', capitals, cut */
    char folder_name[48];                       /* its real name, cut at a whole character; "" at a volume's top */
    volatile uint32_t folder_id;                /* which folder it is (pg_folder_id); 0: none */
    volatile int next_t1;                       /* the track that follows, + 1, once its tags are read; 0: not known */
    volatile uint32_t module_loads;
    volatile uint32_t reads, read_errs, read_us_max;
    volatile uint64_t read_bytes, read_us_sum;
    volatile uint32_t underruns, i2s_underruns, ring_stops, gaps;
    volatile uint32_t gap_us_max, fs_read_us_max;   /* the longest late poll; the slowest file-system read (open,
                                                       directory, module load), as read_us_max is for the stream */
    volatile uint32_t meas_fs_x100, meas_min_x100, meas_max_x100;
    volatile uint32_t reclocks, rc_off_us, rc_pdn_us, rc_start_us, rc_on_us, rc_total_us, rc_max_us;
    volatile uint32_t int2_acc, soak_int2, soak_t0_ms, soak_under0, soak_res0;    /* int2_*: only with player.dac_errors */
    volatile uint32_t dsp_stages, dsp_sends, dsp_errors;            /* stages placed, parameter sends, failures */
    volatile uint32_t scan_ms, tag_files, tag_sectors;              /* the folder scan; tags read (as tracks open) */
    volatile uint32_t left_out, bad_tracks;     /* playable files past the player's options tracks /
                                                   names (component.toml); skipped ones */
    volatile uint32_t loops;                    /* passes of the task's loop (2 ms each while it plays) */
    volatile uint32_t mod_read_us;              /* the last module read from the store (cfg->mod_read) */
    volatile uint32_t coreb_restarts;           /* core B restarted (it hung, faulted or stopped answering) */
    volatile uint8_t dsp_off;                   /* why the EQ runs fewer bands than chosen: PL_DSPOFF_* of the app ABI
                                                   (munix/svc_player.h), 0 = none; at the end, so the fields above
                                                   keep their places */
    volatile uint8_t open_fail;                 /* PLAYER_OPEN_*: why the folder last opened has no list; 0
                                                   again once the card is out or its folder is listed anew */
    volatile uint8_t off;                       /* 1: the output is down for good (PLAYER_OFF) */
    volatile uint8_t output;                    /* PLAYER_OUT_*: changed once the other one is silent (PLAYER_OUTPUT) */
    volatile uint16_t off_ms;                   /* how long that took, from the player's task taking the command */
};
extern struct player_stats player_st;

/* the song that follows the one heard, once it is known and its tags are read: 1; 0 = not (yet); -1 as player_now */
static inline int player_next(struct player_track *x)
{
    for (int tries = 0; tries < 4; tries++) {
        uint32_t s = player_tracks_seq;
        __asm volatile("" ::: "memory");
        if (s & 1u) return -1;
        int on = player_track(player_st.next_t1 - 1, x) == 0 && x->tags;
        __asm volatile("" ::: "memory");
        if (player_tracks_seq == s) return on;
    }
    return -1;
}

#endif
