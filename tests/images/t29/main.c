/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T29: apps from the card. The home app (apps/appmenu) comes from the firmware's slot; it lists .munix/apps on the card and
 * the internal volume and opens one, which runs in its place (services/appsrv/apps). FN goes home, Power + B held for 1 s
 * stops whatever runs, Power held for 2 s switches off. An app made for it gets memory while it runs (services/appmem,
 * apps/memory); every 10 s the base wants 32 KiB of that for 2 s and says how long it took to get them. Reads only: the driver has no write code in this image. No sound.
 */
#include <stdint.h>
#include "config.h"
#include "rknanod/gpio.h"
#include "rknanod/pmu.h"
#include "munix/confine.h"
#include "munix/rk_dmac.h"
#include "munix/kernel.h"
#include "munix/ksys.h"
#include "munix/port.h"
#include "munix/port_user.h"
#include "munix/system.h"
#include "munix/board.h"
#include "munix/screen.h"
#include "munix/disp.h"
#include "munix/input.h"
#include "munix/power.h"
#include "munix/rk_mshc.h"
#include "munix/cardslot.h"
#include "munix/inflash.h"
#include "munix/appsrv_disp.h"
#include "munix/appsrv_input.h"
#include "munix/appsrv_apps.h"
#include "munix/appmem.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_END   2u
#define GUARD 64u
#define ARENA ((uint8_t *)CFG_BUF_T29_ARENA_BASE + GUARD)
#define ARENA_SIZE (CFG_BUF_T29_ARENA_SIZE - 2u * GUARD)
#define bra (*(struct brapp *)CFG_BUF_T29_BRAPP_BASE)    /* (brapp_init clears it) */
_Static_assert(CFG_BUF_T29_BRAPP_SIZE >= sizeof(struct brapp), "browser");
_Static_assert(CFG_BUF_T29_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }
static struct k_task t_base, t_srv, t_brs;
static struct apprun app;
static struct appsrv srv, srv_brs;               /* display and keys; what reads the card */
static struct dispapp dispa;
static struct inapp ina;
static struct appsapp apps;
static struct power power;

/* the last lines of the log, for the screen that says why nothing runs */
#define LOG_N 8u
static char lines[LOG_N][50];
static volatile uint32_t nlines;
static void log_n(const char *s, uint32_t n)
{
    uint32_t c = port_crit_enter(), k = 0;
    char *d = lines[nlines++ % LOG_N];
    for (; k < n && k < sizeof lines[0] - 1u && s[k]; k++) d[k] = s[k] >= ' ' && s[k] <= '~' ? s[k] : '?';
    d[k] = 0;
    port_crit_exit(c);
}
static void log_msg(const char *s) { log_n(s, sizeof lines[0]); }
void k_sys_log_line(struct k_task *t, const char *s, uint32_t n) { (void)t; log_n(s, n); }

/* ---- the card and the internal storage ------------------------------------------------------------------------------- */
static int dma_ok(const void *p) { uintptr_t a = (uintptr_t)p; return a >= 0x03000000u && a < 0x03090000u; }
static int in_slot(void) { return gpio_read(BOARD_PIN_CARD_DETECT) == 0; }
static uint32_t sect[128] __attribute__((aligned(8)));
static const struct cardslot_conf slot_conf = { .host = MSHC_SDMMC, .in_slot = in_slot, .dma_ok = dma_ok, .ms = now_ms,
                                                .log = log_msg, .sect = sect };
static const struct inflash_conf infl_conf = { .host = MSHC_EMMC, .dma_ok = dma_ok, .log = log_msg, .sect = sect };
static struct cardslot slot;
static struct inflash infl = { .conf = &infl_conf };
static struct blk_srv blk;
static uint32_t s_blk[256] __attribute__((aligned(8))), s_iblk[256] __attribute__((aligned(8)));
static struct fs_vol cvol, ivol;
static int card_rd(void *ctx, uint32_t lba, uint32_t n, void *dst) { (void)ctx; return blk_read(&blk, lba, n, dst); }
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share card_share = { vol_step, &blk, cardslot_read, &slot };
static int card_up(void)
{
    return cardslot_identify(&blk) || fs_mount_shared(&cvol, &card_share, card_rd, 0, slot.map.start, slot.map.sectors);
}
static void card_watch(uint32_t t)
{
    static uint32_t since;
    static int seen = -1;
    int in = cardslot_in(&slot, CARDSLOT_SYSTEM);
    if (seen < 0) seen = slot.ok ? 1 : 0;        /* (what the start found) */
    if (in != seen) {
        seen = in;
        since = t ? t : 1u;
        if (!in) {
            cardslot_gone(&slot);
            brapp_volume(&bra, 0, 0);
            fs_unmount_shared(&cvol);
            cardslot_released(&slot);
            log_msg("CARD OUT");
        }
    } else if (in && since && t - since >= 500u) {               /* the contacts have settled */
        since = 0;
        for (uint32_t i = 0; brapp_busy(&bra); i++) {            /* a request on a slow card takes its time: up to 5 s of */
            if (i < 1000u) k_wd_checkin();                       /* it are no hang */
            k_sleep(5u * MS);
        }
        if (card_up() == 0) { brapp_volume(&bra, 0, &cvol); log_msg("CARD IN"); }
    }
}

