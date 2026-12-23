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
#include "munix/eqcoef.h"

#define PLAYER_MAXTRK 64
#define PLAYER_NAMEC  40

struct player_track {
    char name[PLAYER_NAMEC];
    uint32_t cluster, size, fmt;
    uint8_t contiguous, bad, ch, bits;
    const char *why;                            /* bad: why it is skipped */
    uint32_t rate, frames;                      /* once core B has opened it */
    char title[32], artist[32], album[32];      /* from its tags (UTF-8, cut at a character; empty = none) */
    uint16_t track_no, year;
};

struct player_mod { const uint8_t *start, *end; };  /* an embedded .mmod */

struct player_cfg {
    int (*read)(uint32_t lba, uint32_t n, void *dst);   /* card sectors (DMA-capable dst) */
    uint32_t part_start, part_sectors;          /* the volume on the card */
    uint8_t *stage;                             /* sector staging buffer, stage_sect * 512 bytes */
    uint32_t stage_sect;
    const char *folder;                         /* a folder in the root, e.g. "MUSIC"; the root if missing */
    const struct player_mod *mods;              /* up to 4; loaded into the two core-B slots on demand */
    unsigned nmods;
    uint32_t coreb_hz;                          /* core-B clock to ask for (100 MHz with a 200 MHz system) */
    uint32_t accel_mode;                        /* COREB_ACC_CPU (0) / _HIFI / _VERIFY: FLAC on HIFIACC (design_review A3) */
    int vol_db;                                 /* starting attenuation, 20..80 dB */
    void (*log)(const char *line);              /* log lines (may be NULL) */
    void (*phase)(uint32_t p);                  /* breadcrumbs for a reset record (may be NULL) */
    uint32_t resume_hash, resume_frame;         /* start at this track (player_name_hash of its name) and frame
                                                   instead of the first file; 0 = from the start (M11 "reboot to
                                                   music") */
    /* card swaps (may be NULL: the card is never removed): whether a card is in (the player debounces it), and,
       after an insertion, identify it and find the volume (0 = ready, *start / *sectors set). Removed: playback
       stops where it is (no track is marked bad for the failed reads); back: remount, rescan, and the same file
       resumes at the same frame (playing or paused as before), else the folder starts from its first file. */
    int (*card_present)(void);
    int (*card_attach)(uint32_t *part_start, uint32_t *part_sectors);
    /* 1: at start-up, scan the folder but play nothing (unless a resume point is set), and wait for player_open or
       Play (the UI shell's case); 0: play the folder from its first file (the test images) */
    int start_idle;
};

enum player_cmd { PLAYER_NEXT = 1, PLAYER_PREV, PLAYER_SEEK, PLAYER_PAUSE, PLAYER_REPEAT, PLAYER_MUTE, PLAYER_VOLUME };

/* the task body; arg = const struct player_cfg *, which must outlive it */
void player_task(void *arg);
/* PLAYER_SEEK: arg > 0 forward 10 s, < 0 back; PLAYER_MUTE: arg 0 / 1; PLAYER_VOLUME: arg = wheel detents (+ =
   louder); the others ignore arg */
void player_cmd(enum player_cmd c, int arg);
/* the track and frame at the play head; 0 = nothing playing */
int player_head(int *track, uint32_t *frame);
const struct player_track *player_tracks(int *n);
/* the EQ (M12a; core B, munix/peq.h): up to PEQ_BANDS bands and a preamp in 0.1 dB (<= 0); n = 0 and preamp 0 turn
   it off (bit-perfect). Taken within a few ms while playing; recomputed for every new output rate (a band at or above
   half the new rate is left out, player_st.eq_skipped) */
void player_eq(const struct eq_band *bands, unsigned n, int16_t preamp_db10);
/* play another folder (its fs_entry: cluster, size, contiguous; name for the log) from the track whose name has
   this hash (player_name_hash), else from its first track. Taken by the player task within its next poll: the
   playing streams are stopped, the folder scanned, the track opened. */
struct fs_entry;
void player_open(const struct fs_entry *dir, uint32_t name_hash);
/* FNV-1a of a file name, case-folded: how a resume point names its track */
uint32_t player_name_hash(const char *name);

struct player_stats {
    volatile int state;                         /* 0 starting, 1 running, < 0 failed at start (see log) */
    volatile int resumed;                       /* 1: started at the configured resume point */
    volatile int card_out;                      /* 1: the card is out (playback held at its position) */
    volatile uint32_t card_swaps, card_resumes; /* removals seen; insertions that found the same file again */
    volatile int coreb_ok, out_on, paused, muted, repeat, vol_db;
    volatile uint32_t coreb_hz, out_fs, mclk_hz, in_wr, played;
    char folder[16];
    volatile uint32_t module_loads;
    volatile uint32_t reads, read_errs, read_us_max;
    volatile uint64_t read_bytes, read_us_sum;
    volatile uint32_t underruns, i2s_underruns, ring_stops, gaps;
    volatile uint32_t gap_us_max, fs_read_us_max;   /* the longest late poll; the slowest file-system read (open,
                                                       directory, module load), as read_us_max is for the stream */
    volatile uint32_t meas_fs_x100, meas_min_x100, meas_max_x100;
    volatile uint32_t reclocks, rc_off_us, rc_pdn_us, rc_start_us, rc_on_us, rc_total_us, rc_max_us;
    volatile uint32_t int2_acc, soak_int2, soak_t0_ms, soak_under0, soak_res0;
    volatile uint32_t eq_bands, eq_skipped, eq_sends, eq_errors;    /* bands running on core B, left out, ... */
    volatile uint32_t scan_ms, tag_files, tag_sectors;              /* the folder scan with its tag reads */
};
extern struct player_stats player_st;

#endif
