/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T23: the UI as an app (specs services.md § 9, § 12 step 5; D-031). The base owns the hardware and the services;
 * the UI app (products/ap30-player/ui: its shell with the scene) is bundled in the image, placed into the app arena at boot and run as
 * an unprivileged task with six capabilities, served by services/appsrv:
 *   display (the frame-buffer lease, the shared UI tables, flushes of up to 4 rectangles), input (the keys; the
 *   wheel too when the Wheel setting says lists), player (the M8b engine, folder from the browser), music (the folder
 *   browser over the microSD, its own server task: it reads the card), settings (a RAM-only store: nothing is written
 *   to the flash), system (battery, the screen policy, the state the app keeps across a restart).
 * Part 1: the app replays T21's script through the lease (launch argument "bench") and shows the mean draw and flush
 * time per kind of step; A goes on. Part 2: the UI over the card's folders, playing music.
 * The base keeps Power, the volume wheel (in volume mode) and the kill chord Power + B held 1 s. When the app ends
 * (a fault, the kill chord) the base says so, reads the app again and restarts it with its kept state; after 3 ends
 * within 60 s it shows the recovery screen instead.
 *
 * Tasks: beat (20, heartbeat), player (16), srv (14: display, input, player, settings, system), disp (13, the
 * display's sender), blk (12, the card's reads), brs (11: the browser), base (10: input, status pages, the app's
 * life), app (5, user), idle.
 * Listening: headphones on the plug, NOT on the head; the level starts at -40 dB.
 * Never touched: any flash write (read-only storage driver), GPIO0_14, GPIO1_0 as GPIO.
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
#include "munix/ksys.h"
#include "munix/port.h"
#include "munix/port_user.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/fs.h"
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
#include "munix/battery.h"
#include "munix/ui.h"
#include "munix/appmem.h"
#include "munix/appsrv.h"
#include "munix/appsrv_disp.h"
#include "munix/appsrv_input.h"
#include "munix/appsrv_player.h"
#include "munix/appsrv_browser.h"
#include "munix/appsrv_settings.h"
#include "munix/appsrv_system.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_APP_END 2u
#define SD_DMA_CH 1u
#define DISP_DMA_CH 0u
static uint32_t sys_hz = 48000000u;
static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }

/* ---- PMU-SRAM record -------------------------------------------------------------------------------------------- */
#define PERSIST_MAGIC 0x54323342u                /* "T23B" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_T23_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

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
void k_sys_log_line(struct k_task *t, const char *text, uint32_t len)
{
    (void)t;
    struct line l;
    l_init(&l);
    for (uint32_t i = 0; i < len && l.n < LINE_CH; i++) l.s[l.n++] = text[i] >= ' ' && text[i] <= '~' ? text[i] : '?';
    l.s[l.n] = 0;
    log_line(&l);
}

/* ---- tasks -------------------------------------------------------------------------------------------------------- */
static struct k_task t_beat, t_srv, t_brs, t_base, t_app, t_player;
static void beat_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 200u * MS);
    for (;;) { k_sleep(10u * MS); k_wd_checkin(); }
}

/* ---- the card, the player ----------------------------------------------------------------------------------------- */
static struct sd_card card;
static struct fs_vol bvol;                       /* the browser's own (its own FAT cache) */
static uint32_t sect[128] __attribute__((aligned(8)));
static struct blk_srv blk;
static uint32_t s_blk[256] __attribute__((aligned(8)));
static volatile uint32_t read_errs;
static int card_read(void *ctx, uint32_t lba, uint32_t n, void *dst) { return sd_read((struct sd_card *)ctx, lba, n, dst); }
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (blk_read(&blk, lba, n, dst)) { read_errs++; return -1; }
    return 0;
}
/* the volume is shared: the player and this image read it from two tasks */
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share card_share = { vol_step, &blk, card_read, &card };
static int player_read(uint32_t lba, uint32_t n, void *dst) { return blk_read(&blk, lba, n, dst); }
static void plog(const char *s) { log_msg(s); }
static void pphase(uint32_t p) { phase(0x40u + p); }
/* the codec modules are not linked in: they live in the slot's resource store, as the AP30 player's, and are read on
   demand into core B's code slots (sizes and places filled in by iflash_up, before the player starts) */