/* ---- memory between the app and the base -------------------------------------------------------------------------------- */
#define LENT 32768u
static uint8_t arena_own[(ARENA_SIZE + 1023u) / 1024u];
static struct appmem amem;
static uint32_t *lent, lent_t, lent_asked;       /* the base's piece; since when it has it, wants it (0: not) or had it */
static void lent_back(void)
{
    uint32_t bad = 0;
    if (!lent) return;
    for (uint32_t i = 0; i < LENT / 4u; i++) bad += lent[i] != ~i;
    if (bad) log_msg("BASE: ITS PIECE WAS WRITTEN TO");
    (void)mem_put(&amem.pool, APPMEM_BASE, lent, LENT);
    lent = 0;
}
static void lent_step(uint32_t t)
{
    if (!amem.task) { lent_t = t; lent_asked = 0; return; }
    if (lent) {
        if (t - lent_t >= 2000u) { lent_back(); lent_t = t; }
        return;
    }
    if (t - lent_t < 10000u) return;
    if (!(lent = mem_get(&amem.pool, APPMEM_BASE, LENT, MEM_SPARE))) {
        if (!lent_asked) { lent_asked = t; appmem_want(&amem, LENT); }
        else if (t - lent_asked >= 2000u) { log_msg("BASE: NO MEMORY"); appmem_want(&amem, 0); lent_asked = 0; lent_t = t; }
        return;
    }
    for (uint32_t i = 0; i < LENT / 4u; i++) lent[i] = ~i;
    uint32_t ms = lent_asked ? t - lent_asked : 0;
    char s[] = "BASE HAS 32 KIB AFTER 0000 MS";
    for (int i = 25; i > 21; i--, ms /= 10u) s[i] = (char)('0' + ms % 10u);
    log_msg(s);
    lent_asked = 0;
    lent_t = t;
}

/* ---- the app that runs ------------------------------------------------------------------------------------------------ */
static void app_clear(void)
{
    inapp_clear(&ina);
    disp_wait();
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0);  /* nothing of the one before stays */
    disp_flush();
}
static uint32_t app_started(const struct app_image *img, struct k_task *t)
{
    uint32_t g = appsrv_grant(&srv, t, img->h.perms) | appsrv_grant(&srv_brs, t, img->h.perms);
    appsrv_set_front(&srv, t);
    appsrv_set_front(&srv_brs, t);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, (img->h.flags & MAPP_F_FULLSCREEN) ? t : 0);
    brapp_reset(&bra);
    static const struct mem_holder who[] = { [APPMEM_APP] = APPMEM_HOLDER_APP, [APPMEM_BASE] = { 0 } };
    appmem_start(&amem, img, t, arena_own, sizeof arena_own, who);
    return g;
}
static int served(void) { return srv.busy || srv_brs.busy; }
static struct apprun_conf app_conf = {
    .name = "home.mapp", .vm = "wasmvm.mapp", .arena = ARENA, .arena_size = ARENA_SIZE, .guard = GUARD, .sect = sect, .w = DISP_W, .h = DISP_H,
    .prio = 5, .owner = &t_base, .owner_bits = BIT_END, .log = log_msg, .clear = app_clear, .started = app_started,
    .served = served, .written = rk_dma_writes, .bare = 1 };                /* a test of what native apps do; not for a player */

static void stopped_screen(void)
{
    disp_wait();
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0);
    disp_text(30, 40, "HOME APP STOPPED", 0xFFFFu, 0, 2);
    disp_text(30, 66, "A: TRY AGAIN   HOLD POWER: OFF", 0xC618u, 0, 1);
    for (uint32_t i = nlines > LOG_N ? nlines - LOG_N : 0, y = 90; i < nlines; i++, y += 12)
        disp_text(30, (int)y, lines[i % LOG_N], 0x8410u, 0, 1);
    disp_flush();
}
static void home(void) { if (apprun_start(&app)) stopped_screen(); }
static void app_ended(void)
{
    int next = appsapp_ended(&apps, now_ms());
    lent_back();                                 /* the arena is the next app's as a whole */
    appmem_end(&amem);
    appsrv_set_front(&srv, 0);
    appsrv_set_front(&srv_brs, 0);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, 0);
    brapp_reset(&bra);
    if (next == APPS_NEXT_STOP) { stopped_screen(); return; }
    if (next == APPS_NEXT_FILE && appsapp_start(&apps) == 0) return;
    home();
}

