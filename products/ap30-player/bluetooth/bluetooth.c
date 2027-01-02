/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Bluetooth in the player (munix/btsound.h, munix/svc_bt.h). A task of its own talks with the module and decides; the apps'
   requests are checked against the page in the services' task and handed to it; the main loop stores what has to last. */
#include "munix/board_radio.h"
#include "munix/btsound.h"
#include "munix/hooks.h"
#include "munix/kernel.h"
#include "munix/prio.h"
#include "munix/port.h"
#include "munix/settings.h"
#include "munix/svc_system.h"
#include "ap30_player.h"

#define MS K_TICKS_PER_MS
#define BIT_UART 1u
#define BIT_ASKED 2u
#define TICK_MS 100u
#define BT_LEVEL_MAX SET_VOL_LIMIT_DEF           /* the start and the highest level over Bluetooth: -20 dB */

static struct { uint32_t stack[224]; struct bso s; } *const ram = (void *)CFG_BUF_AP30_BLUETOOTH_BASE;
_Static_assert(CFG_BUF_AP30_BLUETOOTH_SIZE >= sizeof *ram, "the task's stack and its state");
#define S (&ram->s)
static struct k_task task;
static uint8_t level = BT_LEVEL_MAX, keep, off;
static uint8_t asked_way;                        /* 1 + the output asked of the player last; 0: none yet */

static uint32_t now_ms(void) { return (uint32_t)(k_now() / MS); }

static void power(int on) { board_radio_power(on, &task, BIT_UART); }

/* ---- the player */
static int playing(void) { return player_st.state > 0 && !player_st.paused; }
static void pause(int on) { if (playing() == on) player_cmd(PLAYER_PAUSE, 0); }
static void skip(int by) { player_cmd(by > 0 ? PLAYER_NEXT : PLAYER_PREV, 0); }
static int way(int bt)
{
    if (asked_way != 1u + (unsigned)bt) {
        struct settings *set = ap30_settings();
        unsigned limit = set->v.vol_limit, l = set->v.vol_level;
        if (bt) { l = level; if (limit > BT_LEVEL_MAX) limit = BT_LEVEL_MAX; }
        player_cmd(PLAYER_OUTPUT, PLAYER_OUT_ARG(bt ? PLAYER_OUT_BT : PLAYER_OUT_CABLE, limit, l < limit ? l : limit));
        asked_way = (uint8_t)(1 + bt);
    }
    return player_st.output == bt;
}
static void to_keep(void) { keep = 1; }
static const struct bso_ops ops = { power, board_radio_send, board_radio_again, playing, pause, skip, way, to_keep, ap30_system_news };

/* ---- what the apps ask: a short queue to the task */
#define QUEUE 4u
static struct { uint8_t what, arg; } queue[QUEUE];
static volatile uint32_t q_in, q_out;

static int32_t request(const struct appsrv_caller *c, k_msg_t *m)
{
    const struct bts_status *p = &S->page;
    uint32_t what = m->w[0], arg = m->w[1];
    if (what < BTS_STATUS || what > BTS_FORGET) return SYS_EINVAL;
    if (!ap30_may_change(c->task)) return SYS_ENOSYS;
    if (what == BTS_STATUS) {
        m->w[1] = (uint32_t)(uintptr_t)p;
        m->w[2] = sizeof *p;
        m->w[3] = BTS_STATUS_VERSION;
        return APP_OK;
    }
    if (what == BTS_USE || what == BTS_FORGET) {
        unsigned i = 0;                          /* (a row that goes meanwhile: the task finds none and does nothing) */
        while (i < BT_ROWS_MAX && !(i < p->n && p->row[i].id == arg)) i++;
        if (i == BT_ROWS_MAX || (what == BTS_FORGET && !(p->row[i].flags & BTR_KNOWN))) return SYS_EINVAL;
    } else if (arg > 1u && what != BTS_DISCONNECT) return SYS_EINVAL;
    if (what != BTS_POWER && p->state == BTS_OFF && q_in == q_out) return SYS_ENOSYS;
    if (q_in - q_out == QUEUE) return SYS_ESTATE;
    queue[q_in % QUEUE].what = (uint8_t)what;
    queue[q_in % QUEUE].arg = (uint8_t)arg;
    __asm volatile("" ::: "memory");
    q_in++;
    k_signal(&task, BIT_ASKED);
    return APP_OK;
}

static void entry(void *arg)
{
    struct bso *s = S;
    (void)arg;
    bso_start(s, s->on, ap30_settings()->v.bt_auto, now_ms());
    for (;;) {
        uint32_t got;
        uint8_t b[BT_BURST];
        (void)k_wait(BIT_UART | BIT_ASKED, board_radio_pending() ? 2u * MS : s->on || s->page.heard ? TICK_MS * MS : K_FOREVER, &got);
        if (off) continue;                       /* the player switches off: the module has no power any more */
        for (; q_out != q_in; q_out++)
            (void)bso_request(s, queue[q_out % QUEUE].what, queue[q_out % QUEUE].arg, ap30_settings()->v.bt_auto, now_ms());
        uint32_t n = board_radio_burst(b, sizeof b);
        if (n) bso_rx(s, b, n, now_ms());
        bso_tick(s, now_ms());
    }
}
static const struct k_task_def def = { "bt", entry, 0, 0, sizeof ram->stack / 4u, K_PRIO_MAIN };

/* ---- kept: version, on, level, then the known devices (munix/bt.h). In the main loop, where the store is written */
#define KEPT 3u
static void store(void *ctx)
{
    uint8_t b[KEPT + BT_KNOWN_BYTES];
    struct settings *set = ap30_settings();
    (void)ctx;
    if (player_st.output == 1 && player_st.vol_level != level) { level = player_st.vol_level; keep = 1; }
    if (!keep) return;
    keep = 0;
    b[0] = 1;
    b[1] = S->on;
    b[2] = level;
    uint32_t c = port_crit_enter();              /* (about 50 us: a copy of 240 bytes) */
    uint32_t n = KEPT + bt_known_save(&S->known, b + KEPT);
    port_crit_exit(c);
    (void)cfg_set(set->store, SET_K_BT, b, (uint16_t)n);
    set->lock(set->lock_ctx);
    settings_changed(set, now_ms());
    set->unlock(set->lock_ctx);
}
static void tick(void *ctx, uint32_t t) { (void)t; store(ctx); }
static void last(void *ctx)                      /* the power goes, or a restart: at once, from whichever task */
{
    (void)ctx;
    off = 1;
    power(0);
}
static struct svc_hook hook = { .tick = tick, .stopping = store, .off = last, .every_ms = 500 };

static SVC_ONCE void start(void)
{
    uint8_t b[KEPT + BT_KNOWN_BYTES];
    bso_init(S, &ops);
    int n = cfg_get(ap30_settings()->store, SET_K_BT, b, sizeof b);
    if (n >= (int)KEPT && n <= (int)sizeof b && b[0] == 1u) {
        S->on = b[1] == 1u;                      /* (bso_start() takes it from there) */
        if (b[2] < level) level = b[2];
        (void)bt_known_load(&S->known, b + KEPT, (uint32_t)n - KEPT);
    }
    hooks_add(&hook);
    static struct k_task_def d;
    d = def;
    d.stack = ram->stack;
    (void)k_task_create(&task, &d);
    ap30_system_more(request);
    ap30_can(SYSI_CAN_BT);
}
SVC_PART(bluetooth, PART_LATE, start);
