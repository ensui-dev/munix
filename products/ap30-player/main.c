/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The AP30 player (specs architecture.md § 6.6, step 4; D-031 to D-033): the firmware's main program. It owns the
 * hardware and the services; the UI app (apps/ui) is read from the booted slot's resource store and runs as an
 * unprivileged task with six capabilities (services/appsrv).
 *   Optional parts (USB drive, theme and font files, equaliser, favourites, ...): products/ap30-player/<part>/. They
 *     start themselves (munix/hooks.h) and use ap30_player.h; nothing here names one.
 *   Power (services/powerloop): Power's short press switches the screen off and on, the screen goes off after the
 *     screen-off setting; while off the policy's keys reach the player directly (pocket control: play / pause,
 *     previous / next, the wheel), the panel sleeps, core A drops to 50 MHz, the app draws nothing and its flushes
 *     are held. The battery: the level on the status page, power-off when the cell is empty.
 *   Volumes: the microSD (volume 0) and the internal user volume (volume 1), both for the player and the browser; card
 *     swaps are the player's while it plays from the card, the base's otherwise.
 *   Settings: on the internal flash in MUNIX's own area (option flash_settings; without it in RAM only).
 *
 * Tasks: beat (20), player (16), srv (14), disp (13), blk (12), brs (11), base (10), app (5, user), idle; a part's own.
 * Written: the internal flash inside MUNIX's own area (with the option internal_files: files on its volume too), checked
 * by guard_munix; the microSD never. Never touched: GPIO0_14,
 * GPIO1_0 as GPIO.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/rk_pwm.h"
#include "munix/ksys.h"
#include "munix/port.h"
#include "munix/port_user.h"
#include "munix/rk_kport.h"
#include "munix/rk_dmac.h"
#include "munix/screen.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"
#include "munix/pager.h"
#include "munix/blk.h"
#include "munix/res.h"
#include "rknanod/pmu.h"
#include "munix/app_loader.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/player.h"
#include "munix/disp.h"
#include "munix/settings.h"
#include "munix/cfgstore.h"
#include "munix/ui_card.h"
#include "munix/ui_theme_gen.h"
#include "munix/plug.h"
#include "munix/ui.h"
#include "munix/appsrv.h"
#include "munix/appsrv_disp.h"
#include "munix/appsrv_input.h"
#include "munix/appsrv_player.h"
#include "munix/appsrv_browser.h"
#include "munix/ui_themefile.h"
#include "munix/appsrv_settings.h"
#include "munix/appsrv_system.h"
#include "munix/power.h"
#include "munix/system.h"
#include "munix/board.h"
#include "munix/deadspot.h"
#include "munix/hooks.h"
#include "munix/volwr.h"
#include "ap30_player.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_APP_END 2u
#define BIT_PANEL   4u                           /* start-up only: the panel is ready and black */
#define SD_DMA_CH 1u
#define DISP_DMA_CH 0u
static uint32_t sys_hz = 48000000u;
static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }

/* ---- the log (the app's SYS_LOG lines and the base's own) ------------------------------------------------------- */
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v) { char b[12]; l_str(l, con_dec(b, v, 1)); }
static void l_hex(struct line *l, uint32_t v) { char b[12]; l_str(l, con_hex(b, v, 8)); }
#define LOG_N 24u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static void log_line(const struct line *l)
{
    uint32_t c = port_crit_enter();
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++) logbuf[i][k] = l->s[k];
    log_head++;
    port_crit_exit(c);
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }
static void app_log(struct k_task *t, const char *text, uint32_t len)
{
    (void)t;
    struct line l;
    l_init(&l);
    for (uint32_t i = 0; i < len && l.n < LINE_CH; i++) l.s[l.n++] = text[i] >= ' ' && text[i] <= '~' ? text[i] : '?';
    l.s[l.n] = 0;
    log_line(&l);
}

/* ---- tasks -------------------------------------------------------------------------------------------------------- */
static struct k_task t_srv, t_brs, t_base, t_app, t_player;

/* ---- the card, the player ----------------------------------------------------------------------------------------- */
static struct sd_card card, card_pio;           /* the same card: DMA into SYSRAM, PIO elsewhere */
/* DMAC1 is known to reach SYSRAM (and HIGHRAM1's rings); HIGHRAM0 and PMU-SRAM are not established: PIO there */
static int dma_dst(const void *dst) { uintptr_t a = (uintptr_t)dst; return a >= 0x03000000u && a < 0x03090000u; }
static struct fs_vol bvol;                       /* the microSD's volume, shared (D-037): its FAT window belongs to the card's
                                                    block server */
static struct deadspot card_dead;                /* where the card went silent twice (M-064): not read again */
static uint32_t sect[128] __attribute__((aligned(8)));
static struct blk_srv blk;
static uint32_t s_blk[256] __attribute__((aligned(8)));
static volatile uint32_t read_errs;
/* Card swaps: every card access runs in the block server's task (browser, player, USB alike), so the card is
 * identified again there too, by a request of n = 0 at CARD_REINIT (card_reinit). While the card is out (or not
 * identified) reads fail at once instead of timing out in the driver. */
#define CARD_REINIT 0xFFFFFFFFu
static volatile uint8_t card_ok;                 /* identified, with a partition map */
static struct part_sd0 card_map;
/* design review S5: a card that stops answering (a read times out with the card still in the slot: a contact that
   opened briefly, so the card restarted and needs a full init) counts as out, to the player and to the base each:
   to each, the slot reads empty for 100 ms from its own first look after the timeout, whenever that look comes
   (M-012: a window of 100 ms from the timeout itself could pass between two of the idle player's 50 ms polls, and
   then nobody identified the card again). To the player and the base that is a short removal (design review S3):
   playback holds, and when the card is back the player's card_attach (or the base's card_up) identifies and mounts
   it again and the same file resumes at the same frame. A successful identify ends it for both; a card that is
   dead fails that init and is not read again, so this does not repeat. */
#define SEEN_PLAYER 1u                           /* the player's card_present() */
#define SEEN_BASE 2u                             /* the base task's card_watch() */
static volatile uint8_t card_silent;             /* SEEN_* still to be shown the silent card as out */
static uint32_t silent_from[3];                  /* now_ms() of each one's first look since, 0 = not yet */
/* a silent card that never left the slot has no contacts to settle: the player attaches it without its 0.5 s for an
   insertion (card_present() 2), but only once the base has taken its old view from the browser and the parts */
#define RESTART_SEEN 1u                          /* the card went silent (the block server's task) */
#define RESTART_READY 2u                         /* the base has let go of it (card_watch) */
static volatile uint8_t card_restart;
static volatile uint8_t card_stayed;             /* went silent and was not seen leaving the slot since, however many
                                                    identifications that takes (card_present() 2 or 3, M-064) */
static int slot_has_card(void) { return gpio_read(BOARD_PIN_CARD_DETECT) == 0; }
static int card_in_slot_for(unsigned who)
{
    if (card_silent & who) {
        uint32_t now = now_ms() | 1u, c = port_crit_enter();
        int out = 0;
        if (card_silent & who) {                 /* (checked again inside: card_read may have set it again) */
            if (!silent_from[who]) silent_from[who] = now;
            if (now - silent_from[who] < 100u) out = 1;
            else card_silent &= (uint8_t)~who;
        }
        port_crit_exit(c);
        if (out) return 0;
    }
    return slot_has_card();
}
static int card_reinit(void)                     /* the block server's task only */
{
    card_ok = 0;
    card_restart = 0;
    if (!slot_has_card()) return -1;
    int e = sd_identify(&card, MSHC_SDMMC);
    if (!e && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    if (e) return -1;
    card_pio = card;
    card_pio.dma = 0;
    if (sd_read(&card, 0, 1, sect) || !part_map_sd0(&card_map, (const uint8_t *)sect, card.sectors)) return -1;
    card_ok = 1;
    dead_back(&card_dead);
    card_silent = 0;                             /* identified again: the silent card is over for everyone */
    return 0;
}
_Static_assert(MSHC_ENODATA == BLK_ENODATA, "a card's unreadable place, as blk_read's callers know it");
static int card_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (lba == CARD_REINIT && !n) return card_reinit();
    if (!card_ok || !slot_has_card()) return -1;
    if (dead_check(&card_dead, lba, n)) return BLK_ENODATA;
    int e = sd_read(dma_dst(dst) ? &card : &card_pio, lba, n, dst);
    if (e == MSHC_ETIMEOUT && slot_has_card()) { /* S5: gone silent, still in the slot */
        card_ok = 0;
        dead_silent(&card_dead, lba, n);
        uint32_t c = port_crit_enter();
        silent_from[SEEN_PLAYER] = silent_from[SEEN_BASE] = 0;
        card_silent = SEEN_PLAYER | SEEN_BASE;
        card_restart = RESTART_SEEN;
        card_stayed = 1;
        port_crit_exit(c);
        log_msg("MICROSD SILENT: INIT AGAIN");
    }
    return e;
}
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (blk_read(&blk, lba, n, dst)) { read_errs++; return -1; }
    return 0;
}
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share card_share = { vol_step, &blk, card_read, 0 };
static int player_read(uint32_t lba, uint32_t n, void *dst) { return blk_read(&blk, lba, n, dst); }
static void plog(const char *s) { log_msg(s); }
static void pphase(uint32_t p) { system_phase(0x40u + p); }
/* the codec modules are not linked in: they live in the slot's resource store and are read on demand into the core-B
   code slot they go to (sizes and places filled in by iflash_up, before the player starts) */