static const uint8_t key_of[INPUT_KEY_COUNT] = {
    [KEY_UP] = APP_KEY_UP, [KEY_DOWN] = APP_KEY_DOWN, [KEY_LEFT] = APP_KEY_LEFT, [KEY_RIGHT] = APP_KEY_RIGHT,
    [KEY_A] = APP_KEY_A, [KEY_B] = APP_KEY_B, [KEY_SELECT] = APP_KEY_FN, [KEY_START] = APP_KEY_PLAY };
static uint8_t type_of(uint8_t t)
{
    return t == INPUT_PRESS ? APP_IN_PRESS : t == INPUT_LONG ? APP_IN_LONG : t == INPUT_REPEAT ? APP_IN_REPEAT : APP_IN_RELEASE;
}

static void light(int on) { board_backlight(on ? 60u : 0u); }
static const struct pm_ops ops = { .backlight = light, .panel_sleep = board_screen_sleep };
static const struct pm_policy policy = { .other_wakes = 1, .panel_sleep = 1, .off_after_ms = 0 };

static void base_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);
    screen_start((uint16_t *)CFG_BUF_T29_FB_BASE, 0, 13);
    mshc_use_dma_for(MSHC_SDMMC, 1);
    mshc_use_dma_for(MSHC_EMMC, 2);
    mshc_sleep_while_waiting(1);
    mshc_set_presence(MSHC_SDMMC, in_slot);
    if (inflash_up(&infl, s_iblk, 256, 12) == 0 &&
        inflash_slot(&infl, (PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu) == PMU_MARK_FW2) == 0) app_conf.files = &infl.files;
    int inside = inflash_mount(&infl, &ivol) == 0;
    k_wd_checkin();
    slot.conf = &slot_conf;
    (void)blk_srv_start(&blk, s_blk, 256, 12, cardslot_read, &slot);
    int card = in_slot() && card_up() == 0;      /* a slow card: over a second */
    k_wd_checkin();
    if (!power_start(&power, &ops, &policy)) system_power_off(input_power_down, 0);
    app.conf = &app_conf;
    k_confine_arena((uintptr_t)ARENA, ARENA_SIZE);
    brapp_init(&bra, &srv_brs, card ? &cvol : 0, inside ? &ivol : 0);
    /* (an app may ask for a place to keep something, as Snake does: nothing here gives it one, and it goes on without) */
    appsapp_init(&apps, &bra, &app, MAPP_P_DISPLAY | MAPP_P_INPUT | MAPP_P_DATA, now_ms);
    home();
    k_sleep(SCREEN_SHOWN_MS * MS);
    light(1);
    uint32_t chord = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT | BIT_END, 50u * MS, &got);
        k_wd_checkin();
        uint32_t t = now_ms();
        if (got & BIT_END) { app_ended(); chord = 0; }
        struct input_event e;
        while (input_get(&e)) {
            if (pm_key(&power.pm, e.key == INPUT_KEY_POWER ? PM_KEY_POWER : e.key, e.type, t) != PM_PASS) continue;
            if (e.key >= INPUT_KEY_COUNT || !key_of[e.key] || input_power_down()) continue;
            if (key_of[e.key] == APP_KEY_FN && e.type == INPUT_PRESS && appsapp_leave(&apps)) continue;
            if (app.running) inapp_push(&ina, key_of[e.key], type_of(e.type), 0, e.t_ms);
            else if (e.key == KEY_A && e.type == INPUT_PRESS) home();
        }
        if (app.running && input_power_down() && input_key_down() == KEY_B) {
            if (!chord) chord = t ? t : 1u;
            if (t - chord >= 1000u) { (void)apprun_kill(&app); chord = 0; }
        } else chord = 0;
        appsapp_tick(&apps, t);
        lent_step(t);
        card_watch(t);
        if (power_step(&power, t) & (POWER_HELD | POWER_EMPTY)) {
            disp_wait();
            system_power_off(input_power_down, 0);
        }
    }
}

static uint32_t s_base[1024] __attribute__((aligned(8))), s_srv[640] __attribute__((aligned(8))), s_brs[768] __attribute__((aligned(8)));
static const struct k_task_def base_def = { "base", base_entry, 0, s_base, 1024, 10 };
static const struct k_task_def srv_def = { "srv", appsrv_task, &srv, s_srv, 640, 14 };
static const struct k_task_def brs_def = { "brs", appsrv_task, &srv_brs, s_brs, 768, 11 };

void firmware_start(uint32_t core_hz)
{
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    port_user_init();
    appsrv_init(&srv);
    appsrv_init(&srv_brs);
    dispapp_init(&dispa, &srv, APP_FB_COLUMNS_RTL, 0x30335041u /* "AP30" */, 0, 0);
    inapp_init(&ina, &srv);
    k_task_create(&t_base, &base_def);
    k_task_create(&t_srv, &srv_def);
    k_task_create(&t_brs, &brs_def);
    input_init(core_hz, 24, &tm, &t_base, BIT_INPUT);
}
