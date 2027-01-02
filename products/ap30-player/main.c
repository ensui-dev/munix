/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The AP30 player (specs architecture.md § 6.6, step 4; D-031 to D-033): the firmware's main program. It owns the
 * hardware and the services; the UI app (products/ap30-player/ui) is read from the booted slot's resource store and runs as an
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
 * Written: the internal flash inside MUNIX's own area (with the option inflash.files: files on its volume too), checked
 * by services/inflash; on the microSD, with the option cardslot.files, MUNIX's own files in its hidden folder. Never touched: GPIO0_14,
 * GPIO1_0 as GPIO.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "munix/confine.h"
#include "munix/kernel.h"
#include "munix/prio.h"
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
#include "munix/cardslot.h"
#include "munix/inflash.h"
#include "munix/part.h"
#include "munix/fs.h"
#include "munix/pager.h"
#include "munix/blk.h"
#include "munix/pace.h"
#include "munix/res.h"
#include "rknanod/pmu.h"
#include "munix/appmem.h"
#include "munix/apprun.h"
#include "munix/clock.h"
#include "munix/coreclk.h"
#include "munix/rk_coreb.h"
#include "munix/player.h"
#include "munix/disp.h"
#include "munix/settings.h"
#include "munix/cfgstore.h"
#include "name_px.h"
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
#include "munix/light.h"
#include "munix/mem.h"
#include "munix/volwr.h"
#include "ap30_player.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_APP_END 2u
#define BIT_PANEL   4u                           /* start-up only: the panel is ready and black */
#define SD_DMA_CH 1u
#define DISP_DMA_CH 0u
static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }

/* ---- the log (the app's SYS_LOG lines and the base's own) ------------------------------------------------------- */
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v) { char b[12]; l_str(l, con_dec(b, v, 1)); }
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
void k_sys_log_line(struct k_task *t, const char *text, uint32_t len)
{
    (void)t;
    struct line l;
    l_init(&l);
    l_str(&l, "APP: ");                         /* nothing an app writes looks like a line of the system's */
    for (uint32_t i = 0; i < len && l.n < LINE_CH; i++) l.s[l.n++] = text[i] >= ' ' && text[i] <= '~' ? text[i] : '?';
    l.s[l.n] = 0;
    log_line(&l);
}

/* ---- tasks -------------------------------------------------------------------------------------------------------- */
static struct k_task t_srv, t_brs, t_base, t_player;
static struct apprun app;                        /* the UI (munix/apprun.h); its task struct starts the panel first */

/* ---- the card, the player ----------------------------------------------------------------------------------------- */
/* DMAC1 reaches all of the memory (M3b, on the device): SYSRAM and PMU-SRAM, HIGHRAM */
static int dma_dst(const void *dst) { uintptr_t a = (uintptr_t)dst; return a - 0x03000000u < 0xA0000u || a - 0x01000000u < 0x60000u; }
static struct fs_vol bvol;                       /* the microSD's volume, shared (D-037): its FAT window belongs to the card's
                                                    block server */
static uint32_t sect[128] __attribute__((aligned(8)));
static struct blk_srv blk;
static uint32_t s_blk[256] __attribute__((aligned(8)));
static volatile uint32_t read_errs;
static int slot_has_card(void) { return gpio_read(BOARD_PIN_CARD_DETECT) == 0; }
static const struct cardslot_conf slot_conf = { .host = MSHC_SDMMC, .in_slot = slot_has_card, .dma_ok = dma_dst, .ms = now_ms, .log = log_msg,
                                .more = &blk.more, .sect = sect };
static struct cardslot slot;
/* the internal flash: the firmware's files, the user's volume, MUNIX's own area (services/inflash) */
static const struct inflash_conf infl_conf = { .host = MSHC_EMMC, .dma_ok = dma_dst, .log = log_msg, .sect = sect };
static struct inflash infl;
static int settings_flash;                       /* the settings are kept there: the own area may be written */
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (blk_read(&blk, lba, n, dst)) { read_errs++; return -1; }
    return 0;
}
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share card_share = { vol_step, &blk, cardslot_read, &slot };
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
static int blob_read(void *ctx, const char *name, void *dst, uint32_t max);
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
    .read = player_read, .vol = { &bvol, 0 }, .dead = &slot.dead,
    .stage = (uint8_t *)CFG_BUF_AP30_PLAYER_SECTORS_BASE, .stage_sect = STAGE_SECT, .folder = "MUSIC",
    .mods = mods, .nmods = NMODS, .mod_read = mod_read, .res_read = blob_read, .dsp = dsp, .ndsp = 0, .coreb_hz = 100000000u, .accel_mode = COREB_ACC_HIFI, .vol_level = 41, .log = plog,
    .phase = pphase, .start_idle = 1, .hushed = &system_hushed,
    .page_keys = (struct pg_key *)CFG_BUF_AP30_PLAYER_PAGEKEYS_BASE,
    .page_counts = (uint16_t *)(CFG_BUF_AP30_PLAYER_PAGEKEYS_BASE + PAGE_KEYS * sizeof(struct pg_key)),
    .npage_keys = PAGE_KEYS,
    .tracks = (void *)CFG_BUF_AP30_PLAYER_TK_BASE, .ntracks = CFG_BUF_AP30_PLAYER_TK_SIZE / PLAYER_TRACK_BYTES,
    .names = (char *)CFG_BUF_AP30_PLAYER_POOL_BASE, .names_size = CFG_BUF_AP30_PLAYER_POOL_SIZE,
    .runs = (struct fs_extent *)CFG_BUF_AP30_PLAYER_RUNS_BASE,
    .nruns_max = CFG_BUF_AP30_PLAYER_RUNS_SIZE / sizeof(struct fs_extent),
};
/* 4 KiB (6 until 2026-12-28): 2,624 bytes at most in ap30emu (two minutes of random keys over FAT32 cards with WAV, MP3
   and FLAC, a computer connected), 2,700 worked out from the code (looking through an exFAT folder for the next song) */
static const struct k_task_def player_def = { "player", player_task, &pcfg, (uint32_t *)CFG_BUF_AP30_PLAYER_STACK_BASE,
                                               CFG_BUF_AP30_PLAYER_STACK_SIZE / 4u, K_PRIO_SOUND };