#define NMODS 5
static const char *const mod_res[NMODS] = { "wav.mmod", "flac.mmod", "mp3.mmod", "dsd.mmod", "opus.mmod" };
static struct player_mod mods[NMODS];
static uint32_t mod_lba[NMODS];
static int mod_read(void *ctx, unsigned i, uint32_t offset, void *dst, uint32_t n);
static const struct player_dsp *dsp[COREB_DSP_STAGES];       /* the parts' (ap30_dsp_add), before the player starts */
#define STAGE_SECT 32u                           /* a feed step, the tag cache, or a folder page's slots */
#define PAGE_KEYS 48u                            /* the player's pager samples (4096 tracks: chunks of about 85) */
_Static_assert(CFG_BUF_AP30_PLAYER_PAGEKEYS_SIZE >= PAGE_KEYS * sizeof(struct pg_key) + (PAGE_KEYS + 1u) * 2u,
               "page keys and counts");
_Static_assert(CFG_BUF_AP30_PLAYER_TK_SIZE >= PLAYER_CHUNK * PLAYER_TRACK_BYTES, "a chunk of tracks");
_Static_assert(CFG_BUF_AP30_PLAYER_POOL_SIZE >= PLAYER_CHUNK * PLAYER_NAMEC, "a chunk's names, none left out");
_Static_assert(CFG_BUF_AP30_PLAYER_RUNS_SIZE >= 256u * sizeof(struct fs_extent), "a track's extents, 256 as before");
_Static_assert(STAGE_SECT * 512u >= 128u * sizeof(struct pg_slot), "a page of slots in the stage buffer");
_Static_assert(CFG_BUF_AP30_PLAYER_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");
static struct player_cfg pcfg = {
    .read = player_read, .vol = { &bvol, 0 }, .dead = &card_dead,
    .stage = (uint8_t *)CFG_BUF_AP30_PLAYER_SECTORS_BASE, .stage_sect = STAGE_SECT, .folder = "MUSIC",
    .mods = mods, .nmods = NMODS, .mod_read = mod_read, .dsp = dsp, .ndsp = 0, .coreb_hz = 100000000u, .vol_level = 41, .log = plog,
    .phase = pphase, .start_idle = 1,
    .page_keys = (struct pg_key *)CFG_BUF_AP30_PLAYER_PAGEKEYS_BASE,
    .page_counts = (uint16_t *)(CFG_BUF_AP30_PLAYER_PAGEKEYS_BASE + PAGE_KEYS * sizeof(struct pg_key)),
    .npage_keys = PAGE_KEYS,
    .tracks = (void *)CFG_BUF_AP30_PLAYER_TK_BASE, .ntracks = CFG_BUF_AP30_PLAYER_TK_SIZE / PLAYER_TRACK_BYTES,
    .names = (char *)CFG_BUF_AP30_PLAYER_POOL_BASE, .names_size = CFG_BUF_AP30_PLAYER_POOL_SIZE,
    .runs = (struct fs_extent *)CFG_BUF_AP30_PLAYER_RUNS_BASE,
    .nruns_max = CFG_BUF_AP30_PLAYER_RUNS_SIZE / sizeof(struct fs_extent),
};
static uint32_t s_player[1536] __attribute__((aligned(8)));
static const struct k_task_def player_def = { "player", player_task, &pcfg, s_player, 1536, 16 };

static void resume_lookup(int card);
static int card_attach(void);
/* 0 out, 1 in, 2 in again without having left the slot, 3 the same but not ready to be attached at once: the base still
   has its old view of the card, or an identification has failed since */
static int card_present(void)
{
    if (!slot_has_card()) {                      /* it did leave: an insertion, with its settling time */
        card_restart = card_stayed = 0;
        dead_forget(&card_dead);
    }
    if (!card_in_slot_for(SEEN_PLAYER)) return 0;
    return card_restart == RESTART_READY ? 2 : card_stayed ? 3 : 1;
}
static volatile uint8_t player_up;
/* the card at boot, or one put in while the player does not read it (base task): identified and mounted */
static int card_up(void)
{
    if (!slot_has_card()) { log_msg("NO MICROSD CARD"); return -1; }
    if (blk_read(&blk, CARD_REINIT, 0, sect)) { log_msg("SD: NO VOLUME"); return -1; }
    if (fs_mount_shared(&bvol, &card_share, dev_read, 0, card_map.start, card_map.sectors)) { log_msg("SD: NO VOLUME"); return -1; }
    return 0;
}
/* the internal user volume (part 2 of the slot map), the player's volume 1: mounted at boot, never written here */
#define ivol (*(struct fs_vol *)CFG_BUF_AP30_PLAYER_IVOL_BASE)
_Static_assert(CFG_BUF_AP30_PLAYER_IVOL_SIZE >= sizeof(struct fs_vol), "internal volume");
static int ivol_ok;
static int iread2(uint32_t lba, uint32_t n, void *dst);
static void ivol_up(void);
/* the player, once a volume is there: on the resume point's volume if it has one, else the card, else internal */
static void player_start(int card)
{
    resume_lookup(card);
    pcfg.card_present = card_present;
    pcfg.card_attach = card_attach;
    player_up = 1;
    k_task_create(&t_player, &player_def);
}

/* ---- settings: a RAM-only store (nothing is written to the flash) ------------------------------------------------ */
#define ram_disk ((uint8_t *)CFG_BUF_AP30_PLAYER_RAMDISK_BASE)
_Static_assert(CFG_BUF_AP30_PLAYER_RAMDISK_SIZE >= 16u * 512u, "settings disk");
static int rrd(void *c, uint32_t lba, uint32_t n, void *b)
{
    (void)c;
    for (uint32_t k = 0; k < n * 512u; k++) ((uint8_t *)b)[k] = ram_disk[lba * 512u + k];
    return 0;
}
static int rwr(void *c, uint32_t lba, uint32_t n, const void *b)
{
    (void)c;
    for (uint32_t k = 0; k < n * 512u; k++) ram_disk[lba * 512u + k] = ((const uint8_t *)b)[k];
    return 0;
}
static const struct cfg_io io = { 0, rrd, rwr };
#define store (*(struct cfg_store *)CFG_BUF_AP30_PLAYER_CFGSTORE_BASE)
_Static_assert(CFG_BUF_AP30_PLAYER_CFGSTORE_SIZE >= sizeof(struct cfg_store), "settings store");
static struct settings set;
static uint32_t set_crit;
static void set_lock(void *c) { (void)c; set_crit = port_crit_enter(); }
static void set_unlock(void *c) { (void)c; port_crit_exit(set_crit); }
/* the settings as loaded from an opened store: the hooks, the write pacing for the store's kind, a fresh store's
   product defaults */
static void settings_setup(int fresh, int on_flash)
{
    settings_load(&set, &store);
    if (!on_flash) {
        /* the store is in PMU-SRAM: a commit costs no flash wear, so the resume point goes in every second (the
           defaults, 60 s and 2 s apart, are sized for the flash store): a reset resumes within about a second of
           where it played, not up to a minute back (ap30emu, 2026-12-24). The base polls every 500 ms and the first
           counts from the first poll after a save that finds the place moved: with 1000 a save came every 1.5 s */
        set.resume_every_ms = 400;
        set.min_gap_ms = 900;
    }
    if (fresh)
        set.v.theme = 2;                         /* the AP30 product's default: retro (D-029); a kept store keeps its own */
    set.lock = set_lock;
    set.unlock = set_unlock;
}
#if CFG_AP30_PLAYER_FLASH_SETTINGS
/* the settings on the internal flash (option flash_settings, D-017 stage 1, as M12b proves it): MUNIX's area only, the
   driver's write guard set to it; reads and writes both through the internal flash's block server, so a commit never
   overlaps a module or USB read */
#if !MSHC_WRITES
#error "flash_settings needs the mshc option writes"
#endif
#if CFG_AP30_PLAYER_INTERNAL_FILES && !CFG_AP30_PLAYER_FLASH_SETTINGS
#error "internal_files needs flash_settings"
#endif
static struct sd_card iflash;
static struct blk_srv iblk;
static struct part_int0 ipm;
#if CFG_AP30_PLAYER_INTERNAL_FILES
static struct part_sd0 iuser;                    /* the volume in the user area; not valid until it is mounted (ivol_up) */
#endif
static int guard_munix(void *ctx, uint32_t lba, uint32_t n)
{
#if CFG_AP30_PLAYER_INTERNAL_FILES
    return part_write_allowed_files((const struct part_int0 *)ctx, &iuser, lba, n) == PART_ALLOW;
#else
    return part_write_allowed_munix((const struct part_int0 *)ctx, lba, n) == PART_ALLOW;
#endif
}
static int ifl_wr(void *ctx, uint32_t lba, uint32_t n, const void *src) { (void)ctx; return sd_write(&iflash, lba, n, src); }
static int frd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; return blk_read(&iblk, lba, n, b); }
static int fwr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; return blk_write(&iblk, lba, n, b); }
static const struct cfg_io fio = { 0, frd, fwr };
/* after iflash_up: the store on the flash, or the RAM store when the map is invalid or the flash cannot be opened */
static int settings_flash;                       /* the store is on the flash: MUNIX's area may be written */
static void settings_open_flash(void)
{
    int rc = -1;
    if (ipm.valid) {
        mshc_set_write_guard(MSHC_EMMC, guard_munix, &ipm);
        blk_srv_writer(&iblk, ifl_wr);
        rc = cfg_open(&store, &fio, part_munix_base(&ipm), PART_CFG_SLOTS, PART_CFG_SLOT_SECT);
    }
    if (rc == CFG_OK || rc == CFG_FRESH) {
        settings_setup(rc == CFG_FRESH, 1);
        settings_flash = 1;
        log_msg(rc == CFG_FRESH ? "SETTINGS: FLASH, FRESH" : "SETTINGS: FLASH");
    } else {
        settings_setup(cfg_open(&store, &io, 0, 8, 2) == CFG_FRESH, 0);
        log_msg("SETTINGS: FLASH NOT USABLE, RAM");
    }
}
#endif