#define NMODS 3u
static const char *const mod_res[NMODS] = { "wav.mmod", "flac.mmod", "mp3.mmod" };
static struct player_mod mods[NMODS];
static uint32_t mod_lba[NMODS];
static int mod_read(void *ctx, unsigned i, uint32_t offset, void *dst, uint32_t n);
#define STAGE_SECT 32u                           /* a feed step (as the AP30 player) */
_Static_assert(CFG_BUF_T23_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");
static struct player_cfg pcfg = {
    .read = player_read, .stage = (uint8_t *)CFG_BUF_T23_SECTORS_BASE, .stage_sect = STAGE_SECT, .folder = "MUSIC",
    .mods = mods, .nmods = NMODS, .mod_read = mod_read, .coreb_hz = 100000000u, .vol_level = 41, .log = plog, .phase = pphase, .start_idle = 1,
    .tracks = (void *)CFG_BUF_T23_TK_BASE, .ntracks = CFG_BUF_T23_TK_SIZE / PLAYER_TRACK_BYTES,
    .names = (char *)CFG_BUF_T23_POOL_BASE, .names_size = CFG_BUF_T23_POOL_SIZE,
    .runs = (struct fs_extent *)CFG_BUF_T23_RUNS_BASE, .nruns_max = CFG_BUF_T23_RUNS_SIZE / sizeof(struct fs_extent),
};
static uint32_t s_player[1536] __attribute__((aligned(8)));
static const struct k_task_def player_def = { "player", player_task, &pcfg, s_player, 1536, 16 };

static int card_up(void)
{
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { log_msg("NO MICROSD CARD"); return -1; }
    int e = sd_identify(&card, MSHC_SDMMC);
    if (!e && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    if (e) { log_msg("SD IDENTIFY FAILED"); return -1; }
    static struct part_sd0 m;
    if (sd_read(&card, 0, 1, sect) || !part_map_sd0(&m, (const uint8_t *)sect, card.sectors)) {
        log_msg("SD: NO VOLUME");
        return -1;
    }
    if (blk_srv_start(&blk, s_blk, 256, 12, card_read, &card) || fs_mount_shared(&bvol, &card_share, dev_read, 0, m.start, m.sectors)) {
        log_msg("SD: NO VOLUME");
        return -1;
    }
    pcfg.vol[0] = &bvol;
    k_task_create(&t_player, &player_def);
    return 0;
}

/* ---- settings: a RAM-only store (nothing is written to the flash) ------------------------------------------------ */
#define ram_disk ((uint8_t *)CFG_BUF_T23_RAMDISK_BASE)
_Static_assert(CFG_BUF_T23_RAMDISK_SIZE >= 16u * 512u, "settings disk");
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
#define store (*(struct cfg_store *)CFG_BUF_T23_CFGSTORE_BASE)
_Static_assert(CFG_BUF_T23_CFGSTORE_SIZE >= sizeof(struct cfg_store), "settings store");
static struct settings set;
static uint32_t set_crit;
static void set_lock(void *c) { (void)c; set_crit = port_crit_enter(); }
static void set_unlock(void *c) { (void)c; port_crit_exit(set_crit); }

/* ---- the servers ---------------------------------------------------------------------------------------------- */
static struct appsrv srv, srv_brs;
static struct dispapp dispa;
static struct inapp ina;
static struct plapp pla;
#define bra (*(struct brapp *)CFG_BUF_T23_BRAPP_BASE)   /* in PMU-SRAM (NOLOAD: brapp_init clears it) */
_Static_assert(CFG_BUF_T23_BRAPP_SIZE >= sizeof(struct brapp), "browser");
static struct setapp seta;
static struct sysapp sysa;
static volatile uint32_t backlight_pct = 60, screen_off_s = 30;
static void sys_power_off(void *c, int loader);
static void sys_policy(void *c, uint32_t off_s, uint32_t bl)
{
    (void)c;
    screen_off_s = off_s;
    backlight_pct = bl;
    uint8_t b = (uint8_t)bl;
    uint8_t o[2] = { (uint8_t)off_s, (uint8_t)(off_s >> 8) };
    (void)settings_put_key(&set, SET_K_BACKLIGHT, &b, 1, now_ms());   /* each takes the settings lock itself */
    (void)settings_put_key(&set, SET_K_SCREEN_OFF, o, 2, now_ms());
}
static int folder_of(void *ctx, const struct k_task *t, struct fs_entry *dir) { return brapp_folder(ctx, t, dir); }

/* ---- the app's life ----------------------------------------------------------------------------------------- */
#define GUARD 64u
#define ARENA ((uint8_t *)CFG_BUF_T23_ARENA_BASE + GUARD)
#define ARENA_SIZE (CFG_BUF_T23_ARENA_SIZE - 2u * GUARD)
static uint8_t arena_own[(ARENA_SIZE + MEM_STEP - 1u) / MEM_STEP];     /* what the UI leaves of it is lent to it (munix/appmem.h) */
static struct appmem amem;
/* the internal flash: the UI app and the codec modules are read from the resource store of the slot the loader booted (services/res) */
#define IFLASH_DMA_CH 2u
static struct sd_card iflash;
static struct blk_srv iblk;                     /* two tasks read it: the base (the UI app) and the player (a codec) */
static uint32_t s_iblk[256] __attribute__((aligned(8)));
static struct res_store store_r;
static int res_ok = RES_ENONE;
static uint32_t slot_lba;
static volatile uint32_t ifl_errs;
static int ifl_dev(void *ctx, uint32_t lba, uint32_t n, void *dst) { return sd_read(ctx, lba, n, dst); }
static int ifl_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (blk_read(&iblk, lba, n, dst)) { ifl_errs++; return -1; }
    return 0;
}
static int mod_read(void *ctx, unsigned i, uint32_t offset, void *dst, uint32_t n)
{
    if (i >= NMODS || !mod_lba[i] || (offset | n) & 511u) return -1;
    return ifl_read(ctx, mod_lba[i] + offset / 512u, n / 512u, dst);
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
    static struct part_int0 pm;
    static uint32_t idb[256] __attribute__((aligned(8)));     /* IDB copy 0's first two sectors */
    if (sd_read(&iflash, 64, 2, idb) || !part_map_int0(&pm, (const uint8_t *)idb, (const uint8_t *)idb + 512,
                                                        iflash.sectors)) {
        log_msg("INTERNAL FLASH: NO SLOT MAP");
        return;
    }
    /* the slot the loader booted: PMU_SYS_REG3's low half (platform.md § Boot handoff) */
    uint32_t mark = PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu;
    slot_lba = mark == PMU_MARK_FW2 ? pm.fw2 : pm.fw1;
    if (blk_srv_start(&iblk, s_iblk, 256, 12, ifl_dev, &iflash)) { log_msg("INTERNAL FLASH: NO SERVER"); return; }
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
static int bench_done;

static const char *death_name(uint8_t d)
{
    static const char *const n[] = { "-", "EXIT", "FAULT", "STACK", "KILLED", "SYSCALL" };
    return d < 6u ? n[d] : "?";
}

static int start_app(void)
{
    k_time_t t0 = k_now();
    struct res_blob b;
    if (res_ok || res_find(&store_r, "ui.mapp", &b, sect)) { log_msg("UI APP: NOT IN THE SLOT"); return -1; }
    int32_t got = res_load(&store_r, &b, ARENA, ARENA_SIZE);   /* straight into the arena: no other copy */
    if (got < 0) { log_msg(got == RES_ESIZE ? "UI APP TOO BIG" : "UI APP: READ ERROR"); return -1; }
    uint32_t len = (uint32_t)got;
    struct app_image img;
    int e = app_place_ex(ARENA, ARENA_SIZE, len, SYS_ABI_VERSION, &img, APP_PLACE_GUARD(GUARD));
    load_us = (uint32_t)((k_now() - t0) / K_TICKS_PER_US);
    struct line l; l_init(&l);
    l_str(&l, "UI APP "); l_dec(&l, len); l_str(&l, " B READ + PLACED IN "); l_dec(&l, load_us); l_str(&l, " US");
    log_line(&l);
    if (e != APP_LOAD_OK) { l_init(&l); l_str(&l, "UI APP REFUSED: "); l_str(&l, app_load_error(e)); log_line(&l); return -1; }
    img.start->win_w = PANEL_W;
    img.start->win_h = PANEL_H;
    img.start->perms = img.h.perms;
    if (!bench_done && img.pool_size) {          /* T23 part 1, once per boot; read before the app gets anything from its pool */
        char *a = (char *)img.pool_base;
        a[0] = 'b'; a[1] = 'e'; a[2] = 'n'; a[3] = 'c'; a[4] = 'h'; a[5] = 0;
        img.start->arg = img.pool_base;
        img.start->arg_len = 5;
        bench_done = 1;
    }
    struct k_task_def td = { .name = "app", .entry = (void (*)(void *))img.entry, .arg = img.start,
                             .stack = img.stack, .stack_words = img.stack_words, .prio = 5 };
    struct k_user_def u = { .region_base = img.region_base, .region_size = img.region_size, .owner = &t_base,
                            .owner_bits = BIT_APP_END, .guard = GUARD };
    inapp_clear(&ina);
    if (!k_task_create_user(&t_app, &td, &u)) { log_msg("UI TASK CREATE FAILED"); return -1; }
    uint32_t g = appsrv_grant(&srv, &t_app, img.h.perms) | appsrv_grant(&srv_brs, &t_app, img.h.perms);
    appsrv_set_front(&srv, &t_app);
    appsrv_set_front(&srv_brs, &t_app);
    dispapp_window(&dispa, 0, 0, PANEL_W, PANEL_H, (img.h.flags & MAPP_F_FULLSCREEN) ? &t_app : 0);
    brapp_reset(&bra);
    sysapp_app(&sysa, img.h.id, MAPP_ID_LEN);
    appmem_start(&amem, &img, &t_app, arena_own, sizeof arena_own, 0);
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
    appmem_end(&amem);
    appsrv_set_front(&srv, 0);
    appsrv_set_front(&srv_brs, 0);
    dispapp_window(&dispa, 0, 0, PANEL_W, PANEL_H, 0);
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

static void sys_power_off(void *c, int loader)
{
    (void)c; (void)loader;
    log_msg("POWER OFF (APP)");
    base_screen("POWER OFF", "");
    k_sleep(300u * MS);
    gpio_write(BOARD_PIN_POWERHOLD, !BOARD_POWERHOLD_ACTIVE_HIGH);
    for (;;) k_sleep(1000u * MS);
}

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

/* ---- the base ------------------------------------------------------------------------------------------------- */
static struct bat bat;
static int usb_present(void) { return (GRF_REG(GRF_SOC_USB_STATUS) >> 1) & 1u; }
static void base_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    disp_init((uint16_t *)CFG_BUF_T23_FB_BASE, DISP_DMA_CH, 13);
    mshc_use_dma_for(MSHC_SDMMC, (int)SD_DMA_CH);
    mshc_use_dma_for(MSHC_EMMC, (int)IFLASH_DMA_CH);   /* their own channels: the two are read from two tasks */
    mshc_sleep_while_waiting(1);
    bat_init(&bat);
    phase(0x10);
    iflash_up();
    int card = card_up();
    brapp_init(&bra, &srv_brs, card ? 0 : &bvol, 0);
    phase(0x11);
    (void)start_app();
    uint32_t chord_t0 = 0, last_page = 0, last_sys = 0, wheel_mode = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT | BIT_APP_END, 50u * MS, &got);
        k_wd_checkin();
        uint32_t t = now_ms();
        if (got & BIT_APP_END) { app_ended(); chord_t0 = 0; continue; }
        struct input_event e;
        while (input_get(&e)) {
            uint8_t k = app_key(e.key);
            if (app_running && k && !input_power_down())     /* Power and the chord stay with the system */
                inapp_push(&ina, k, app_type(e.type), 0, e.t_ms);
        }
        set.lock(set.lock_ctx);
        wheel_mode = set.v.wheel;
        set.unlock(set.lock_ctx);
        int32_t w = input_wheel_take();
        if (w) {
            if (wheel_mode && app_running) inapp_push(&ina, APP_KEY_WHEEL, APP_IN_TURN, (int16_t)w, t);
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
        if (t - last_page >= 100u) {                /* the player's status page, at most every 100 ms */
            plapp_update(&pla);
            last_page = t;
        }
        if (t - last_sys >= 500u) {
            unsigned be = bat_sample(&bat, input_battery_mv(), usb_present(), t);
            if (be & BAT_EV_WARN) log_msg("BATTERY LOW");
            struct sysapp_now n = { (uint16_t)bat.mv, bat.level, bat.charging, bat.warned, usb_present(), 1,
                                    t / 1000u, 0, 0 };
            sysapp_update(&sysa, &n);
            (void)settings_poll(&set, t, 0);        /* RAM only here; takes the settings lock while it writes */
            last_sys = t;
        }
    }
}

/* ---- start ----------------------------------------------------------------------------------------------------- */
static uint32_t s_beat[128] __attribute__((aligned(8)));
static uint32_t s_srv[640] __attribute__((aligned(8)));
static uint32_t s_brs[768] __attribute__((aligned(8)));
static uint32_t s_base[1024] __attribute__((aligned(8)));
static const struct k_task_def beat_def = { "beat", beat_entry, 0, s_beat, 128, 20 };
static const struct k_task_def srv_def = { "srv", appsrv_task, &srv, s_srv, 640, 14 };
static const struct k_task_def brs_def = { "brs", appsrv_task, &srv_brs, s_brs, 768, 11 };
static const struct k_task_def base_def = { "base", base_entry, 0, s_base, 1024, 10 };

void rk_irq8_handler(void)
{
    record(0x10);
    REG32(NVIC_ICER(0)) = 1u << 8;
}

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF3Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x03C0u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);
    sys_hz = rk_clk_sys_hz();
    port_user_init();
    k_init();

    (void)cfg_open(&store, &io, 0, 8, 2);
    settings_load(&set, &store);
    set.v.theme = 2;                             /* the AP30 product's default: retro (D-029) */
    set.lock = set_lock;
    set.unlock = set_unlock;
    appsrv_init(&srv);
    appsrv_init(&srv_brs);
    dispapp_init(&dispa, &srv, APP_FB_COLUMNS_RTL, 0x30335041u /* "AP30" */, UI_TABLES_VERSION, &ui_tables_board);
    inapp_init(&ina, &srv);
    plapp_init(&pla, &srv, folder_of, &bra);
    setapp_init(&seta, &srv, &set, now_ms, 0, 0);
    sysapp_init(&sysa, &srv, sys_power_off, sys_policy, 0);

    k_task_create(&t_beat, &beat_def);
    k_task_create(&t_srv, &srv_def);
    k_task_create(&t_brs, &brs_def);
    k_task_create(&t_base, &base_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(sys_hz, 24, &tm, &t_base, BIT_INPUT);
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

/* a fault that is not a user task's own: record and reset */
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return;
    record(0x20u | (ipsr & 15u));
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    record(0x30u | ((ipsr - 16u) & 15u));
    cpu_system_reset();
}