static void resume_lookup(int card);
static int card_attach(void);
static int vol_busy(unsigned vol);
static int card_present(void) { return cardslot_reader(&slot); }
static volatile uint8_t player_up;
static volatile uint8_t card_trouble;            /* ap30_card_trouble */
static int card_told(int e) { card_trouble = !e ? AP30_CARD_NONE : slot.answers ? AP30_CARD_UNKNOWN : AP30_CARD_SILENT; return e; }
/* the identified card's volume; with the option cardslot.files, files may be written on it from here on */
static int card_mount(void)
{
    if (!slot.ok || fs_mount_shared(&bvol, &card_share, dev_read, 0, slot.map.start, slot.map.sectors)) return -1;
#if CARDSLOT_FILES
    (void)cardslot_writable(&slot);
#endif
    return 0;
}
/* the card at boot, or one put in while the player does not read it (base task): identified and mounted */
static int card_up(void)
{
    if (!slot_has_card()) { log_msg("NO MICROSD CARD"); return -1; }
    if (card_told(cardslot_identify(&blk) || card_mount())) { log_msg("SD: NO VOLUME"); return -1; }
    return 0;
}
/* the internal user volume (part 2 of the slot map), the player's volume 1: mounted at boot */
#define ivol (*(struct fs_vol *)CFG_BUF_AP30_PLAYER_IVOL_BASE)
_Static_assert(CFG_BUF_AP30_PLAYER_IVOL_SIZE >= sizeof(struct fs_vol), "internal volume");
#define ivol_ok (infl.user.valid)
static int iread2(uint32_t lba, uint32_t n, void *dst);
static void ivol_up(void);
/* the player, once a volume is there: on the resume point's volume if it has one, else the card, else internal */
static void player_start(int card)
{
    resume_lookup(card);
    pcfg.card_present = card_present;
    pcfg.card_attach = card_attach;
    pcfg.busy = vol_busy;
    player_up = 1;
    k_task_create(&t_player, &player_def);
}