/* ---- resume (backlog A-3): where the music was, kept through the settings' resume point ---------------------------- */
/* The folder is kept as its path from the card's root (SET_K_RES_PATH: a hash of each level's name as the browser
   keeps it: of the whole name), up to the browser's 8 levels, and found again level by level; the
   file by player_name_hash; the frame exactly. A point stored without a path (res_depth 0) names a folder of the root
   by res_folder. The store survives a reset in PMU-SRAM (a crash, the watchdog) and, once the store is on the
   internal flash (M12b), a power-off. */
static char resume_folder[FS_NAME_MAX + 1];
static struct fs_entry resume_dir;
static uint32_t play_path[SET_RES_DEPTH];        /* the playing folder's path, from the browser at PL_OPEN */
static unsigned play_depth;                      /* 0: the root, when play_known */
static uint32_t play_folder;                     /* its player_st.folder_id: the path holds only while that folder plays */
static int play_known;                           /* 0: no folder was chosen, the player looks for the default one */
static const char default_folder[] = "MUSIC";
static void resume_lookup(int card)
{
    const struct set_values *v = &set.v;
    pcfg.vol_level = v->vol_level;               /* within the limit: the settings see to it */
    pcfg.vol_limit = v->vol_limit;
    pcfg.start_vol = card ? 0u : 1u;             /* without a resume point: the card if there is one */
    /* the resume point's volume (settings: 1 the microSD, 0 the internal user volume), if it is there */
    struct fs_vol *rv = v->res_volume == 1u ? (card ? &bvol : 0) : (ivol_ok ? &ivol : 0);
    if (!v->res_name || !rv) return;
    pcfg.start_vol = v->res_volume == 1u ? 0u : 1u;
    struct fs_dir *dp = (struct fs_dir *)CFG_BUF_AP30_PLAYER_RESUMEDIR_BASE;   /* once, at boot: PMU-SRAM */
    _Static_assert(CFG_BUF_AP30_PLAYER_RESUMEDIR_SIZE >= sizeof(struct fs_dir), "resume directory");
    static struct fs_entry e;
    struct fs_entry at = { .cluster = 0 };       /* the root */
    unsigned depth = v->res_depth;
    const uint32_t *want = v->res_path;
    uint32_t one = v->res_folder;
    if (!depth && one != player_name_hash("")) { depth = 1; want = &one; }   /* a point from before the path */
    for (unsigned k = 0; k < depth; k++) {       /* before the browser serves anyone */
        int found = 0;
        if (fs_opendir(rv, dp, &at) == 0)
            while (fs_readdir(dp, &e) > 0)
                if ((e.attr & FS_ATTR_DIR) && player_name_hash(e.name) == want[k]) { found = 1; break; }
        if (!found) { log_msg("RESUME: FOLDER GONE"); pcfg.start_vol = card ? 0u : 1u; return; }
        at = e;
        play_path[k] = want[k];
    }
    play_depth = depth;
    play_known = 1;
    play_folder = pg_folder_id(pcfg.start_vol, at.cluster);
    if (!depth) pcfg.folder = "";                /* the root, also with a default folder on the volume */
    else {
        unsigned i = 0;
        for (; at.name[i] && i < FS_NAME_MAX; i++) resume_folder[i] = at.name[i];
        resume_folder[i] = 0;
        resume_dir = at;
        pcfg.folder = resume_folder;
        pcfg.folder_dir = &resume_dir;
    }
    pcfg.resume_hash = v->res_name;
    pcfg.resume_frame = v->res_frame;
    pcfg.resume_paused = !(v->res_flags & SET_RESUME_PLAYING);
}
/* a save on the internal flash takes up to 95 ms (M12b) and the base task passes the keys on, so a save waits for a
   pause in their use: 0.4 s without a key or a wheel step, or 3 s of use without one */
static uint32_t key_t, idle_t;
static int keys_in_use(uint32_t t)
{
    int use = t - key_t < 400u;
    if (!use) idle_t = t;
    return use && t - idle_t < 3000u;
}

/* every 100 ms: the volume (also set before the first track, or with no card); a lowered one is stored 0.5 s after its
   last change (settings.h), which half-second looks would double */
static void volume_track(uint32_t t)
{
    static int last_vol = -1;
    if (!player_st.state) return;                /* the player has not taken the stored volume yet */
    if (player_st.vol_level != last_vol) {
        last_vol = player_st.vol_level;
        if (set.v.vol_level != (uint8_t)last_vol) {
            set.lock(set.lock_ctx);
            set.v.vol_level = (uint8_t)last_vol;
            set.unlock(set.lock_ctx);
            settings_changed(&set, t);
        }
    }
    if (set.user_dirty) (void)settings_poll(&set, t, keys_in_use(t));
}
static struct ap30_lists lists;                  /* a part's: playing from lists (ap30_player.h); zeroed: none */
/* the way to the folder that plays */
const uint32_t *ap30_playing_where(uint32_t *own, unsigned *depth)
{
    *depth = play_depth;
    if (play_known) return play_path;
    *own = player_name_hash(player_st.folder_name);      /* the default folder, found by the player: in the root, or the root */
    *depth = player_st.folder_name[0] != 0;
    return own;
}
/* every half second, while something is (or was) playing: the place and the state */
static void resume_track(uint32_t t)
{
    static int last_t = -1, last_paused = -1;
    int tr = -1;                                 /* its place in the folder */
    uint32_t f = 0;
    static struct player_track x;                /* off the stack */
    if (player_st.state != 1 || player_now(&tr, &f, &x) <= 0) return;
    int event = tr != last_t || player_st.paused != last_paused;     /* a track change or pause: written soon */
    last_t = tr;
    last_paused = player_st.paused;
    uint32_t own;
    unsigned depth;
    const uint32_t *path = ap30_playing_where(&own, &depth);
    settings_resume_path(&set, t, path, depth);
    const uint32_t *list = 0;                    /* (without the part: none, and an old one is forgotten) */
    if (!lists.kept || lists.kept(&list)) settings_resume_src(&set, t, list);
    settings_resume(&set, t, player_st.vol ? 0u : 1u,        /* settings: 0 the internal user volume, 1 the microSD */
                    depth ? path[depth - 1] : player_name_hash(""), x.hash, f, !player_st.paused, event);
}

/* a card that came after a start without one, while the player has nothing on the internal volume (M-059): the resume
   point if it is on this card, else the card's first song; paused, a card put in never starts the music by itself.
   Base task, with the browser off the card */
static void player_to_card(void)
{
    pcfg.folder_dir = 0;
    pcfg.folder = default_folder;
    pcfg.resume_hash = pcfg.resume_frame = 0;
    play_known = 0;                              /* (a folder found on the internal volume at the start is not this one) */
    if (set.v.res_volume == 1u) resume_lookup(1);
    player_open_at(0, 0, pcfg.resume_hash, pcfg.resume_frame, 1);
}
/* ---- the servers ---------------------------------------------------------------------------------------------- */
static struct appsrv srv, srv_brs;
static struct dispapp dispa;
static struct inapp ina;
static struct plapp pla;
#define bra (*(struct brapp *)CFG_BUF_AP30_PLAYER_BRAPP_BASE)   /* in LOADER_DATA (NOLOAD: brapp_init clears it) */
_Static_assert(CFG_BUF_AP30_PLAYER_BRAPP_SIZE >= sizeof(struct brapp), "browser");
_Static_assert(CFG_BUF_AP30_PLAYER_BRCHUNK_SIZE >= sizeof(struct br_chunk), "the browser's second chunk");
static struct setapp seta;
static struct sysapp sysa;
static volatile uint32_t backlight_pct = 60, screen_off_s = 30;
static volatile int policy_dirty;                /* the screen-off time changed: the base task applies it */
static void sys_power_off(void *c);
static void sys_policy(void *c, uint32_t off_s, uint32_t bl)
{
    (void)c;
    screen_off_s = off_s;
    backlight_pct = bl;                          /* the base task sets the PWM (policy_dirty) */
    uint8_t b = (uint8_t)bl;
    uint8_t o[2] = { (uint8_t)off_s, (uint8_t)(off_s >> 8) };
    (void)settings_put_key(&set, SET_K_BACKLIGHT, &b, 1, now_ms());   /* each takes the settings lock itself */
    (void)settings_put_key(&set, SET_K_SCREEN_OFF, o, 2, now_ms());
    policy_dirty = 1;
}
/* ---- card swaps: the browser, the player and USB follow the card ---------------------------------------------- */
static volatile uint32_t card_changes;           /* the card came or went: for whoever shows it elsewhere (USB) */
static int card_seen;                            /* the slot as the base task last saw it */
/* the browser's volume on the card now (or gone): taken from the browser, its requests drained, remounted */
static int browser_remount(void)
{
    brapp_volume(&bra, 0, 0);
    while (brapp_busy(&bra)) k_sleep(5u * MS);
    if (!card_ok || fs_mount_shared(&bvol, &card_share, dev_read, 0, card_map.start, card_map.sectors)) return -1;
    return 0;
}
/* the playing folder's path walked again on the volume (bvol, not yet the browser's again): the player's folder */
static void folder_again(void)
{
    struct fs_dir *dp = (struct fs_dir *)CFG_BUF_AP30_PLAYER_RESUMEDIR_BASE;
    static struct fs_entry e;
    struct fs_entry at = { .cluster = 0 };
    if (!play_known) { pcfg.folder_dir = 0; pcfg.folder = default_folder; return; }
    for (unsigned k = 0; k < play_depth; k++) {
        int found = 0;
        if (fs_opendir(&bvol, dp, &at) == 0)
            while (fs_readdir(dp, &e) > 0)
                if ((e.attr & FS_ATTR_DIR) && player_name_hash(e.name) == play_path[k]) { found = 1; break; }
        if (!found) { play_known = 0; pcfg.folder_dir = 0; pcfg.folder = default_folder; return; }
        at = e;
    }
    if (!play_depth) { pcfg.folder_dir = 0; pcfg.folder = ""; return; }   /* the root */
    unsigned i = 0;
    for (; at.name[i] && i < FS_NAME_MAX; i++) resume_folder[i] = at.name[i];
    resume_folder[i] = 0;
    resume_dir = at;
    pcfg.folder = resume_folder;
    pcfg.folder_dir = &resume_dir;
}
/* the player's card_attach (its task, once the card has settled): identify, remount the browser's view, find the
   folder again, tell USB; then the player rescans on the shared volume */
static int card_attach(void)
{
    int e = blk_read(&blk, CARD_REINIT, 0, sect) || browser_remount();
    if (!e) folder_again();
    if (card_ok && !e) { brapp_volume(&bra, 0, &bvol); hooks_card(1); }   /* (after folder_again: the
                                                    directory buffer is free again) */
    card_changes++;
    log_msg(e ? "MICROSD IN: NO VOLUME" : "MICROSD IN");
    return e ? -1 : 0;
}
/* the base task, every pass: a card pulled is gone for everyone at once; a card put in with the player running is
   the player's to attach (card_attach), without one the base attaches it and starts the player */
static void card_watch(uint32_t t)
{
    static uint32_t since;
    int in = card_in_slot_for(SEEN_BASE);
    if (in != card_seen) {
        card_seen = in;
        since = t;
        if (!in) {
            card_ok = 0;
            brapp_volume(&bra, 0, 0);
            hooks_card(0);                       /* the optional parts */
            fs_unmount_shared(&bvol);            /* (what is open on it: FS_ESTALE) */
            if (!slot_has_card()) dead_forget(&card_dead);
            card_changes++;
            if (card_restart == RESTART_SEEN) card_restart = RESTART_READY;
            log_msg("MICROSD OUT");
        }
        return;
    }
    /* a card in: the base's to attach when the player is not reading the card (not started, or on the internal
       volume); otherwise the player's (card_attach) */
    if (in && since && t - since >= 500u && (!player_up || player_st.vol)) {
        since = 0;
        if (player_up) {                         /* the browser may be reading the card's old view: take it first */
            brapp_volume(&bra, 0, 0);
            while (brapp_busy(&bra)) k_sleep(5u * MS);
        }
        if (card_up() == 0) {                    /* (card_ok set by the identify) */
            if (!player_up) player_start(1);
            else if (player_st.vol && !player_count()) player_to_card();
            brapp_volume(&bra, 0, &bvol);
            hooks_card(1);
            card_changes++;
            log_msg("MICROSD IN");
        }
    }
}

static int ifl_read(void *ctx, uint32_t lba, uint32_t n, void *dst);
/* PL_OPEN of the app's browser folder: its entry for the player, and its path for the resume point */
static int folder_of(void *ctx, const struct k_task *t, struct fs_entry *dir)
{
    int r = brapp_folder(ctx, t, dir);
    if (!r) return 0;
    struct brapp *b = ctx;
    uint32_t k = port_crit_enter();              /* the browser's task changes the levels while entering */
    unsigned d = (unsigned)b->br.depth < SET_RES_DEPTH ? (unsigned)b->br.depth : SET_RES_DEPTH;
    for (unsigned i = 0; i < d; i++) play_path[i] = b->br.stack[i + 1].hash;
    play_depth = d;
    play_known = 1;
    play_folder = pg_folder_id((unsigned)(r - 1), dir->cluster);
    port_crit_exit(k);
    return r;
}
/* PL_WHERE: the folder of the track open now, as resume_track() stores it */
static int where_playing(void *ctx, uint32_t *path, unsigned *vol)
{
    (void)ctx;
    uint32_t k = port_crit_enter();
    unsigned d = play_depth;
    if (play_known) for (unsigned i = 0; i < d; i++) path[i] = play_path[i];
    else if ((d = player_st.folder_name[0] != 0) != 0) path[0] = player_name_hash(player_st.folder_name);
    *vol = player_st.vol;
    port_crit_exit(k);
    return (int)d;
}
/* the playing (or paused) track's embedded picture, for the UI's cover (BRS_PIC) */
static int playing_pic(void *ctx, struct brapp_pic *p)
{
    (void)ctx;
    int t = -1;
    uint32_t f = 0;
    static struct player_track x;                /* off the browser task's stack */
    if (player_now(&t, &f, &x) <= 0 || !x.pic_kind || !x.pic_len) return -1;
    p->file = (struct fs_entry){ .attr = 0, .contiguous = x.contiguous, .cluster = x.cluster, .size = x.size };
    p->off = x.pic_off;
    p->len = x.pic_len;
    p->kind = x.pic_kind;
    p->vol = player_st.vol ? 1u : 0u;            /* BRS_ROOT's numbering: 1 the internal user volume */
    p->token = x.hash;
    return 0;
}

static uint32_t app_perms;                       /* the running app's */

static struct power power;
static void set_changed(void *ctx, uint16_t key)
{
    (void)ctx;
    hooks_setting(key);                          /* the optional parts */
    if (key == SET_K_VOL_LIMIT) player_cmd(PLAYER_VOL_LIMIT, set.v.vol_limit);   /* a louder volume comes down now */
    if (key == SET_K_SCREEN_OFF || key == SET_K_BACKLIGHT || key == SET_K_KEYMAP) policy_dirty = 1;
}

/* ---- the app's life ----------------------------------------------------------------------------------------- */
#define GUARD 64u
#define ARENA ((uint8_t *)CFG_BUF_AP30_PLAYER_ARENA_BASE + GUARD)
#define ARENA_SIZE (CFG_BUF_AP30_PLAYER_ARENA_SIZE - 2u * GUARD)
/* the internal flash: the UI app is read from the resource store of the slot the loader booted (services/res) */
#define IFLASH_DMA_CH 2u
static struct sd_card iflash, iflash_pio;       /* the same card: DMA into SYSRAM, PIO elsewhere */
static struct part_int0 ipm;                     /* the internal flash's slots and volumes */
static struct res_store store_r;
static int res_ok = RES_ENONE;
static uint32_t slot_lba;
static volatile uint32_t ifl_errs;
/* the internal flash's only reader is its block server: the app's loads (base task) and the modules' (player task)
   never overlap in the driver. DMAC1's reach into HIGHRAM0 is not established, so reads there go by PIO */