/* ---- settings: a RAM-only store (nothing is written to the flash) ------------------------------------------------ */
#define ram_disk ((uint8_t *)CFG_BUF_AP30_PLAYER_RAMDISK_BASE)
#define RAM_SLOTS 2u
#define RAM_SLOT_SECT 2u
_Static_assert(CFG_BUF_AP30_PLAYER_RAMDISK_SIZE >= RAM_SLOTS * RAM_SLOT_SECT * 512u, "settings disk");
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
        set.v.theme = ui_themes[0].id;           /* the first of the product's list; a kept store keeps its own */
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
/* after iflash_up: the store on the flash, or the RAM store when the map is invalid or the flash cannot be opened */
static void settings_open_flash(void)
{
    struct cfg_io own;
    uint32_t lba;
    int rc = inflash_own(&infl, &own, &lba) ? cfg_open(&store, &own, lba, PART_CFG_SLOTS, PART_CFG_SLOT_SECT) : -1;
    if (rc == CFG_OK || rc == CFG_FRESH) {
        settings_setup(rc == CFG_FRESH, 1);
        settings_flash = 1;
        log_msg(rc == CFG_FRESH ? "SETTINGS: FLASH, FRESH" : "SETTINGS: FLASH");
    } else {
        settings_setup(cfg_open(&store, &io, 0, RAM_SLOTS, RAM_SLOT_SECT) == CFG_FRESH, 0);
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
    k_wd_checkin();                              /* (walk_late: from here) */
    const struct set_values *v = &set.v;
    /* within the limit (the settings see to it), but no start is loud by itself: more than -20 dB is chosen anew */
    pcfg.vol_level = v->vol_level < SET_VOL_LIMIT_DEF ? v->vol_level : (int)SET_VOL_LIMIT_DEF;
    pcfg.vol_limit = v->vol_limit;
    pcfg.repeat = v->repeat;
    pcfg.start_vol = card ? 0u : 1u;             /* without a resume point: the card if there is one */
    /* the resume point's volume (settings: 1 the microSD, 0 the internal user volume), if it is there */
    struct fs_vol *rv = v->res_volume == 1u ? (card ? &bvol : 0) : (ivol_ok ? &ivol : 0);
    if (!v->res_name || !rv) return;
    pcfg.start_vol = v->res_volume == 1u ? 0u : 1u;
    struct fs_dir *dp = (struct fs_dir *)CFG_BUF_AP30_PLAYER_RESUMEDIR_BASE;   /* before anyone else runs (ap30_dir) */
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
    /* after a fault, the watchdog or a power loss (boots 1: nothing was kept) the music waits for Play too */
    pcfg.resume_paused = system_last()->boots < 2u || system_last()->code != SYS_END_NONE || !(v->res_flags & SET_RESUME_PLAYING);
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

/* every 100 ms: the choice of Repeat, and the volume (also set before the first track, or with no card); a lowered one is stored 0.5 s after its
   last change (settings.h), which half-second looks would double */
static void volume_track(uint32_t t)
{
    static int last_vol = -1;
    if (!player_st.state) return;                /* the player has not taken the stored volume yet */
    uint8_t repeat = (uint8_t)player_st.repeat;
    if (set.v.repeat != repeat) {                /* (the player begins with the stored one, before its state says so) */
        set.lock(set.lock_ctx);
        set.v.repeat = repeat;
        set.unlock(set.lock_ctx);
        settings_changed(&set, t);
    }
    if (!player_st.output && player_st.vol_level != last_vol) {          /* (by cable: the other output's is its part's) */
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
/* every half second, while something is (or was) playing: the place and the state. All of one song: 0 = the list's part
   isn't there yet, nothing is stored */
static int resume_track(uint32_t t)
{
    static int last_t = -1, last_paused = -1;
    int tr = -1;                                 /* its place in the folder */
    uint32_t f = 0;
    static struct player_track x;                /* off the stack */
    if (player_st.state != 1 || player_now(&tr, &f, &x) <= 0) return 1;
    const uint32_t *list = 0;                    /* (without the part: none, and an old one is forgotten) */
    int kept = lists.kept ? lists.kept(&list) : 1;
    if (kept < 0) return 0;
    int event = tr != last_t || player_st.paused != last_paused;     /* a track change or pause: written soon */
    last_t = tr;
    last_paused = player_st.paused;
    uint32_t own;
    unsigned depth;
    const uint32_t *path = ap30_playing_where(&own, &depth);
    settings_resume_path(&set, t, path, depth);
    if (kept) settings_resume_src(&set, t, list);
    settings_resume(&set, t, player_st.vol ? 0u : 1u,        /* settings: 0 the internal user volume, 1 the microSD */
                    depth ? path[depth - 1] : player_name_hash(""), x.hash, f, !player_st.paused, event);
    return 1;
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
static struct light light;                       /* the brightness: the setting, one on trial (munix/light.h) */
#define LIGHT_AT_START 70u                       /* after a saved 0 */
static volatile uint32_t screen_off_s = 30;
static volatile int policy_dirty;                /* the screen-off time changed: the base task applies it */
static void sys_power_off(void *c, int loader);
static void sys_light_try(void *c, uint32_t bl, uint32_t ms, int keep)
{
    (void)c;
    light_try(&light, bl, ms, now_ms());         /* first: the light of `keep` doesn't show */
    if (keep < 0) return;
    uint8_t b = (uint8_t)keep;
    light_saved(&light, b);
    (void)settings_put_key(&set, SET_K_BACKLIGHT, &b, 1, now_ms());
}
static void sys_policy(void *c, uint32_t off_s, uint32_t bl)
{
    (void)c;
    light_choose(&light, bl);
    screen_off_s = off_s;
    uint8_t b = (uint8_t)bl;
    uint8_t o[2] = { (uint8_t)off_s, (uint8_t)(off_s >> 8) };
    (void)settings_put_key(&set, SET_K_BACKLIGHT, &b, 1, now_ms());   /* each takes the settings lock itself */
    (void)settings_put_key(&set, SET_K_SCREEN_OFF, o, 2, now_ms());
    policy_dirty = 1;
}
/* ---- card swaps: the browser, the player and USB follow the card ---------------------------------------------- */
static volatile uint32_t card_changes;           /* the card came or went: for whoever shows it elsewhere (USB) */
static int card_seen;                            /* the slot as the base task last saw it */
/* the request that still reads the browser's volume ends; on a slow card that takes its time: 5 s of it are no hang */
static void browser_drain(void)
{
    for (uint32_t i = 0; brapp_busy(&bra); i++) {
        if (i < 1000u) k_wd_checkin();
        k_sleep(5u * MS);
    }
}
/* the browser's volume on the card now (or gone): taken from the browser, its requests drained, remounted */
static int browser_remount(void)
{
    brapp_volume(&bra, 0, 0);
    browser_drain();
    return card_mount();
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
static volatile uint8_t parts_up;                /* every part is started */
static int card_attach(void)
{
    if (!parts_up) return -1;                    /* the parts still look for their files on the old view, in the base task,
                                                    with the same directory buffer: the player asks again in a moment */
    int e = card_told(cardslot_identify(&blk) || browser_remount());
    if (!e) folder_again();
    if (slot.ok && !e) { brapp_volume(&bra, 0, &bvol); hooks_card(1); }   /* (after folder_again: the
                                                    directory buffer is free again) */
    card_changes++;
    log_msg(e ? "MICROSD IN: NO VOLUME" : "MICROSD IN");
    return e ? -1 : 0;
}
/* the base task, every pass: a card pulled is gone for everyone at once; a card put in with the player running is
   the player's to attach (card_attach), without one the base attaches it and starts the player */
static uint32_t card_since, card_wait;           /* a card to attach, when it is time (card_since 0: none) */
static void card_again(void)                     /* it gave no answer: once more, later and later, as each try holds this task up */
{
    if (card_trouble != AP30_CARD_SILENT) return;
    card_since = now_ms() | 1u;
    card_wait = card_wait < 16000u ? 4u * card_wait : 32000u;
}
static void card_watch(uint32_t t)
{
    int in = cardslot_in(&slot, CARDSLOT_SYSTEM);
    if (in != card_seen) {
        card_seen = in;
        card_since = t | 1u;
        card_wait = 500u;
        card_trouble = in ? AP30_CARD_NEW : AP30_CARD_NONE;
        if (!in) {
            cardslot_gone(&slot);
            brapp_volume(&bra, 0, 0);
            hooks_card(0);                       /* the optional parts */
            fs_unmount_shared(&bvol);            /* (what is open on it: FS_ESTALE) */
            card_changes++;
            cardslot_released(&slot);
            log_msg("MICROSD OUT");
        }
        return;
    }
    /* a card in: the base's to attach when the player is not reading the card (not started, or on the internal
       volume); otherwise the player's (card_attach) */
    if (in && card_since && (int32_t)(t - card_since) >= (int32_t)card_wait && (!player_up || player_st.vol)) {
        card_since = 0;
        if (player_up) {                         /* the browser may be reading the card's old view: take it first */
            brapp_volume(&bra, 0, 0);
            browser_drain();
        }
        if (card_up() == 0) {                    /* (slot.ok set by the identify) */
            if (!player_up) player_start(1);
            else if (player_st.vol && !player_count()) player_to_card();
            brapp_volume(&bra, 0, &bvol);
            hooks_card(1);
            card_changes++;
            log_msg("MICROSD IN");
        } else {
            card_again();
        }
    }
}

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


static struct power power;
static void set_changed(void *ctx, uint16_t key)
{
    (void)ctx;
    hooks_setting(key);                          /* the optional parts */
    if (key == SET_K_VOL_LIMIT)                  /* a louder volume comes down now; Bluetooth never goes above its own limit */
        player_cmd(PLAYER_VOL_LIMIT, player_st.output && set.v.vol_limit > SET_VOL_LIMIT_DEF ? (int)SET_VOL_LIMIT_DEF : set.v.vol_limit);
    if (key == SET_K_SCREEN_OFF || key == SET_K_BACKLIGHT || key == SET_K_KEYMAP) policy_dirty = 1;
}

/* ---- the app's life ----------------------------------------------------------------------------------------- */
#define GUARD 64u
#define ARENA ((uint8_t *)CFG_BUF_AP30_PLAYER_ARENA_BASE + GUARD)
#define ARENA_SIZE (CFG_BUF_AP30_PLAYER_ARENA_SIZE - 2u * GUARD)
_Static_assert(CFG_RES_UI_MAPP_RESERVE == 2u * GUARD, "the build counts with the same guards (arena_reserve)");
_Static_assert(CFG_BUF_AP30_PLAYER_FB_SIZE >= DISP_FB_BYTES, "frame buffer");
/* the internal flash: the UI app is read from the resource store of the slot the loader booted (services/res) */
#define IFLASH_DMA_CH 2u
static uint32_t s_iblk[256] __attribute__((aligned(8)));
static int iread2(uint32_t lba, uint32_t n, void *dst) { return inflash_read(&infl, lba, n, dst); }
#if INFLASH_FILES || CARDSLOT_FILES              /* switching off: the write under way ends, no other begins */
static void files_stopping(void *ctx)
{
    (void)ctx;
#if INFLASH_FILES
    infl.vol.shut = 1;
#endif
#if CARDSLOT_FILES
    slot.vol.shut = 1;
#endif
}
static int files_busy(void *ctx)
{
    (void)ctx;
    int busy = 0;
#if INFLASH_FILES
    busy |= infl.vol.busy;
#endif
#if CARDSLOT_FILES
    busy |= slot.vol.busy;
#endif
    return busy;
}
static struct svc_hook files_hook = { .stopping = files_stopping, .busy = files_busy };
#endif
static void ivol_up(void)
{
    if (inflash_mount(&infl, &ivol)) return;
    pcfg.read2 = iread2;
    pcfg.vol[1] = &ivol;
    log_msg("INTERNAL VOLUME");
}
static int mod_read(void *ctx, unsigned i, uint32_t offset, void *dst, uint32_t n)
{
    (void)ctx;
    if (i >= NMODS || !mod_lba[i] || (offset | n) & 511u) return -1;
    return inflash_file_read(&infl, mod_lba[i] + offset / 512u, n / 512u, dst);
}
/* a sound stage for core B, once at each start of it; dst is the sector buffer too */
static int blob_read(void *ctx, const char *name, void *dst, uint32_t max)
{
    (void)ctx;
    struct res_blob b;
    return infl.files_err || res_find(&infl.files, name, &b, dst) ? -1 : (int)res_load(&infl.files, &b, dst, max);
}

static struct apprun_conf app_conf;
static void iflash_up(void)
{
    struct line l;
    infl.conf = &infl_conf;                      /* (set here: as an initialiser it would put the struct into .data) */
    if (inflash_up(&infl, s_iblk, 256, K_PRIO_STORAGE)) return;
    /* the slot the loader booted: PMU_SYS_REG3's low half (platform.md § Boot handoff) */
    uint32_t mark = PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu;
    int err = inflash_slot(&infl, mark == PMU_MARK_FW2);
    app_conf.files = err ? 0 : &infl.files;
    for (unsigned i = 0; !err && i < NMODS; i++) {
        struct res_blob b;
        if (res_find(&infl.files, mod_res[i], &b, sect)) { log_msg("CODEC MODULE NOT IN THE SLOT"); continue; }
        mods[i].size = b.size;
        mod_lba[i] = b.lba;
    }
    l_init(&l); l_str(&l, mark == PMU_MARK_FW2 ? "BOOTED FW2" : mark == PMU_MARK_FW1 ? "BOOTED FW1" : "BOOT MARK ?");
    l_str(&l, ", STORE "); if (err) { l_str(&l, "ERROR "); l_dec(&l, (uint32_t)-err); }
    else { l_dec(&l, infl.files.count); l_str(&l, " BLOBS"); }
    log_line(&l);
}
/* what the arena has left behind the UI: it gets pieces while it needs them and gives them back (munix/appmem.h) */
static uint8_t arena_own[(ARENA_SIZE + MEM_STEP - 1u) / MEM_STEP];
static struct appmem amem;
static void app_clear(void) { inapp_clear(&ina); }
void (*ap30_app_starts)(const struct app_image *img);
static uint32_t app_started(const struct app_image *img, struct k_task *t)
{
    if (ap30_app_starts) ap30_app_starts(img);
    uint32_t g = appsrv_grant(&srv, t, img->h.perms) | appsrv_grant(&srv_brs, t, img->h.perms);  /* (the fonts are on
                                                    srv_brs) */
    appsrv_set_front(&srv, t);
    appsrv_set_front(&srv_brs, t);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, (img->h.flags & MAPP_F_FULLSCREEN) ? t : 0);
    brapp_reset(&bra);
    sysapp_app(&sysa, img->h.id, MAPP_ID_LEN);
    appmem_start(&amem, img, t, arena_own, sizeof arena_own, 0);
    return g;
}
/* asked once the app has ended: nothing works for it any more, and all it could borrow is back. Its own pieces are freed
   here, not before: a service may still have been writing to one. What then is missing the base holds */
static int served(void)
{
    if (srv.busy || srv_brs.busy) return 1;
    appmem_end(&amem);
    return !appmem_clear(&amem);
}
static struct apprun_conf app_conf = { .name = "ui.mapp", .vm = "wasmvm.mapp", .arena = ARENA, .arena_size = ARENA_SIZE, .guard = GUARD, .sect = sect,
    .w = DISP_W, .h = DISP_H, .prio = K_PRIO_APP, .owner = &t_base, .owner_bits = BIT_APP_END, .log = log_msg,
    .clear = app_clear, .started = app_started, .served = served, .written = CFG_AP30_PLAYER_CHECKED_APPS ? rk_dma_writes : 0 };      /* (0: no checked apps) .files: once the slot is read (iflash_up) */

/* ---- the frame buffer while the screen is off (munix/mem.h) ------------------------------------------------------
   Released by the UI, all of it but its last 768 bytes goes to a pool, whose home owner is the screen. It is claimed back when
   the screen comes on, or when the base has something to show. */
#define BIT_FB 0x10000u
#define FB_LENT (DISP_FB_BYTES / MEM_STEP * MEM_STEP)
enum { FB_SCREEN = 1 };                         /* the pool's holders */
#define FB_BACK_MS 80u                          /* the light comes on 100 ms after a key at the latest, a full picture takes 15 */
static struct mem_pool fb_pool;
static uint8_t fb_own[FB_LENT / MEM_STEP];
static volatile uint8_t fb_asked, fb_got;
static void fb_got_it(void *c) { (void)c; fb_got = 1; k_signal(&t_base, BIT_FB); }
static void fb_spare(void)
{
    disp_lend();
    (void)mem_put(&fb_pool, FB_SCREEN, (void *)CFG_BUF_AP30_PLAYER_FB_BASE, FB_LENT);
}
/* the screen has its buffer (again), or it has been asked for (BIT_FB) */
static int fb_home(void)
{
    if (disp_fb()) return 1;
    if (!fb_asked) {
        fb_asked = 1;
        if (mem_claim(&fb_pool, FB_SCREEN, (void *)CFG_BUF_AP30_PLAYER_FB_BASE, FB_LENT) == 1) fb_got = 1;
    }
    if (!fb_got) return 0;
    fb_got = fb_asked = 0;
    disp_back((uint16_t *)CFG_BUF_AP30_PLAYER_FB_BASE);
    return 1;
}
/* the base draws by itself, now. 0: a borrower doesn't give back; then without a picture, but the device goes on */
static int fb_need(void)
{
    uint32_t got;
    if (fb_home()) return 1;
    log_msg("WAITING FOR THE SCREEN'S MEMORY");
    for (unsigned n = 0; n < 2u; n++) {          /* (the first may only find a bit left from before) */
        (void)k_wait(BIT_FB, 10u * FB_BACK_MS * MS, &got);
        k_wd_checkin();                          /* (two of these waits come close to the watchdog's 2 s) */
        if (fb_home()) return 1;
    }
    struct line l; l_init(&l);
    l_str(&l, "IT IS KEPT BY "); l_dec(&l, mem_waiting(&fb_pool)); log_line(&l);       /* (a bit per holder) */
    return 0;
}
static void fb_init(void)
{
    static const struct mem_holder who[] = { [FB_SCREEN] = { .got = fb_got_it } };
    mem_pool_init(&fb_pool, CFG_BUF_AP30_PLAYER_FB_BASE, FB_LENT, fb_own, who, sizeof who / sizeof who[0]);
    fb_pool.lend_ms = FB_BACK_MS;
    (void)mem_claim(&fb_pool, FB_SCREEN, (void *)CFG_BUF_AP30_PLAYER_FB_BASE, FB_LENT);
    dispa.spare = fb_spare;
}

/* the system's own screens (the lease is gone): the console font over the frame buffer */
static void base_screen(const char *title, const char *why)
{
    if (!fb_need()) return;
    disp_wait();
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0);
    disp_text(60, 90, title, 0xFFFFu, 0, 2);
    disp_text(60, 120, why, 0xC618u, 0, 1);
    disp_flush();
    disp_wait();
}

/* the start-up and the power-off screen: the name, in the chosen theme's colours */
_Static_assert(NAME_PX_X + NAME_PX_W <= DISP_W && NAME_PX_Y + NAME_PX_ROWS <= DISP_H, "the name on the screen");
static void name_screen(void)
{
    if (!fb_need()) return;
    const struct ui_theme *t = ui_theme_by_id(set.v.theme);
    disp_wait();
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, t->bg);
    int y = NAME_PX_Y;
    for (const uint8_t *p = name_px; *p; y += p[0], p += 2u + 2u * p[1])
        for (const uint8_t *r = p + 2; r < p + 2u + 2u * p[1]; r += 2)
            disp_fill(NAME_PX_X + r[0], y, NAME_PX_X + r[1] - 1, y + p[0] - 1, t->text);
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

static const struct ap30_apps *files_apps;       /* apps from files, a part's; NULL: the UI only */
void ap30_apps(const struct ap30_apps *a) { files_apps = a; }
struct apprun *ap30_app(void) { return &app; }

/* the UI. It can be refused, also while a service still works for the app before it: never an empty screen then */
static void ui_start(void) { if (apprun_start(&app)) recovery_screen(); }

static void app_ended(void)
{
    for (unsigned ch = 3; ch < 5u; ch++) rk_dma_abort(ch);     /* nobody's (0-2 above, 5 the player's): what an app of the image left there ends with it */
    int go = files_apps ? files_apps->ended(now_ms()) : apprun_ended(&app, now_ms()) == APPRUN_STOP ? AP30_NEXT_STOP : AP30_NEXT_AGAIN;     /* (its memory: served(), once no request uses it) */
    appsrv_set_front(&srv, 0);
    appsrv_set_front(&srv_brs, 0);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, 0);
    brapp_reset(&bra);
    if (go == AP30_NEXT_STOP) { recovery_screen(); return; }
    if (go == AP30_NEXT_FILE && files_apps->start() == 0) return;
    if (go == AP30_NEXT_AGAIN) {
        base_screen("UI RESTARTED", apprun_why(&app));
        k_sleep(600u * MS);
    }
    ui_start();
}

/* an app asked (svc_system.h): the base task does it (power_off), the app waits for a reply that never comes */
static volatile int power_req;                   /* 1 off, 2 to the boot loader */
static void (*to_loader)(int lit);
static void sys_power_off(void *c, int loader)
{
    (void)c;
    power_req = 1 + loader;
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
/* the backlight (peripherals.md § 1.6, UI backlog B-4): PWM0 channel 0 on GPIO2_A4 at 15 kHz, as stock. Its DUTY
   is the off time (M4 DI-6). The setting 1..100 % is even to the eye (munix/backlight.h), 0 dark;
   100 % is the pin high as a GPIO (no PWM clock), off the pin low. */
/* after the buffer was lent the light waits for the UI's first picture: about 15 ms in ap30emu, LIGHT_WAIT_MS at most */
#define LIGHT_WAIT_MS 100u
static uint8_t light_due;
static uint32_t light_due_t;
static void h_backlight(int on)
{
    light_due = on && !dispapp_drawn(&dispa);
    light_due_t = now_ms();
    if (!light_due) light_on(&light, on);
}
static void h_hold(int hold) { dispapp_hold(&dispa, hold); }
static struct k_clock_need need_screen, need_usb; /* somebody looks; the USB device is up (the controller's AHB) */
static volatile int usb_pc;                     /* a computer configured it */
static void h_clock_low(int low)
{
    (void)k_clock_need(&need_screen, low ? 0u : K_CLOCK_FULL);
}
static void h_lowwake(int on) { input_set_lowwake(on || CFG_INPUT_LOWWAKE); }
static uint8_t screen_news;                      /* off or on: the system page is due now, before the UI gets its buffer */
static void h_changed(int off) { screen_news = 1; log_msg(off ? "SCREEN OFF" : "SCREEN ON"); }
static const struct pm_ops pm_ops = { h_backlight, board_screen_sleep, h_hold, h_clock_low, h_lowwake, h_changed };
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
    light_on(&light, 0);
    board_screen_sleep(1);
    system_power_off(input_power_down, hooks_off);
}

/* before the power goes: the volume, the settings and the place kept, as paused: a player switched on never starts the
   music by itself (nor after a crash; after a plain reset it does go on, from the last saved place) */
/* Before the power goes: the write under way ends. Most take milliseconds; one may take as long as the card driver allows (3 s) */
static void writes_end(int most_ms)
{
    for (int i = 0; hooks_busy() && i < most_ms; i++) { k_sleep(1u * MS); k_wd_checkin(); }
}

static void keep_all(void)
{
    uint32_t t = now_ms();
    writes_end(1000);                            /* what had to wait for the music */
    hooks_stopping();                            /* the services start no new writes */
    for (int i = 0; !resume_track(t) && i < 30; i++) {       /* a song just begun; else the one before it stays stored */
        k_sleep(10u * MS);
        hooks_status();
    }
    volume_track(t);                             /* a turn of the wheel since the last look */
    if (set.v.res_flags & SET_RESUME_PLAYING) {
        set.v.res_flags &= (uint8_t)~SET_RESUME_PLAYING;
        set.resume_dirty = 1;
    }
    if (settings_flush(&set, t) < 0) log_msg("SETTINGS: NOT SAVED");
    hooks_keep();                                /* the optional parts' */
    writes_end(3200);
}

/* the music down, then the DAC and the amplifier, so that nothing clicks when their supply goes. The player's task may be in
   a card read or waiting for core B: then the power goes without it */
#ifndef AP30_SOUND_OFF_ORDER
#define AP30_SOUND_OFF_ORDER PLAYER_OFF_DAC_FIRST
#endif
static void sound_off(void)
{
    if (!player_up) return;
    player_cmd(PLAYER_OFF, AP30_SOUND_OFF_ORDER);
    for (int i = 0; !player_st.off && i < 900; i++) k_sleep(1u * MS);
}

/* the cell is empty: stop the music, say so, then drop the power hold (stock order, peripherals.md 1.2) */
static void battery_off(const char *why) __attribute__((noreturn));
static void battery_off(const char *why)
{
    log_msg(why);
    if (app.running) { dispapp_revoke(&dispa); (void)apprun_kill(&app); }
    sound_off();
    if (power.bat.mv >= BAT_WRITE_MV || !power.bat.mv) keep_all();             /* (0: unknown, the converter is silent) */
    else {
        log_msg("NOT SAVED: THE CELL IS TOO LOW");               /* (saved at the warning) */
        hooks_stopping();                        /* but a write that runs is not cut off */
        writes_end(3200);
    }
    k_sleep(300u * MS);
    base_screen("BATTERY EMPTY", "");
    k_sleep(1000u * MS);
    drop_power();
}

/* the player switched off by its user: the music down, the place and the settings kept, the power-off screen */
static void power_off(int loader) __attribute__((noreturn));
static void power_off(int loader)
{
    log_msg(loader ? "BOOT LOADER" : "POWER OFF");
    if (app.running) { dispapp_revoke(&dispa); (void)apprun_kill(&app); }
    sound_off();
    keep_all();
    if (loader) {
        base_screen("LOADER MODE", "LEAVE THE CABLE IN");
        if (fb_home()) { disp_text(60, 136, "TO GET OUT: HOLD POWER 8 S", 0xC618u, 0, 1); disp_flush(); }
    } else name_screen();
    disp_wait();
    if (light_due) light_on(&light, 1);          /* from a dark screen: the main loop, which would do it, is over */
    if (loader) { to_loader(1); for (;;) k_sleep(1000u * MS); }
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
    if (v) return slot.ok ? slot.card.sectors : 0u;
    return infl.up && infl.map.user_end > infl.map.user ? infl.map.user_end - infl.map.user : 0u;
}
int ap30_vol_read(unsigned v, uint32_t lba, uint32_t n, void *buf, uint32_t more)
{
    if (v) return blk_read_on(&blk, lba, n, buf, more);
    uint32_t end = ap30_vol_blocks(0);
    return lba > end || n > end - lba ? -1 : inflash_read(&infl, infl.map.user + lba, n, buf);
}
uint32_t ap30_card_changes(void) { return card_changes; }
const uint32_t *ap30_flash_cid(void) { return infl.card.cid; }
struct brapp *ap30_browser(void) { return &bra; }
struct settings *ap30_settings(void) { return &set; }
int ap30_own_area(struct cfg_io *io, uint32_t *lba)
{
    return settings_flash && inflash_own(&infl, io, lba);
}
struct fs_vol *ap30_card(void) { return &bvol; }
int ap30_card_trouble(void) { return card_trouble; }
#if CARDSLOT_FILES
fsw_write_fn ap30_card_write(void) { return cardslot_write; }
#else
fsw_write_fn ap30_card_write(void) { return 0; }
#endif
struct fs_vol *ap30_internal(fsw_write_fn *write)
{
    if (write) *write = inflash_writer(&infl);
    return ivol_ok ? &ivol : 0;
}
/* hand's ctx: the player's number of the volume */
static void pace_hand(void *ctx, struct pace_hand *h) { player_hand((unsigned)(uintptr_t)ctx, h); }
static struct pace pace_card = { .hand = pace_hand, .ctx = (void *)0 };
static struct pace pace_int = { .hand = pace_hand, .ctx = (void *)1, .known_us = 95000u };          /* (measured: M-061) */
static int vol_busy(unsigned vol) { return pace_busy(vol ? &pace_int : &pace_card, now_ms()); }
struct pace *ap30_pace(const struct fs_vol *v)
{
    static uint32_t seen;
    if (v == &ivol) {
        if (!infl.watch.fn) blk_watch(&infl.watch, pace_saw, &pace_int);
        return &pace_int;
    }
    if (!slot.watch.fn) blk_watch(&slot.watch, pace_saw, &pace_card);
    pace_card.write_us = slot.card.sectors > 0x4000000u ? PACE_WRITE_XC_US : 0u;     /* over 32 GB: SDXC */
    if (seen != card_changes) { seen = card_changes; pace_forget(&pace_card); }      /* maybe another card */
    return &pace_card;
}
const struct part_int0 *ap30_map(void) { return &infl.map; }
struct plapp *ap30_player_app(void) { return &pla; }
int ap30_may_change(const struct k_task *t) { return t != &app.task || (app.perms & MAPP_P_PLAYER); }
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
int ap30_card_read(void) { return slot.ok; }
struct fs_dir *ap30_dir(void) { return (struct fs_dir *)CFG_BUF_AP30_PLAYER_RESUMEDIR_BASE; }
const struct res_store *ap30_slot(void) { return infl.files_err ? 0 : &infl.files; }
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
    pla.soon = l->waiting;
}
int ap30_dsp_add(const struct player_dsp *stage)
{
    if (player_up || pcfg.ndsp >= COREB_DSP_STAGES) return -1;
    dsp[pcfg.ndsp++] = stage;
    return 0;
}
void ap30_can(uint32_t bits) { sysapp_can(&sysa, bits); }
void ap30_system_more(int32_t (*more)(const struct appsrv_caller *c, k_msg_t *m)) { sysa.more = more; }
void ap30_system_news(void) { appsrv_signal(&srv, APP_EV_SYSTEM); }
void ap30_log(const char *text) { log_msg(text); }
void ap30_usb_state(int up, int computer)
{
    (void)k_clock_floor(&need_usb, up ? K_CLOCK_FULL : 0u);
    usb_pc = computer;
}
void ap30_loader(void) { power_req = 2; k_signal(&t_base, BIT_INPUT); }
void ap30_loader_way(void (*way)(int lit)) { to_loader = way; ap30_can(SYSI_CAN_LOADER); }

/* ---- the base ------------------------------------------------------------------------------------------------- */
/* the apps' system page: the battery, USB, the screen, the uptime */
static void system_page(uint32_t t, unsigned resume_in)
{
    struct sysapp_now n = { (uint16_t)power.bat.mv, power.bat.level, power.bat.charging, power.bat.warned,
                            (uint8_t)(usb_pc ? SYSI_USB_PC : usb_present() ? SYSI_USB_CHARGER : SYSI_USB_NONE),
                            (uint8_t)!pm_is_off(&power.pm), t / 1000u, read_errs + infl.errors, (uint8_t)resume_in };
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
static const struct k_task_def panel_def = { "panel", panel_entry, 0, (uint32_t *)CFG_BUF_AP30_PLAYER_ARENA_BASE, 256, K_PRIO_WORK };

/* the base task looks for the resume point's folder and the font file: on a damaged card that may take for ever, and the
   watchdog would restart the player, each time anew. It gives up 1 s after it last checked in */
static int walk_late(void) { return k_self() == &t_base && k_now() - t_base.wd_last > 1000u * MS; }

static void base_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);
    fs_late = walk_late;
    k_task_create(&app.task, &panel_def);
    rk_dmac1_init();
    mshc_use_dma_for(MSHC_SDMMC, (int)SD_DMA_CH);
    mshc_use_dma_for(MSHC_EMMC, (int)IFLASH_DMA_CH);   /* their own channels: the two are read from two tasks */
    mshc_sleep_while_waiting(1);
    slot.conf = &slot_conf;
    mshc_set_presence(MSHC_SDMMC, slot_has_card);   /* a card pulled during a read: known in ms, not at its limit */
    iflash_up();                                 /* first: the flash store (option flash_settings) needs it */
#if CFG_AP30_PLAYER_FLASH_SETTINGS
    settings_open_flash();
#endif
    light_init(&light, board_backlight, set.v.backlight, LIGHT_AT_START);
    system_phase(0x10);
    if (blk_srv_start(&blk, s_blk, 256, K_PRIO_STORAGE, cardslot_read, &slot)) log_msg("SD: NO BLOCK SERVER");
    int card_err = card_up();
    ivol_up();
#if INFLASH_FILES || CARDSLOT_FILES
    hooks_add(&files_hook);
#endif
    uint32_t got_panel = 0;
    while (!(got_panel & BIT_PANEL)) { (void)k_wait(BIT_PANEL, 100u * MS, &got_panel); k_wd_checkin(); }
    while (app.task.state != K_EXITED) k_sleep(1u * MS);
    disp_init((uint16_t *)CFG_BUF_AP30_PLAYER_FB_BASE, DISP_DMA_CH, K_PRIO_SCREEN);
    fb_init();
    int cell_ok = power_start(&power, &pm_ops, &pm_policy_default);
    pm_policy_from_settings();
    if (!cell_ok) {
        light_on(&light, 1);
        battery_off("BATTERY TOO LOW TO START");
    }
    app.conf = &app_conf;
    k_confine_arena((uintptr_t)ARENA, ARENA_SIZE);
    parts_start(PART_EARLY);
    name_screen();                               /* until the UI's first frame */
    uint32_t card_t = now_ms();
    if (!card_err || ivol_ok) player_start(!card_err);
    else log_msg("NO VOLUME: THE PLAYER WAITS FOR A CARD");
    card_seen = slot_has_card();
    card_wait = 500u;
    if (card_err) card_again();
    brapp_init(&bra, &srv_brs, card_err ? 0 : &bvol, ivol_ok ? &ivol : 0);
    brapp_pictures(&bra, playing_pic, 0);
    k_wd_checkin();
    parts_start(PART_READY);                     /* the optional ones: favourites, font and theme files, USB */
    k_wd_checkin();
    parts_start(PART_LATE);
    parts_up = 1;
    br_second_chunk(&bra.br, (struct br_chunk *)CFG_BUF_AP30_PLAYER_BRCHUNK_BASE);   /* F-004: two chunks kept */
    system_phase(0x11);
    while (now_ms() - card_t < SCREEN_SHOWN_MS) k_sleep(1u * MS);
    light_on(&light, 1);                         /* the stored Backlight setting, on a finished picture */
    system_page(now_ms(), 0);                    /* before the UI starts: it draws nothing until it reads "screen on" */
    plapp_update(&pla);                          /* and its first picture has the volume and the track */
    ui_start();
    uint32_t chord_t0 = 0, last_page = 0, last_sys = 0, wheel_mode = 0;
    struct plug plug = { 0 };
    unsigned resume_in = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT | BIT_APP_END | BIT_FB, (light_due ? 2u : 50u) * MS, &got);
        k_wd_checkin();
        uint32_t t = now_ms();
        if (screen_news) { screen_news = 0; system_page(t, resume_in); }
        if (!dispa.held && !disp_fb() && fb_home()) dispapp_again(&dispa);
        if (light_due && (dispapp_drawn(&dispa) || t - light_due_t >= LIGHT_WAIT_MS)) {
            light_due = 0;
            light_on(&light, 1);
            if (!dispa.held) fb_need();
        }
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
            if (k == APP_KEY_FN && e.type == INPUT_PRESS && files_apps && files_apps->leave()) continue;     /* back to the UI */
            if (app.running && k && !input_power_down())     /* the chord (Power + B) stays with the system */
                inapp_push(&ina, k, app_type(e.type), 0, e.t_ms);
        }
        set.lock(set.lock_ctx);
        wheel_mode = set.v.wheel;
        set.unlock(set.lock_ctx);
        int32_t w = input_wheel_take();
        if (w) key_t = t;
        if (w && pm_wheel(&power.pm, w, t) == PM_PASS) {
            if (wheel_mode && inapp_wheel(&ina) && app.running && !pm_is_off(&power.pm)) inapp_push(&ina, APP_KEY_WHEEL, APP_IN_TURN, (int16_t)w, t);
            else player_cmd(PLAYER_VOLUME, (int)w);  /* the volume: the system's, but for an app that scrolls (§ 4) */
        }
        if (app.running) {                          /* the kill chord: Power + B held 1 s (§ 5.5) */
            if (input_power_down() && input_key_down() == KEY_B) {
                if (!chord_t0) chord_t0 = t ? t : 1u;
                if (t - chord_t0 >= 1000u) {
                    dispapp_revoke(&dispa);
                    int r = apprun_kill(&app);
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
        light_step(&light, t);
        sysa.page.light = (uint8_t)light_now(&light);
        if (policy_dirty) {
            policy_dirty = 0;
            pm_policy_from_settings();
            light_saved(&light, set.v.backlight);
        }
        unsigned pe = power_step(&power, t);
        if (power_req || (pe & POWER_HELD)) {
            pm_screen(&power.pm, 1, t);          /* the power-off screen shows, whatever the screen was doing */
            power_off(power_req > 1);
        }
        if (pe & POWER_LOW) {
            log_msg("BATTERY LOW");
            (void)resume_track(t);               /* the place, while there is enough left to write it */
            (void)settings_flush(&set, t);
        }
        if (pe & POWER_EMPTY) battery_off("BATTERY EMPTY: POWER OFF");
        if (t - last_sys >= 500u || plug_resume_in_s(&plug, t) != resume_in) {
            resume_in = plug_resume_in_s(&plug, t);
            system_page(t, resume_in);
            (void)resume_track(t);
            (void)settings_poll(&set, t, keys_in_use(t));
            last_sys = t;
        }
    }
}

/* ---- start ----------------------------------------------------------------------------------------------------- */
/* srv: 1.5 KiB (2.5 KiB until 2026-12-25). ap30emu, the deepest use seen: 468 bytes (browsing, a card swap, MP3 and
   FLAC playback; k_stack_unused); the 1 KiB freed is the data region's headroom (design review D2) */
static uint32_t s_brs[768] __attribute__((aligned(8)));
/* 2.5 KiB (4 until 2026-12-28): 1,384 bytes at most in the same runs, 1,600 worked out from the code (looking for theme
   files on an exFAT card) */
static uint32_t s_base[640] __attribute__((aligned(8)));
static const struct k_task_def srv_def = { "srv", appsrv_task, &srv, (uint32_t *)CFG_BUF_AP30_PLAYER_SRVSTACK_BASE,
                                            CFG_BUF_AP30_PLAYER_SRVSTACK_SIZE / 4u, K_PRIO_SERVER };
static const struct k_task_def brs_def = { "brs", appsrv_task, &srv_brs, s_brs, 768, K_PRIO_WORK };
static const struct k_task_def base_def = { "base", base_entry, 0, s_base, sizeof s_base / 4u, K_PRIO_MAIN };

void firmware_start(uint32_t core_hz)
{
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    port_user_init();

#if !CFG_AP30_PLAYER_FLASH_SETTINGS
    settings_setup(cfg_open(&store, &io, 0, RAM_SLOTS, RAM_SLOT_SECT) == CFG_FRESH, 0);   /* PMU-SRAM keeps it through a reset */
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
    sysa.light_try = sys_light_try;
    sysapp_versions(&sysa, MUNIX_KERNEL_VERSION, MUNIX_PRODUCT_TITLE, MUNIX_PRODUCT_VERSION, MUNIX_PRODUCT_VARIATION);

    k_task_create(&t_srv, &srv_def);
    k_task_create(&t_brs, &brs_def);
    k_task_create(&t_base, &base_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(core_hz, K_PRIO_INPUT, &tm, &t_base, BIT_INPUT);
    clock_points_hold(1u << SD_DMA_CH | 1u << IFLASH_DMA_CH);
    h_clock_low(0);                              /* before USB can say that it needs nothing */
}