static struct blk_srv iblk;
static uint32_t s_iblk[256] __attribute__((aligned(8)));
static int ifl_dev(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    struct sd_card *c = dma_dst(dst) ? &iflash : &iflash_pio;
    return sd_read(c, lba, n, dst);
}
static int ifl_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (blk_read(&iblk, lba, n, dst)) { ifl_errs++; return -1; }
    return 0;
}
static int iread2(uint32_t lba, uint32_t n, void *dst) { return ifl_read(0, lba, n, dst); }
static const struct fs_share int_share = { vol_step, &iblk, ifl_dev, 0 };
#if CFG_AP30_PLAYER_INTERNAL_FILES
/* the only writes to a volume (fsw.c, volwr.c), a step of the block server's task. The driver's guard asks once more */
static int ifl_put(void *ctx, uint32_t lba, uint32_t n, const void *src)
{
    (void)ctx;
    return sd_write(dma_dst(src) ? &iflash : &iflash_pio, lba, n, src);
}
static struct volwr files = { .raw = ifl_put };
static int files_write(void *ctx, uint32_t lba, uint32_t n, const void *src) { (void)ctx; return volwr_write(&files, lba, n, src); }
static void files_stopping(void *ctx) { (void)ctx; files.shut = 1; }
static int files_busy(void *ctx) { (void)ctx; return files.busy; }
static struct svc_hook files_hook = { .stopping = files_stopping, .busy = files_busy };
#endif
static void ivol_up(void)
{
    if (!ipm.valid || ipm.user_end <= ipm.user) return;
    /* the user area holds an MBR with the FAT32 volume at +0x40 (storage.md), or a volume boot record itself */
    struct part_sd0 um;
    uint32_t n = ipm.user_end - ipm.user;
    __builtin_memset(&ivol, 0, sizeof ivol);     /* PMU-SRAM is not zeroed at boot */
    if (ifl_read(0, ipm.user, 1, sect) || !part_map_sd0(&um, (const uint8_t *)sect, n) ||
        fs_mount_shared(&ivol, &int_share, ifl_read, 0, ipm.user + um.start, um.sectors)) {
        log_msg("INTERNAL: NO VOLUME");
        return;
    }
#if CFG_AP30_PLAYER_INTERNAL_FILES
    iuser = um;
    files.start = ipm.user + um.start;
    files.sectors = um.sectors;
    hooks_add(&files_hook);
#endif
    ivol_ok = 1;
    pcfg.read2 = iread2;
    pcfg.vol[1] = &ivol;
    log_msg("INTERNAL VOLUME");
}
static int mod_read(void *ctx, unsigned i, uint32_t offset, void *dst, uint32_t n)
{
    (void)ctx;
    if (i >= NMODS || !mod_lba[i] || (offset | n) & 511u) return -1;
    return ifl_read(0, mod_lba[i] + offset / 512u, n / 512u, dst);
}

static void iflash_up(void)
{
    struct line l;
    if (sd_identify(&iflash, MSHC_EMMC)) { log_msg("INTERNAL FLASH: IDENTIFY FAILED"); return; }
    if (sd_set_width4(&iflash) == 0) {
        sd_set_clock(&iflash, 25000000u);
        if (sd_set_high_speed(&iflash) == 0) sd_set_clock(&iflash, 50000000u);
    }
    iflash.dma = 1;
    struct part_int0 *ip = &ipm;
    static uint32_t idb[256] __attribute__((aligned(8)));     /* IDB copy 0's first two sectors */
    if (sd_read(&iflash, 64, 2, idb) || !part_map_int0(ip, (const uint8_t *)idb, (const uint8_t *)idb + 512,
                                                        iflash.sectors)) {
        log_msg("INTERNAL FLASH: NO SLOT MAP");
        return;
    }
    iflash_pio = iflash;
    iflash_pio.dma = 0;
    if (blk_srv_start(&iblk, s_iblk, 256, 12, ifl_dev, 0)) { log_msg("INTERNAL FLASH: NO BLOCK SERVER"); return; }
    /* the slot the loader booted: PMU_SYS_REG3's low half (platform.md § Boot handoff) */
    uint32_t mark = PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu;
    slot_lba = mark == PMU_MARK_FW2 ? ip->fw2 : ip->fw1;
    res_ok = res_open(&store_r, ifl_read, 0, slot_lba, sect);
    for (unsigned i = 0; !res_ok && i < NMODS; i++) {
        struct res_blob b;
        if (res_find(&store_r, mod_res[i], &b, sect)) { log_msg("CODEC MODULE NOT IN THE SLOT"); continue; }
        mods[i].size = b.size;
        mod_lba[i] = b.lba;
    }
    l_init(&l); l_str(&l, mark == PMU_MARK_FW2 ? "BOOTED FW2" : mark == PMU_MARK_FW1 ? "BOOTED FW1" : "BOOT MARK ?");
    l_str(&l, ", STORE "); if (res_ok) { l_str(&l, "ERROR "); l_dec(&l, (uint32_t)-res_ok); }
    else { l_dec(&l, store_r.count); l_str(&l, " BLOBS"); }
    log_line(&l);
}
static volatile int app_running;
static uint32_t ends[3];                         /* the last three ends (ms), for the recovery rule */
static uint32_t nends, starts;
static volatile uint32_t load_us;

static const char *death_name(uint8_t d)
{
    static const char *const n[] = { "-", "EXIT", "FAULT", "STACK", "KILLED", "SYSCALL" };
    return d < 6u ? n[d] : "?";
}

/* design review K5 (decided 2026-12-24: once a boot): the first start of a boot checks the UI app's SHA-256; a later
   start (a restart) of the same store entry with the same header hash checks its bytes against the entry's CRC-32
   instead, which still catches a bad read: ~0.4 M cycles for the 35 KB app against ~3.2 M (ap30emu) */
static struct { uint32_t lba, size, crc; uint8_t sha[32]; uint8_t ok; } app_seen;
static int sha_same(const uint8_t *a) { for (int i = 0; i < 32; i++) if (a[i] != app_seen.sha[i]) return 0; return 1; }
static int start_app(void)
{
    k_time_t t0 = k_now();
    struct res_blob b;
    if (res_ok || res_find(&store_r, "ui.mapp", &b, sect)) { log_msg("UI APP: NOT IN THE SLOT"); return -1; }
    int32_t got = res_load(&store_r, &b, ARENA, ARENA_SIZE);   /* straight into the arena: no other copy */
    if (got < 0) { log_msg(got == RES_ESIZE ? "UI APP TOO BIG" : "UI APP: READ ERROR"); return -1; }
    uint32_t len = (uint32_t)got;
    const struct mapp_header *hd = (const struct mapp_header *)ARENA;
    unsigned fl = 0;
    if (app_seen.ok && app_seen.lba == b.lba && app_seen.size == b.size && app_seen.crc == b.crc &&
        len >= sizeof *hd && sha_same(hd->sha256)) {
        if (res_verify(&b, ARENA)) { log_msg("UI APP: CRC MISMATCH"); return -1; }
        fl = APP_PLACE_TRUSTED;                  /* these bytes are the ones hashed at this boot's first start */
    }
    struct app_image img;
    int e = app_place_ex(ARENA, ARENA_SIZE, len, SYS_ABI_VERSION, &img, fl);
    if (e == APP_LOAD_OK && !fl) {
        app_seen.lba = b.lba; app_seen.size = b.size; app_seen.crc = b.crc;
        for (int i = 0; i < 32; i++) app_seen.sha[i] = img.h.sha256[i];
        app_seen.ok = 1;
    }
    load_us = (uint32_t)((k_now() - t0) / K_TICKS_PER_US);
    struct line l; l_init(&l);
    l_str(&l, "UI APP "); l_dec(&l, len); l_str(&l, " B READ + PLACED IN "); l_dec(&l, load_us); l_str(&l, " US");
    log_line(&l);
    if (e != APP_LOAD_OK) { l_init(&l); l_str(&l, "UI APP REFUSED: "); l_str(&l, app_load_error(e)); log_line(&l); return -1; }
    img.start->win_w = DISP_W;
    img.start->win_h = DISP_H;
    img.start->perms = img.h.perms;
    app_perms = img.h.perms;
    struct k_task_def td = { .name = "app", .entry = (void (*)(void *))img.entry, .arg = img.start,
                             .stack = img.stack, .stack_words = img.stack_words, .prio = 5 };
    struct k_user_def u = { .region_base = img.region_base, .region_size = img.region_size, .owner = &t_base,
                            .owner_bits = BIT_APP_END, .guard = GUARD };
    inapp_clear(&ina);
    if (!k_task_create_user(&t_app, &td, &u)) { log_msg("UI TASK CREATE FAILED"); return -1; }
    uint32_t g = appsrv_grant(&srv, &t_app, img.h.perms) | appsrv_grant(&srv_brs, &t_app, img.h.perms);   /* (the
                                                    fonts are on srv_brs) */
    appsrv_set_front(&srv, &t_app);
    appsrv_set_front(&srv_brs, &t_app);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, (img.h.flags & MAPP_F_FULLSCREEN) ? &t_app : 0);
    brapp_reset(&bra);
    sysapp_app(&sysa, img.h.id, MAPP_ID_LEN);
    l_init(&l); l_str(&l, "UI APP STARTED, GRANTED "); l_hex(&l, g); log_line(&l);
    app_running = 1;
    starts++;
    return 0;
}

/* the system's own screens (the lease is gone): the console font over the frame buffer */
static void base_screen(const char *title, const char *why)
{
    disp_wait();
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0);
    disp_text(60, 90, title, 0xFFFFu, 0, 2);
    disp_text(60, 120, why, 0xC618u, 0, 1);
    disp_flush();
    disp_wait();
}

static const struct ui_thm *(*card_theme)(void *buf);        /* a part's: the chosen theme's file, or NULL */
void ap30_card_theme(const struct ui_thm *(*fn)(void *buf)) { card_theme = fn; }
/* the start-up and the power-off screen (munix/ui_card.h): the chosen theme file's, else the built-in theme's. Only while no app runs: the copy is read into the app's arena */
static void card_screen(enum ui_card kind)
{
    const struct ui_thm *file = 0;
    int at = set.v.theme < UI_THEMES ? set.v.theme : 0;
    _Static_assert(CFG_BUF_AP30_PLAYER_ARENA_SIZE >= UI_THM_MAX, "a theme file in the arena");
    if (card_theme) file = card_theme((void *)CFG_BUF_AP30_PLAYER_ARENA_BASE);
    int b = file ? ui_thm_base(file, ui_themes, UI_THEMES) : -1;
    if (b >= 0) at = b; else file = 0;
    struct ui_canvas c;
#if BOARD_DISPLAY_FB_COLUMNS_RTL
    ui_canvas_columns_rtl(&c, disp_fb(), DISP_W, DISP_H);
#else
    ui_canvas_rows(&c, disp_fb(), DISP_W, DISP_H, DISP_W);
#endif
    disp_wait();
    ui_card(&c, &ui_themes[at], file, kind, ui_tab->name, -1);
    disp_touch(0, DISP_W - 1);
    disp_flush();
}

static void recovery_screen(void)
{
    struct line l; l_init(&l);
    l_str(&l, "BATTERY "); l_dec(&l, input_battery_mv()); l_str(&l, " MV  HOLD POWER: OFF");
    base_screen("UI STOPPED", l.s);
    for (uint32_t i = log_head > 8u ? log_head - 8u : 0, y = 150; i < log_head; i++, y += 9)
        disp_text(50, (int)y, logbuf[i % LOG_N], 0x8410u, 0, 1);
    disp_flush();
}

static void app_ended(void)
{
    app_running = 0;
    k_cap_revoke_all(&t_app);
    appsrv_set_front(&srv, 0);
    appsrv_set_front(&srv_brs, 0);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, 0);
    brapp_reset(&bra);
    struct line l; l_init(&l);
    l_str(&l, "UI APP END: "); l_str(&l, death_name(t_app.death));
    if (t_app.death == K_DEATH_FAULT) { l_str(&l, " PC "); l_hex(&l, t_app.fault_pc); }
    log_line(&l);
    uint32_t t = now_ms();
    ends[nends % 3u] = t;
    nends++;
    if (nends >= 3u && t - ends[nends % 3u] < 60000u) {     /* 3 ends within 60 s: stop trying */
        log_msg("UI APP: 3 ENDS IN 60 S, RECOVERY");
        recovery_screen();
        return;
    }
    base_screen("UI RESTARTED", death_name(t_app.death));
    k_sleep(600u * MS);
    (void)start_app();
}

/* an app asked (svc_system.h): the base task does it (power_off), the app waits for a reply that never comes */
static volatile int power_req;
static void sys_power_off(void *c)
{
    (void)c;
    power_req = 1;
    for (;;) k_sleep(1000u * MS);
}

static volatile uint8_t stay_req;
static void sys_stay_paused(void *c) { (void)c; stay_req = 1; k_signal(&t_base, BIT_INPUT); }

/* ---- input to the app ----------------------------------------------------------------------------------------- */
static uint8_t app_key(uint8_t k)
{
    switch (k) {
    case KEY_UP: return APP_KEY_UP;
    case KEY_DOWN: return APP_KEY_DOWN;
    case KEY_LEFT: return APP_KEY_LEFT;
    case KEY_RIGHT: return APP_KEY_RIGHT;
    case KEY_A: return APP_KEY_A;
    case KEY_B: return APP_KEY_B;
    case KEY_SELECT: return APP_KEY_FN;
    case KEY_START: return APP_KEY_PLAY;
    default: return 0;
    }
}
static uint8_t app_type(uint8_t t)
{
    return t == INPUT_PRESS ? APP_IN_PRESS : t == INPUT_LONG ? APP_IN_LONG : t == INPUT_REPEAT ? APP_IN_REPEAT
                                                                                              : APP_IN_RELEASE;
}

/* ---- power: the screen, the clock, the battery (services/power) -------------------------------------------------- */
static int usb_present(void) { return board_usb_power(); }
static unsigned clk_level;
static void set_clock(unsigned level)            /* T14's switch: core A's divider and APB, the PLL untouched */
{
    static const uint8_t divs[3] = { 1, 2, 4 }, apbs[3] = { 3, 2, 1 };
    if (level == clk_level) return;
    clk_level = level;
    rk_dma_pause(SD_DMA_CH, 1);
    rk_dma_pause(IFLASH_DMA_CH, 1);
    (void)rk_clk_core_div(divs[level], apbs[level]);
    rk_dma_pause(IFLASH_DMA_CH, 0);
    rk_dma_pause(SD_DMA_CH, 0);
    sys_hz = rk_clk_sys_hz();
    input_set_core_hz(sys_hz);
}
/* the backlight (peripherals.md § 1.6, UI backlog B-4): PWM0 channel 0 on GPIO2_A4 at 15 kHz, as stock. Its DUTY
   is the off time (M4 DI-6: dark from 950 per mille on). The Backlight setting 5..100 % is an on-time of
   10..100 %; 100 % is the pin high as a GPIO (no PWM clock), off the pin low. Set again after a clock change (the
   period is counted in APB clocks). */
static int bl_lit;
static void bl_set(int on)
{
    bl_lit = on;
    board_backlight(on ? (backlight_pct ? backlight_pct : 1u) : 0);
}
static void h_backlight(int on) { bl_set(on); }
static void h_panel_sleep(int on) { disp_wait(); board_screen_sleep(on); }
static void h_hold(int hold) { dispapp_hold(&dispa, hold); }
static volatile int usb_on;                     /* the USB device is up: core A keeps its clock (the controller's AHB) */
static volatile int usb_pc;                     /* a computer configured it */
static void h_clock_low(int low)
{
    set_clock(low && !usb_on ? 2u : 0u);
    if (bl_lit) bl_set(1);                       /* its period for the new APB clock */
}
static void h_lowwake(int on) { input_set_lowwake(on || CFG_INPUT_LOWWAKE); }
static void h_changed(int off) { log_msg(off ? "SCREEN OFF" : "SCREEN ON"); }
static const struct pm_ops pm_ops = { h_backlight, h_panel_sleep, h_hold, h_clock_low, h_lowwake, h_changed };
static void pm_policy_from_settings(void)
{
    struct pm_policy p = pm_policy_default;
    p.off_after_ms = (uint32_t)set.v.screen_off_s * 1000u;   /* 0 = never */
    uint16_t own = settings_keys_set(&set.v);    /* with Play, Left, Right: the keys the user gave a player's action */
    for (uint8_t k = 1; k < 16u; k++)
        if (app_key(k) && ((own >> app_key(k)) & 1u)) p.pass_keys |= PM_KEY(k);
    pm_set_policy(&power.pm, &p);
}
/* the last step of both power-offs: dark, the hold released. USB power or a held Power key can keep the supply up:
   then it stays dark until Power is pressed anew, which starts it again */
static void drop_power(void) __attribute__((noreturn));
static void drop_power(void)
{
    bl_set(0);
    board_screen_sleep(1);
    system_power_off(input_power_down, hooks_off);
}

/* before the power goes: the volume, the settings and the place kept, as paused: a player switched on never starts the
   music by itself (after a crash or a reset it does go on, from the last saved place) */
static void keep_all(void)
{
    uint32_t t = now_ms();
    hooks_stopping();                            /* the services start no new writes */
    volume_track(t);                             /* a turn of the wheel since the last look */
    resume_track(t);
    if (set.v.res_flags & SET_RESUME_PLAYING) {
        set.v.res_flags &= (uint8_t)~SET_RESUME_PLAYING;
        set.resume_dirty = 1;
    }
    if (settings_flush(&set, t) < 0) log_msg("SETTINGS: NOT SAVED");
    hooks_keep();                                /* the optional parts' */
    for (int i = 0; hooks_busy() && i < 300; i++) k_sleep(1u * MS);   /* the one under way ends */
}

/* the cell is empty: stop the music, say so, then drop the power hold (stock order, peripherals.md 1.2) */
static void battery_off(const char *why) __attribute__((noreturn));
static void battery_off(const char *why)
{
    log_msg(why);
    if (app_running) { dispapp_revoke(&dispa); (void)k_task_kill(&t_app); }
    player_cmd(PLAYER_MUTE, 1);
    if (!player_st.paused) player_cmd(PLAYER_PAUSE, 0);
    keep_all();
    k_sleep(300u * MS);
    base_screen("BATTERY EMPTY", "");
    k_sleep(1000u * MS);
    drop_power();
}

/* the player switched off by its user: the music down, the place and the settings kept, the power-off screen */
static void power_off(void) __attribute__((noreturn));
static void power_off(void)
{
    log_msg("POWER OFF");
    if (app_running) { dispapp_revoke(&dispa); (void)k_task_kill(&t_app); }
    player_cmd(PLAYER_MUTE, 1);
    if (!player_st.paused) player_cmd(PLAYER_PAUSE, 0);
    keep_all();
    card_screen(UI_CARD_OFF);
    disp_wait();
    k_sleep(700u * MS);
    drop_power();
}

/* keys the policy lets through while the screen is off go to the player, not to the (sleeping) UI: the user's key
   actions, where they are the player's; Left and Right by themselves are the previous and the next track here */
static uint8_t off_down;                         /* the key that went down with the screen off, 0 none */
static void key_while_off(uint8_t key, uint8_t type)
{
    _Static_assert(INPUT_PRESS == 1 && INPUT_LONG == 2 && INPUT_SHORT_RELEASE == 4 && INPUT_LONG_RELEASE == 5, "ev");
    set.lock(set.lock_ctx);
    uint8_t a = settings_key_off(&set.v, &off_down, app_key(key), type);
    set.unlock(set.lock_ctx);
    switch (a) {
    case APP_KEY_PLAY: player_cmd(PLAYER_PAUSE, 0); break;
    case APP_KEY_RIGHT: case 17: player_cmd(PLAYER_NEXT, 0); break;
    case APP_KEY_LEFT: case 18: player_cmd(PLAYER_PREV, 0); break;
    case 19: player_cmd(PLAYER_SEEK, 1); break;
    case 20: player_cmd(PLAYER_SEEK, -1); break;
    case 21: player_cmd(PLAYER_MUTE, !player_st.muted); break;
    default: break;                              /* a menu's action has no meaning without the screen */
    }
}

/* ---- what the optional parts of this player ask of it (ap30_player.h) ------------------------------------------- */
uint32_t ap30_vol_blocks(unsigned v)
{
    if (v) return card_ok ? card.sectors : 0u;
    return ipm.valid && ipm.user_end > ipm.user ? ipm.user_end - ipm.user : 0u;
}
int ap30_vol_read(unsigned v, uint32_t lba, uint32_t n, void *buf)
{
    if (v) return blk_read(&blk, lba, n, buf);
    uint32_t end = ap30_vol_blocks(0);
    return lba > end || n > end - lba ? -1 : ifl_read(0, ipm.user + lba, n, buf);
}
uint32_t ap30_card_changes(void) { return card_changes; }
const uint32_t *ap30_flash_cid(void) { return iflash.cid; }
struct brapp *ap30_browser(void) { return &bra; }
struct settings *ap30_settings(void) { return &set; }
int ap30_own_area(struct cfg_io *io, uint32_t *lba)
{
#if CFG_AP30_PLAYER_FLASH_SETTINGS
    if (settings_flash) { *io = fio; *lba = part_munix_base(&ipm); return 1; }
#endif
    (void)io; (void)lba;
    return 0;
}
struct fs_vol *ap30_card(void) { return &bvol; }
struct fs_vol *ap30_internal(fsw_write_fn *write)
{
#if CFG_AP30_PLAYER_INTERNAL_FILES
    if (write) *write = files_write;
#else
    if (write) *write = 0;
#endif
    return ivol_ok ? &ivol : 0;
}
const struct part_int0 *ap30_map(void) { return &ipm; }
struct plapp *ap30_player_app(void) { return &pla; }
int ap30_may_change(const struct k_task *t) { return t != &t_app || (app_perms & MAPP_P_PLAYER); }
int ap30_keys_in_use(void) { return keys_in_use(now_ms()); }
int ap30_playing_song(struct player_track *x, uint32_t *path, unsigned *depth, struct fs_vol **v, uint16_t *c_track)
{
    uint32_t f = 0;
    unsigned vol = 0;
    int t = -1;
    if (player_now(&t, &f, x) <= 0) return 0;
    *depth = (unsigned)where_playing(0, path, &vol);
    *v = vol ? (ivol_ok ? &ivol : 0) : bra.vol[0];
    uint32_t k = port_crit_enter();
    int ok = *v && pla.page.file_hash == x->hash && pla.page.folder_id == player_st.folder_id &&
             (!play_known || play_folder == player_st.folder_id);
    *c_track = pla.page.c_track;
    port_crit_exit(k);
    return ok;
}
int ap30_card_read(void) { return card_ok; }
struct fs_dir *ap30_dir(void) { return (struct fs_dir *)CFG_BUF_AP30_PLAYER_RESUMEDIR_BASE; }
const struct res_store *ap30_slot(void) { return res_ok ? 0 : &store_r; }
const struct pl_status *ap30_status(void) { return &pla.page; }
int ap30_computer(void) { return usb_pc; }
void ap30_playing_folder(const uint32_t *path, unsigned depth, uint32_t id)
{
    uint32_t k = port_crit_enter();
    for (unsigned i = 0; i < depth && i < SET_RES_DEPTH; i++) play_path[i] = path[i];
    play_depth = depth < SET_RES_DEPTH ? depth : SET_RES_DEPTH;
    play_known = 1;
    play_folder = id;
    port_crit_exit(k);
}
void ap30_play_lists(const struct ap30_lists *l)
{
    lists = *l;
    pcfg.list_rows = l->rows;
    pcfg.list_open = l->open;                    /* last: what the player looks at */
    pla.library = l->request;
}
int ap30_dsp_add(const struct player_dsp *stage)
{
    if (player_up || pcfg.ndsp >= COREB_DSP_STAGES) return -1;
    dsp[pcfg.ndsp++] = stage;
    return 0;
}
void ap30_can(uint32_t bits) { sysapp_can(&sysa, bits); }
void ap30_log(const char *text) { log_msg(text); }
void ap30_usb_state(int up, int computer)
{
    usb_on = up;                                 /* first: no clock drop from here on */
    usb_pc = computer;
    if (up) set_clock(0);
}
void ap30_before_loader(int dark)
{
    if (dark) { bl_set(0); return; }
    if (app_running) { dispapp_revoke(&dispa); (void)k_task_kill(&t_app); }
    player_cmd(PLAYER_MUTE, 1);
}

/* ---- the base ------------------------------------------------------------------------------------------------- */
/* the apps' system page: the battery, USB, the screen, the uptime */
static void system_page(uint32_t t, unsigned resume_in)
{
    struct sysapp_now n = { (uint16_t)power.bat.mv, power.bat.level, power.bat.charging, power.bat.warned,
                            (uint8_t)(usb_pc ? SYSI_USB_PC : usb_present() ? SYSI_USB_CHARGER : SYSI_USB_NONE),
                            (uint8_t)!pm_is_off(&power.pm), t / 1000u, read_errs + ifl_errs, (uint8_t)resume_in };
    sysapp_update(&sysa, &n);
}

/* the panel's start takes about 0.26 s, nearly all of it waiting: a task of its own (the app's struct, and its stack in
   the app's arena: free until that starts), so the storage and the settings come up beside it */
static void panel_entry(void *arg)
{
    (void)arg;
    board_screen_init();
    k_signal(&t_base, BIT_PANEL);
}
static const struct k_task_def panel_def = { "panel", panel_entry, 0, (uint32_t *)CFG_BUF_AP30_PLAYER_ARENA_BASE, 256, 11 };

static void base_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);
    k_task_create(&t_app, &panel_def);
    rk_dmac1_init();
    mshc_use_dma_for(MSHC_SDMMC, (int)SD_DMA_CH);
    mshc_use_dma_for(MSHC_EMMC, (int)IFLASH_DMA_CH);   /* their own channels: the two are read from two tasks */
    mshc_sleep_while_waiting(1);
    mshc_set_presence(MSHC_SDMMC, slot_has_card);   /* a card pulled during a read: known in ms, not at its limit */
    iflash_up();                                 /* first: the flash store (option flash_settings) needs it */
#if CFG_AP30_PLAYER_FLASH_SETTINGS
    settings_open_flash();
#endif
    backlight_pct = set.v.backlight;
    system_phase(0x10);
    if (blk_srv_start(&blk, s_blk, 256, 12, card_read, &card)) log_msg("SD: NO BLOCK SERVER");
    int card_err = card_up();
    ivol_up();
    uint32_t got_panel = 0;
    while (!(got_panel & BIT_PANEL)) { (void)k_wait(BIT_PANEL, 100u * MS, &got_panel); k_wd_checkin(); }
    while (t_app.state != K_EXITED) k_sleep(1u * MS);
    disp_init((uint16_t *)CFG_BUF_AP30_PLAYER_FB_BASE, DISP_DMA_CH, 13);
    int cell_ok = power_start(&power, &pm_ops, &pm_policy_default);
    pm_policy_from_settings();
    if (!cell_ok) {
        bl_set(1);
        battery_off("BATTERY TOO LOW TO START");
    }
    parts_start(PART_EARLY);
    card_screen(UI_CARD_BOOT);                   /* until the UI's first frame */
    uint32_t card_t = now_ms();
    if (!card_err || ivol_ok) player_start(!card_err);
    else log_msg("NO VOLUME: THE PLAYER WAITS FOR A CARD");
    card_seen = slot_has_card();
    brapp_init(&bra, &srv_brs, card_err ? 0 : &bvol, ivol_ok ? &ivol : 0);
    brapp_pictures(&bra, playing_pic, 0);
    parts_start(PART_READY);                     /* the optional ones: favourites, font and theme files, USB */
    parts_start(PART_LATE);
    br_second_chunk(&bra.br, (struct br_chunk *)CFG_BUF_AP30_PLAYER_BRCHUNK_BASE);   /* F-004: two chunks kept */
    system_phase(0x11);
    while (now_ms() - card_t < SCREEN_SHOWN_MS) k_sleep(1u * MS);
    bl_set(1);                                   /* the stored Backlight setting, on a finished picture */
    system_page(now_ms(), 0);                    /* before the UI starts: it draws nothing until it reads "screen on" */
    plapp_update(&pla);                          /* and its first picture has the volume and the track */
    (void)start_app();
    uint32_t chord_t0 = 0, last_page = 0, last_sys = 0, wheel_mode = 0;
    struct plug plug = { 0 };
    unsigned resume_in = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT | BIT_APP_END, 50u * MS, &got);
        k_wd_checkin();
        uint32_t t = now_ms();
        card_watch(t);
        /* USB power arrives: the output is silent for some seconds (M-044), so the music waits for it, whoever starts it */
        if (stay_req) {
            stay_req = 0;
            if (plug_stay(&plug, t) == PLUG_PAUSE && !player_st.paused) player_cmd(PLAYER_PAUSE, 0);
        }
        int pd = plug_tick(&plug, usb_present(), player_st.out_on, player_st.paused, !player_st.card_out, t);
        if (pd == PLUG_PAUSE && !player_st.paused) { log_msg("USB POWER: PAUSED"); player_cmd(PLAYER_PAUSE, 0); }
        if (pd == PLUG_RESUME && player_st.paused) { log_msg("USB POWER: ON AGAIN"); player_cmd(PLAYER_PAUSE, 0); }
        if (got & BIT_APP_END) { app_ended(); chord_t0 = 0; continue; }
        struct input_event e;
        while (input_get(&e)) {
            key_t = t;
            unsigned pk = e.key == INPUT_KEY_POWER ? PM_KEY_POWER : e.key;
            if (pk == PM_KEY_POWER && (e.type == INPUT_PRESS || e.type == INPUT_SHORT_RELEASE) &&
                plug_ghost(&plug, e.type == INPUT_PRESS, e.t_ms)) continue;   /* no one's press (M-045) */
            if (e.key == KEY_START && plug_late_play(&plug, e.type == INPUT_PRESS, e.t_ms)) continue;       /* M-050 */
            int was_off = pm_is_off(&power.pm);
            if (pm_key(&power.pm, pk, e.type, t) != PM_PASS) continue;   /* Power, a waking press, or held back */
            if (was_off) { key_while_off(e.key, e.type); continue; }
            off_down = 0;
            uint8_t k = app_key(e.key);
            if (app_running && k && !input_power_down())     /* the chord (Power + B) stays with the system */
                inapp_push(&ina, k, app_type(e.type), 0, e.t_ms);
        }
        set.lock(set.lock_ctx);
        wheel_mode = set.v.wheel;
        set.unlock(set.lock_ctx);
        int32_t w = input_wheel_take();
        if (w) key_t = t;
        if (w && pm_wheel(&power.pm, w, t) == PM_PASS) {
            if (wheel_mode && app_running && !pm_is_off(&power.pm)) inapp_push(&ina, APP_KEY_WHEEL, APP_IN_TURN, (int16_t)w, t);
            else player_cmd(PLAYER_VOLUME, (int)w);  /* volume mode: the system turns it, UI or not (§ 4) */
        }
        if (app_running) {                          /* the kill chord: Power + B held 1 s (§ 5.5) */
            if (input_power_down() && input_key_down() == KEY_B) {
                if (!chord_t0) chord_t0 = t ? t : 1u;
                if (t - chord_t0 >= 1000u) {
                    dispapp_revoke(&dispa);
                    int r = k_task_kill(&t_app);
                    struct line l; l_init(&l); l_str(&l, "KILL CHORD: "); l_str(&l, r == K_OK ? "STOPPED" : "REFUSED");
                    log_line(&l);
                    chord_t0 = 0;
                }
            } else chord_t0 = 0;
        }
        hooks_run(t);
        if (t - last_page >= 100u) {                /* the player's status page, at most every 100 ms */
            hooks_status();
            plapp_update(&pla);
            volume_track(t);
            last_page = t;
        }
        if (policy_dirty) {
            policy_dirty = 0;
            pm_policy_from_settings();
            backlight_pct = set.v.backlight;
            if (bl_lit) bl_set(1);               /* a new Backlight setting shows at once */
        }
        unsigned pe = power_step(&power, t);
        if (power_req || (pe & POWER_HELD)) {
            pm_screen(&power.pm, 1, t);          /* the power-off screen shows, whatever the screen was doing */
            power_off();
        }
        if (pe & POWER_LOW) log_msg("BATTERY LOW");
        if (pe & POWER_EMPTY) battery_off("BATTERY EMPTY: POWER OFF");
        if (t - last_sys >= 500u || plug_resume_in_s(&plug, t) != resume_in) {
            resume_in = plug_resume_in_s(&plug, t);
            system_page(t, resume_in);
            resume_track(t);
            (void)settings_poll(&set, t, keys_in_use(t));
            last_sys = t;
        }
    }
}

/* ---- start ----------------------------------------------------------------------------------------------------- */
/* srv: 1.5 KiB (2.5 KiB until 2026-12-25). ap30emu, the deepest use seen: 468 bytes (browsing, a card swap, MP3 and
   FLAC playback; k_stack_unused); the 1 KiB freed is the data region's headroom (design review D2) */
static uint32_t s_srv[384] __attribute__((aligned(8)));
static uint32_t s_brs[768] __attribute__((aligned(8)));
static uint32_t s_base[1024] __attribute__((aligned(8)));
static const struct k_task_def srv_def = { "srv", appsrv_task, &srv, s_srv, sizeof s_srv / 4u, 14 };
static const struct k_task_def brs_def = { "brs", appsrv_task, &srv_brs, s_brs, 768, 11 };
static const struct k_task_def base_def = { "base", base_entry, 0, s_base, 1024, 10 };

void firmware_start(uint32_t core_hz)
{
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    sys_hz = core_hz;
    port_user_init();
    k_sys_log = app_log;

#if !CFG_AP30_PLAYER_FLASH_SETTINGS
    settings_setup(cfg_open(&store, &io, 0, 8, 2) == CFG_FRESH, 0);   /* PMU-SRAM keeps it through a reset */
#endif                                           /* (the flash store opens in the base task, after iflash_up) */
    appsrv_init(&srv);
    appsrv_init(&srv_brs);
    dispapp_init(&dispa, &srv, APP_FB_COLUMNS_RTL, 0x30335041u /* "AP30" */, UI_TABLES_VERSION, &ui_tables_board);
    inapp_init(&ina, &srv);
    plapp_init(&pla, &srv, folder_of, &bra);
    plapp_where(&pla, where_playing, 0);
    setapp_init(&seta, &srv, &set, now_ms, set_changed, 0);
    sysapp_init(&sysa, &srv, sys_power_off, sys_policy, 0);
    sysa.stay_paused = sys_stay_paused;
    sysapp_versions(&sysa, MUNIX_KERNEL_VERSION, MUNIX_PRODUCT_VERSION);

    k_task_create(&t_srv, &srv_def);
    k_task_create(&t_brs, &brs_def);
    k_task_create(&t_base, &base_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(sys_hz, 24, &tm, &t_base, BIT_INPUT);
}
