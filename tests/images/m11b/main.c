/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M11b: the interpreted tier (specs architecture.md § 5.6, D-008; M11 part 2). The M11a system, plus the WebAssembly
 * VM (apps/wasmvm, embedded in the image as a system app): a .mapp of type 2 in /APPS holds a WebAssembly module;
 * the launcher places the VM in the arena, reads the module into the VM's heap, checks its hash, and starts the VM
 * with the module as its launch data and the module's permissions. A module's stores can only reach its own 64 KiB
 * memory: the VM checks every access, so the M11a limit (stores into kernel data) does not exist in this tier.
 *
 * M11a: corruption detected and recovered (specs architecture.md § 4.6 layers 3-4; M11). The M10b system (apps from
 * the microSD while the player service plays /MUSIC) with the protections that work without an MPU:
 *  - guard zones of 64 bytes just below and just above the app's memory, checked whenever the app leaves the CPU:
 *    a store next to its memory ends the app (GUARD);
 *  - every task struct sealed (a hash of its fixed fields), checked at every switch and by the monitor;
 *  - the integrity monitor (kernel/guard, prio 6: one step above the app) checks the code and read-only data and
 *    the vector tables chunk by chunk;
 *  - corruption of kernel state -> controlled reboot: the reason in PMU-SRAM, the DAC muted, a system reset; the
 *    player then resumes the track and position saved twice a second ("reboot to music").
 * The test app "Corrupt test" (apps/corrupt) gets the kernel addresses it stores into from the probe service
 * (capability 2), granted to that app id only.
 *
 * Tasks: beat (prio 20, 10 ms heartbeat), player (16), gfx (14), inp (13), blk (12), shell (10), guard (6), app (5,
 * user), idle. Keys as M10b.
 *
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
#include "munix/app_loader.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"
#include "munix/blk.h"
#include "munix/player.h"
#include "munix/kguard.h"

/* track i as the player copies it out (a ring of four: a few in one expression stay valid) */
static const struct player_track *trk_at(int i)
{
    static struct player_track b[4];
    static unsigned k;
    struct player_track *p = &b[k++ & 3u];
    if (player_track(i, p)) *p = (struct player_track){ .name = { 0 } };
    return p;
}


#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_APP_END 2u
#define SD_DMA_CH 1u
static uint32_t sys_hz = 48000000u;

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D313142u                /* "M11B" */
#define RESUME_MAGIC 0x52534D45u                 /* "RSME" */
struct persist {
    uint32_t magic, boots, code, phase;
    uint32_t what, where;                        /* k_corrupt(): what was found and where */
    uint32_t r_magic, r_hash, r_frame, r_check;  /* the resume point: track name hash and frame */
};
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M11B_PERSIST_BASE;
static uint32_t prev_code, prev_phase, prev_what, prev_where, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

/* ---- colours, lines, log --------------------------------------------------------------------- */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define BAR    RGB565(0, 40, 90)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_up(struct line *l, const char *s, int max)
{
    for (int i = 0; s[i] && i < max && l->n < LINE_CH; i++)
        l->s[l->n++] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    l->s[l->n] = 0;
}

#define LOG_N 18u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static void log_line(struct line *l)
{
    uint32_t c = port_crit_enter();
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
    port_crit_exit(c);
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

/* SYS_LOG lines from the app (the text is in its region, checked by the kernel) */
void k_sys_log_line(struct k_task *t, const char *text, uint32_t len)
{
    (void)t;
    struct line l;
    l_init(&l);
    l_str(&l, "APP: ");
    for (uint32_t i = 0; i < len && l.n < LINE_CH; i++) {
        char ch = text[i];
        l.s[l.n++] = ch >= ' ' && ch <= '~' ? ch : '?';
    }
    l.s[l.n] = 0;
    log_line(&l);
}

/* ---- tasks ------------------------------------------------------------------------------------ */
static struct k_task t_beat, t_gfx, t_inp, t_shell, t_app;
static volatile uint32_t beats, beat_late_max_us;

static void beat_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 200u * MS);
    k_time_t next = k_now() + 10u * MS;
    for (;;) {
        k_time_t now = k_now();
        if (now < next)
            k_sleep((uint32_t)(next - now));
        now = k_now();
        uint32_t late = (uint32_t)((now - next) / K_TICKS_PER_US);
        if (late > beat_late_max_us) beat_late_max_us = late;
        next += 10u * MS;
        beats++;
        k_wd_checkin();
    }
}

/* the app in front: its window on the panel; requests from any other user task are refused */
#define STATUS_H 12
static volatile int app_running;
static int win_x, win_y, win_w, win_h;

/* 1 if the request's pointer range is the caller's to give: a user task's lies in its region */
static int caller_range(uint32_t tok, uintptr_t p, uint32_t n)
{
    struct k_task *t = k_caller(tok);
    if (!t)
        return 0;
    return !(t->flags & K_TASK_USER) || k_user_range(t, p, n);
}
static int caller_is_front_app(uint32_t tok)
{
    struct k_task *t = k_caller(tok);
    return t && (!(t->flags & K_TASK_USER) || (t == &t_app && app_running));
}

/* ---- display service (APP_CAP_DISPLAY) -------------------------------------------------------- */
static struct k_endpoint ep_gfx;
static volatile uint32_t gfx_calls, gfx_refused, gfx_pixels;

static int16_t lo16(uint32_t v) { return (int16_t)(v & 0xFFFFu); }
static int16_t hi16(uint32_t v) { return (int16_t)(v >> 16); }

/* window-relative rectangle -> panel rectangle, clipped; 0 if nothing is left */
static int clip(int x, int y, int w, int h, int *x0, int *y0, int *x1, int *y1)
{
    if (w <= 0 || h <= 0)
        return 0;
    int a = x < 0 ? 0 : x, b = y < 0 ? 0 : y;
    int c = x + w > win_w ? win_w : x + w, d = y + h > win_h ? win_h : y + h;
    if (a >= c || b >= d)
        return 0;
    *x0 = win_x + a; *y0 = win_y + b; *x1 = win_x + c - 1; *y1 = win_y + d - 1;
    return 1;
}

static int32_t gfx_do(uint32_t tok, k_msg_t *m)
{
    int x0, y0, x1, y1;
    switch (m->w[0]) {
    case APP_GFX_INFO:
        m->w[1] = (uint32_t)win_w;
        m->w[2] = (uint32_t)win_h;
        return APP_OK;
    case APP_GFX_FILL:
        if (clip(lo16(m->w[1]), hi16(m->w[1]), lo16(m->w[2]), hi16(m->w[2]), &x0, &y0, &x1, &y1)) {
            panel_fill(x0, y0, x1, y1, (uint16_t)m->w[3]);
            gfx_pixels += (uint32_t)(x1 - x0 + 1) * (uint32_t)(y1 - y0 + 1);
        }
        return APP_OK;
    case APP_GFX_TEXT: {
        uint32_t len = m->w[4], scale = m->w[5];
        if (len > 64u || scale < 1u || scale > 4u)
            return SYS_EINVAL;
        if (!caller_range(tok, m->w[3], len))
            return SYS_EFAULT;
        int x = lo16(m->w[1]), y = hi16(m->w[1]), cw = APP_FONT_W * (int)scale, chh = APP_FONT_H * (int)scale;
        if (x < 0 || y < 0 || y + chh > win_h)
            return APP_OK;                      /* clipped away: whole rows only */
        char buf[65];
        const char *src = (const char *)(uintptr_t)m->w[3];
        uint32_t n = 0;
        for (; n < len && x + (int)(n + 1u) * cw <= win_w; n++)
            buf[n] = src[n] >= ' ' && src[n] <= '~' ? src[n] : '?';
        buf[n] = 0;
        if (n)
            con_text(win_x + x, win_y + y, buf, (uint16_t)m->w[2], (uint16_t)(m->w[2] >> 16), (int)scale);
        return APP_OK;
    }
    case APP_GFX_BLIT: {
        int x = lo16(m->w[1]), y = hi16(m->w[1]), w = lo16(m->w[2]), h = hi16(m->w[2]);
        if (w <= 0 || h <= 0 || w > PANEL_W || h > PANEL_H || (m->w[3] & 1u))
            return SYS_EINVAL;
        if (!caller_range(tok, m->w[3], (uint32_t)w * (uint32_t)h * 2u))
            return SYS_EFAULT;
        if (!clip(x, y, w, h, &x0, &y0, &x1, &y1))
            return APP_OK;
        const uint16_t *px = (const uint16_t *)(uintptr_t)m->w[3];
        int sx = x0 - win_x - x, sy = y0 - win_y - y;          /* first visible source pixel */
        panel_window(x0, y0, x1, y1);
        for (int r = 0; r <= y1 - y0; r++) {
            const uint16_t *row = px + (uint32_t)(sy + r) * (uint32_t)w + (uint32_t)sx;
            for (int c = 0; c <= x1 - x0; c++)
                panel_put(row[c]);
        }
        gfx_pixels += (uint32_t)(x1 - x0 + 1) * (uint32_t)(y1 - y0 + 1);
        return APP_OK;
    }
    default:
        return SYS_EINVAL;
    }
}

static void gfx_entry(void *arg)
{
    (void)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&ep_gfx, &m, &tok) != K_OK)
            continue;
        gfx_calls++;
        int32_t r = caller_is_front_app(tok) ? gfx_do(tok, &m) : SYS_ESTATE;
        if (r != APP_OK)
            gfx_refused++;
        m.w[0] = (uint32_t)r;
        (void)k_reply(tok, &m);
    }
}

/* ---- input service (APP_CAP_INPUT) ------------------------------------------------------------- */
static struct k_endpoint ep_inp;
#define AQ 32u
struct aev { uint8_t key, type; uint32_t t; };
static struct aev aq[AQ];
static volatile uint32_t aq_h, aq_t, aq_dropped;

static void aq_clear(void) { uint32_t c = port_crit_enter(); aq_h = aq_t = 0; port_crit_exit(c); }
static void aq_put(uint8_t key, uint8_t type, uint32_t t)
{
    uint32_t c = port_crit_enter();
    if (aq_h - aq_t < AQ) { aq[aq_h % AQ] = (struct aev){ key, type, t }; aq_h++; }
    else aq_dropped++;
    port_crit_exit(c);
}
/* ms the oldest unread event has waited (0 = none): the hang flag */
static uint32_t aq_age(uint32_t now)
{
    uint32_t c = port_crit_enter();
    uint32_t a = aq_h != aq_t ? now - aq[aq_t % AQ].t : 0;
    port_crit_exit(c);
    return a;
}

static void inp_entry(void *arg)
{
    (void)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&ep_inp, &m, &tok) != K_OK)
            continue;
        int32_t r = SYS_EINVAL;
        if (!caller_is_front_app(tok)) {
            r = SYS_ESTATE;
        } else if (m.w[0] == APP_IN_GET) {
            uint32_t c = port_crit_enter();
            if (aq_h != aq_t) {
                struct aev e = aq[aq_t % AQ];
                aq_t++;
                m.w[1] = 1; m.w[2] = e.key; m.w[3] = e.type; m.w[4] = e.t;
            } else {
                m.w[1] = 0;
            }
            port_crit_exit(c);
            r = APP_OK;
        }
        m.w[0] = (uint32_t)r;
        (void)k_reply(tok, &m);
    }
}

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

/* ---- storage and the app list ------------------------------------------------------------------- */
#define GUARD 64u                               /* guard zone bytes on each side of the app's region (M11) */
#define ARENA ((uint8_t *)CFG_BUF_M11B_ARENA_BASE + GUARD)
#define ARENA_SIZE (CFG_BUF_M11B_ARENA_SIZE - 2u * GUARD)
static struct sd_card card;
static struct fs_vol vol;
static struct fs_dir dir;
static struct fs_entry ent;
static uint32_t sect[128] __attribute__((aligned(8)));
static volatile uint32_t read_errs;

/* the card's only reader is the block server; the shell and the player read through it */
static struct blk_srv blk;
static uint32_t s_blk[256] __attribute__((aligned(8)));
static int card_read(void *ctx, uint32_t lba, uint32_t n, void *dst) { return sd_read((struct sd_card *)ctx, lba, n, dst); }
static int dev_read(void *ctx, uint32_t lba, uint32_t n, void *dst)
{
    (void)ctx;
    if (blk_read(&blk, lba, n, dst)) {
        read_errs++;
        return -1;
    }
    return 0;
}
/* the volume is shared: the player and this image read it from two tasks */
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share card_share = { vol_step, &blk, card_read, &card };

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int name_cmp(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) { a++; b++; }
    return up(*a) - up(*b);
}
static int is_mapp(const char *n)
{
    int k = 0;
    while (n[k]) k++;
    return k > 5 && n[k - 5] == '.' && up(n[k - 4]) == 'M' && up(n[k - 3]) == 'A' && up(n[k - 2]) == 'P' &&
           up(n[k - 1]) == 'P';
}

#define MAXAPPS 12
#define NAMEC 24
struct app_ent {
    char file[NAMEC];
    uint32_t cluster, size;
    uint8_t contiguous, ok;
    char name[MAPP_NAME_LEN + 1];
    uint32_t version, perms, flags, code, data, bss, stack;
    const char *why;                            /* why it cannot start, from the header check */
    uint8_t death, ran;                         /* last run */
    uint8_t type;                               /* MAPP_TYPE_APP or MAPP_TYPE_WASM (runs in the VM) */
    int32_t code_ret;
};
static struct app_ent apps[MAXAPPS];
static int napps;
static char folder[8] = "-";

#define MAXRUNS 32
static struct fs_extent runs[MAXRUNS];

/* the file's extents; 0 = ok */
static int extents_of(const struct app_ent *a, uint32_t *n)
{
    struct fs_entry e = { .attr = 0, .contiguous = a->contiguous, .cluster = a->cluster, .size = a->size };
    uint32_t total = 0;
    return fs_extents(&vol, &e, runs, MAXRUNS, n, &total);
}

static void read_header(struct app_ent *a)
{
    uint32_t n = 0;
    a->ok = 0;
    a->why = "NO DATA";
    if (a->size < sizeof(struct mapp_header) || extents_of(a, &n) || !n || dev_read(0, runs[0].lba, 1, sect))
        return;
    const struct mapp_header *h = (const struct mapp_header *)sect;
    a->why = "NOT AN APP";
    if (h->magic != MAPP_MAGIC || h->version != MAPP_VERSION || (h->type != MAPP_TYPE_APP && h->type != MAPP_TYPE_WASM))
        return;
    a->type = (uint8_t)h->type;
    for (unsigned i = 0; i < MAPP_NAME_LEN; i++)
        a->name[i] = h->name[i] >= ' ' && h->name[i] <= '~' ? h->name[i] : 0;
    a->name[MAPP_NAME_LEN] = 0;
    a->version = h->app_version;
    a->perms = h->perms;
    a->flags = h->flags;
    a->code = h->code_size;
    a->data = h->data_size;
    a->bss = h->bss_size;
    a->stack = h->stack_size;
    a->why = (h->abi >> 16) != (SYS_ABI_VERSION >> 16) || (h->abi & 0xFFFFu) > (SYS_ABI_VERSION & 0xFFFFu)
                 ? "WRONG ABI" : a->size > ARENA_SIZE - 511u ? "TOO BIG" : 0;
    a->ok = a->why == 0;
}

static void scan(void)
{
    struct fs_entry root = { .cluster = 0 }, sub;
    int have = 0;
    napps = 0;
    if (fs_opendir(&vol, &dir, &root) == 0)
        while (fs_readdir(&dir, &ent) > 0)
            if ((ent.attr & FS_ATTR_DIR) && name_cmp(ent.name, "APPS") == 0) { sub = ent; have = 1; break; }
    const char *f = have ? "/APPS" : "/";
    int i = 0;
    for (; f[i] && i < 7; i++) folder[i] = f[i];
    folder[i] = 0;
    if (fs_opendir(&vol, &dir, have ? &sub : &root))
        return;
    int n = 0;
    while (n < MAXAPPS && fs_readdir(&dir, &ent) > 0) {
        if ((ent.attr & FS_ATTR_DIR) || !is_mapp(ent.name) || ent.size > 0x7FFFFFFFu)
            continue;
        int k = n;
        while (k > 0 && name_cmp(apps[k - 1].file, ent.name) > 0) { apps[k] = apps[k - 1]; k--; }
        struct app_ent *a = &apps[k];
        int j = 0;
        for (; ent.name[j] && j < NAMEC - 1; j++) a->file[j] = ent.name[j];
        a->file[j] = 0;
        a->cluster = ent.cluster;
        a->size = (uint32_t)ent.size;
        a->contiguous = ent.contiguous;
        a->name[0] = 0;
        a->ran = 0;
        n++;
    }
    napps = n;
    for (int k = 0; k < napps; k++)
        read_header(&apps[k]);
}

/* ---- app lifecycle ------------------------------------------------------------------------------- */
static int cur_app = -1;
static volatile uint32_t starts, loads_failed, load_us_last, load_us_max;
static uint32_t app_t0_ms;

static const char *death_name(uint8_t d)
{
    static const char *const n[] = { "-", "EXIT", "FAULT", "STACK", "KILLED", "SYSCALL", "GUARD" };
    return d < 7u ? n[d] : "?";
}

/* the CFSR bits that name the cause (ARMv7-M B3.2.15) */
static void l_cfsr(struct line *l, uint32_t c)
{
    static const struct { uint32_t bit; const char *n; } b[] = {
        { 1u << 0, "IACCVIOL" }, { 1u << 1, "DACCVIOL" }, { 1u << 8, "IBUSERR" }, { 1u << 9, "PRECISERR" },
        { 1u << 10, "IMPRECISERR" }, { 1u << 12, "STKERR" }, { 1u << 16, "UNDEFINSTR" }, { 1u << 17, "INVSTATE" },
        { 1u << 18, "INVPC" }, { 1u << 19, "NOCP" }, { 1u << 24, "UNALIGNED" }, { 1u << 25, "DIVBYZERO" },
    };
    for (unsigned i = 0; i < sizeof b / sizeof b[0]; i++)
        if (c & b[i].bit) { l_str(l, " "); l_str(l, b[i].n); }
}

static void draw_status(int force);
static void music_line(void);

/* ---- M11: the probe service (test only), the corruption hook, the resume point ---------------------------- */
extern const uint8_t __text_start[], __text_end[];
extern const uintptr_t rk_boot_vectors[];
extern const uint8_t rk_mod_mp3_start[];
static volatile uint32_t m11a_victim = 0x11111111u;     /* kernel data the monitor does not check (the limit) */
static struct k_endpoint ep_probe;
static int id_is(const char *id, const char *want)
{
    for (unsigned i = 0; i < MAPP_ID_LEN; i++) {
        if (id[i] != want[i]) return 0;
        if (!want[i]) return 1;
    }
    return 1;
}
/* request 1 -> w1 a word of checked read-only data (inside the embedded MP3 module: never executed), w2 the beat
   task's stack size field, w3 an unused vector (IRQ 40) of the boot vector table, w4 a word of unused RAM between
   the sector buffer and the arena, w5 m11a_victim */
static void probe_entry(void *arg)
{
    (void)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&ep_probe, &m, &tok) != K_OK)
            continue;
        if (m.w[0] == 1u) {
            m.w[0] = 0;
            m.w[1] = (uint32_t)(uintptr_t)(rk_mod_mp3_start + 1024);
            m.w[2] = (uint32_t)(uintptr_t)&t_beat.stack_words;
            m.w[3] = (uint32_t)(uintptr_t)&rk_boot_vectors[16 + 40];
            m.w[4] = 0x03018000u;
            m.w[5] = (uint32_t)(uintptr_t)&m11a_victim;
        } else {
            m.w[0] = (uint32_t)SYS_EINVAL;
        }
        (void)k_reply(tok, &m);
    }
}

/* corruption of kernel state: record, silence the DAC, reset (the player resumes after the reboot) */
void k_corrupt_report(uint32_t what, uintptr_t where)
{
    persist->what = what;
    persist->where = (uint32_t)where;
    record(0x40u | what);
    gpio_write(BOARD_PIN_DAC_MUTE, 1);
    cpu_dsb();
    cpu_system_reset();
}

/* the resume point, twice a second */
static uint32_t resume_check(uint32_t h, uint32_t f) { return (h ^ 0xA5A5A5A5u) + f * 2654435761u; }
static void save_resume(void)
{
    int t, n;
    uint32_t f;
    n = player_count();
    if (player_st.state != 1 || player_st.paused || !player_head(&t, &f) || t < 0 || t >= n)
        return;
    uint32_t h = trk_at(t)->hash;
    persist->r_magic = 0;
    persist->r_hash = h;
    persist->r_frame = f;
    persist->r_check = resume_check(h, f);
    persist->r_magic = RESUME_MAGIC;
    cpu_dsb();
}

extern const uint8_t rk_app_wasmvm_start[], rk_app_wasmvm_end[];

/* the whole file, by sectors, to dst; 0 = ok */
static int load_file(const struct app_ent *a, uint8_t *dst)
{
    uint32_t n = 0, done = 0, need = (a->size + 511u) / 512u;
    if (extents_of(a, &n)) { log_msg("LOAD: FILE EXTENTS FAILED"); return -1; }
    for (uint32_t r = 0; r < n && done < need; r++) {
        uint32_t k = runs[r].sectors < need - done ? runs[r].sectors : need - done;
        if (dev_read(0, runs[r].lba, k, dst + done * 512u)) { log_msg("LOAD: READ ERROR"); return -1; }
        done += k;
    }
    if (done < need) { log_msg("LOAD: FILE SHORTER THAN ITS SIZE"); return -1; }
    return 0;
}

static int start_app(int i)
{
    struct app_ent *a = &apps[i];
    struct line l;
    if (!a->ok)
        return -1;
    phase(0x20);
    k_time_t t0 = k_now(), t1 = t0;
    struct app_image img;
    struct mapp_header mh;
    int e;
    if (a->type == MAPP_TYPE_WASM) {
        /* the VM first (from the image), then the module into its heap */
        uint32_t vlen = (uint32_t)(rk_app_wasmvm_end - rk_app_wasmvm_start);
        for (uint32_t k = 0; k < vlen; k++) ARENA[k] = rk_app_wasmvm_start[k];
        e = app_place(ARENA, ARENA_SIZE, vlen, SYS_ABI_VERSION, &img);
        uint8_t *at = (uint8_t *)((img.start->heap_base + 511u) & ~(uintptr_t)511u);   /* whole sectors */
        uint32_t room = (uint32_t)((uint8_t *)img.stack - at);
        if (!e && (a->size + 511u) / 512u * 512u + 65536u + 1024u > room) e = APP_LOAD_ENOMEM;
        if (!e && load_file(a, at)) { loads_failed++; return -1; }
        t1 = k_now();
        if (!e) e = app_check(at, a->size, SYS_ABI_VERSION, &mh);
        if (!e && mh.type != MAPP_TYPE_WASM) e = APP_LOAD_EFORMAT;
        if (!e) {
            img.start->arg = (uintptr_t)(at + sizeof(struct mapp_header));
            img.start->arg_len = mh.entry;
            uintptr_t hb = ((uintptr_t)at + a->size + 7u) & ~(uintptr_t)7u;
            img.start->heap_size -= (uint32_t)(hb - img.start->heap_base);
            img.start->heap_base = hb;
            img.h.perms = mh.perms;             /* the module's permissions, not the VM's */
            img.h.flags = mh.flags;
            for (unsigned k = 0; k < MAPP_ID_LEN; k++) img.h.id[k] = mh.id[k];
        }
    } else {
        if (load_file(a, ARENA)) { loads_failed++; return -1; }
        t1 = k_now();
        e = app_place(ARENA, ARENA_SIZE, a->size, SYS_ABI_VERSION, &img);
    }
    k_time_t t2 = k_now();
    l_init(&l); l_str(&l, "LOAD "); l_up(&l, a->file, 12); l_str(&l, " "); l_dec(&l, a->size, 1);
    l_str(&l, " B READ "); l_dec(&l, (uint32_t)((t1 - t0) / K_TICKS_PER_US), 1); l_str(&l, " PLACE ");
    l_dec(&l, (uint32_t)((t2 - t1) / K_TICKS_PER_US), 1); l_str(&l, " US");
    log_line(&l);
    load_us_last = (uint32_t)((t2 - t0) / K_TICKS_PER_US);
    if (load_us_last > load_us_max) load_us_max = load_us_last;
    if (e != APP_LOAD_OK) {
        l_init(&l); l_str(&l, "LOAD REFUSED: "); l_str(&l, app_load_error(e)); log_line(&l);
        loads_failed++;
        return -1;
    }
    /* the window and the grants: display and input are default-yes permissions (§ 5.4), nothing to ask */
    int full = (img.h.flags & MAPP_F_FULLSCREEN) != 0;
    win_x = 0;
    win_y = full ? 0 : STATUS_H;
    win_w = PANEL_W;
    win_h = full ? PANEL_H : PANEL_H - STATUS_H;
    img.start->win_w = (uint16_t)win_w;
    img.start->win_h = (uint16_t)win_h;
    img.start->perms = img.h.perms & (MAPP_P_DISPLAY | MAPP_P_INPUT);
    struct k_task_def d = { .name = "app", .entry = (void (*)(void *))img.entry, .arg = img.start,
                            .stack = img.stack, .stack_words = img.stack_words, .prio = 5 };
    struct k_user_def u = { .region_base = img.region_base, .region_size = img.region_size, .owner = &t_shell,
                            .guard = GUARD,
                            .owner_bits = BIT_APP_END };
    aq_clear();
    if (!k_task_create_user(&t_app, &d, &u)) { log_msg("TASK CREATE FAILED"); loads_failed++; return -1; }
    if (img.start->perms & MAPP_P_DISPLAY) (void)k_cap_grant(&t_app, APP_CAP_DISPLAY, &ep_gfx);
    if (img.start->perms & MAPP_P_INPUT) (void)k_cap_grant(&t_app, APP_CAP_INPUT, &ep_inp);
    if (id_is(img.h.id, "org.munix.corrupt")) (void)k_cap_grant(&t_app, 2, &ep_probe);    /* test only */
    cur_app = i;
    app_running = 1;
    app_t0_ms = (uint32_t)(k_now() / MS);
    starts++;
    phase(0x21);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    draw_status(1);
    return 0;
}

static void app_ended(void)
{
    if (cur_app < 0)
        return;
    struct app_ent *a = &apps[cur_app];
    a->ran = 1;
    a->death = t_app.death;
    a->code_ret = (uint32_t)t_app.exit_code >> 16 == MAPP_VM_FAILED >> 16 ? t_app.exit_code & 0xFFFF : t_app.exit_code;
    k_cap_revoke_all(&t_app);
    app_running = 0;
    aq_clear();
    struct line l; l_init(&l);
    l_str(&l, "END "); l_up(&l, a->name, MAPP_NAME_LEN); l_str(&l, ": "); l_str(&l, death_name(a->death));
    if (a->death == K_DEATH_EXIT) { l_str(&l, " "); l_dec(&l, (uint32_t)a->code_ret, 1); }
    if (a->death == K_DEATH_FAULT) { l_str(&l, " PC "); l_hex(&l, t_app.fault_pc, 8); l_cfsr(&l, t_app.fault_info); }
    l_str(&l, " AFTER "); l_dec(&l, (uint32_t)(k_now() / MS) - app_t0_ms, 1); l_str(&l, " MS");
    log_line(&l);
    cur_app = -1;
    phase(0x22);
}

/* ---- drawing --------------------------------------------------------------------------------------- */
#define CORNER_R 62
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int inset(int y)
{
    int d = y < PANEL_H / 2 ? y : PANEL_H - 1 - (y + 7);
    if (d >= CORNER_R) return 1;
    int dy = CORNER_R - d;
    return CORNER_R - isqrt(CORNER_R * CORNER_R - dy * dy) + 1;
}
static int row_y;
static void row(struct line *l, uint16_t fg, uint16_t bg)
{
    int x = inset(row_y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH) l->s[max] = 0;
    con_text(x, row_y, l->s, fg, bg, 1);
    row_y += 9;
}
static void row_s(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg, BLACK); }

static int page, sel;
static uint32_t hang_ms;                        /* oldest unread event's age, shown in the status bar */
static uint32_t chord_ms;                       /* Power + B held so far */

static void draw_status(int force)
{
    static uint32_t last_hang, last_chord;
    int hang = hang_ms >= 5000u;
    if (!force && hang == (int)last_hang && (chord_ms > 0) == (last_chord > 0))
        return;
    last_hang = (uint32_t)hang;
    last_chord = chord_ms;
    if (cur_app < 0 || (apps[cur_app].flags & MAPP_F_FULLSCREEN))
        return;
    panel_fill(0, 0, PANEL_W - 1, STATUS_H - 1, hang ? RED : BAR);
    struct line l; l_init(&l);
    l_up(&l, apps[cur_app].name, MAPP_NAME_LEN);
    l_str(&l, chord_ms ? "  STOPPING..." : hang ? "  NOT RESPONDING: POWER+B" : "  POWER+B: STOP");
    con_text(48, 2, l.s, WHITE, hang ? RED : BAR, 1);
}

static void draw(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M11B VM TIER  "); l_str(&l, folder); l_str(&l, "  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1);
    l_str(&l, "/2"); row(&l, YELLOW, BLACK);
    if (prev_code >= 0x40u && prev_code < 0x50u) {
        l_init(&l); l_str(&l, "REBOOTED: "); l_str(&l, prev_what == K_CORRUPT_SEAL ? "TASK STRUCT " : prev_what == K_CORRUPT_STACK ? "STACK OF " : "MEMORY ");
        l_hex(&l, prev_where, 8); l_str(&l, " CHANGED"); row(&l, YELLOW, BLACK);
    }
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " LATE "); l_dec(&l, beat_late_max_us, 1); l_str(&l, "US");
    row(&l, prev_code ? RED : GREEN, BLACK);
    music_line();
    if (page == 1) {
        l_init(&l); l_str(&l, "STARTS "); l_dec(&l, starts, 1); l_str(&l, " FAILED "); l_dec(&l, loads_failed, 1);
        l_str(&l, " GFX "); l_dec(&l, gfx_calls, 1); l_str(&l, "/"); l_dec(&l, gfx_refused, 1);
        l_str(&l, " RDERR "); l_dec(&l, read_errs, 1); l_str(&l, " BLK "); l_dec(&l, blk.calls, 1); row(&l, CYAN, BLACK);
        l_init(&l); l_str(&l, "GUARD "); l_dec(&l, kg_stats.bytes / 1024u, 1); l_str(&l, " KIB PASSES ");
        l_dec(&l, kg_stats.passes, 1); l_str(&l, " PASS "); l_dec(&l, kg_stats.pass_ms, 1); l_str(&l, " MS VICTIM ");
        l_hex(&l, m11a_victim, 8); row(&l, CYAN, BLACK);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE, BLACK);
        }
        return;
    }
    l_init(&l); l_str(&l, " APP");
    while (l.n < 18) l_str(&l, " ");
    l_str(&l, "VER    KIB LAST"); row(&l, CYAN, BLACK);
    if (!napps) row_s(" NO .MAPP FILES IN /APPS", GREY);
    for (int i = 0; i < napps; i++) {
        const struct app_ent *a = &apps[i];
        l_init(&l); l_str(&l, i == sel ? ">" : " ");
        l_up(&l, a->name[0] ? a->name : a->file, 16);
        while (l.n < 18) l_str(&l, " ");
        if (a->type == MAPP_TYPE_WASM) l_str(&l, "VM ");
        if (a->ok || a->name[0]) {
            l_dec(&l, a->version >> 16, 1); l_str(&l, "."); l_dec(&l, (a->version >> 8) & 255u, 1); l_str(&l, ".");
            l_dec(&l, a->version & 255u, 1);
        }
        while (l.n < 25) l_str(&l, " ");
        l_dec(&l, (a->size + 1023u) / 1024u, 3); l_str(&l, " ");
        if (!a->ok) l_str(&l, a->why);
        else if (a->ran) {
            l_str(&l, death_name(a->death));
            if (a->death == K_DEATH_EXIT) { l_str(&l, " "); l_dec(&l, (uint32_t)a->code_ret, 1); }
        } else l_str(&l, "-");
        row(&l, !a->ok ? RED : i == sel ? YELLOW : WHITE, BLACK);
    }
    row_y += 4;
    for (uint32_t i = log_head > 6u ? log_head - 6u : 0; i < log_head; i++) {
        l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, GREY, BLACK);
    }
    row_y = PANEL_H - 31;
    row_s("UP/DN PICK  A START  FN LOG", GREY);
    row_s("PLAY PAUSE  L/R TRACK  WHEEL VOLUME", GREY);
}

/* ---- the player ------------------------------------------------------------------------------------ */
static int player_read(uint32_t lba, uint32_t n, void *dst) { return blk_read(&blk, lba, n, dst); }
static void plog(const char *s) { log_msg(s); }
static void pphase(uint32_t p) { phase(0x40u + p); }
extern const uint8_t rk_mod_wav_start[], rk_mod_wav_end[], rk_mod_flac_start[], rk_mod_flac_end[],
    rk_mod_mp3_start[], rk_mod_mp3_end[];
static const struct player_mod mods[3] = {
    { rk_mod_wav_start, rk_mod_wav_end, 0 }, { rk_mod_flac_start, rk_mod_flac_end, 0 }, { rk_mod_mp3_start, rk_mod_mp3_end, 0 },
};
#define STAGE_SECT 64u
_Static_assert(CFG_BUF_M11B_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");
static struct player_cfg pcfg = {
    .read = player_read, .stage = (uint8_t *)CFG_BUF_M11B_SECTORS_BASE, .stage_sect = STAGE_SECT, .folder = "MUSIC",
    .mods = mods, .nmods = 3, .coreb_hz = 100000000u, .vol_level = 41, .log = plog, .phase = pphase,
};
static struct k_task t_player;
static uint32_t s_player[1536] __attribute__((aligned(8)));
static const struct k_task_def player_def = { "player", player_task, &pcfg, s_player, 1536, 16 };

static void l_mmss(struct line *l, uint32_t s) { l_dec(l, s / 60u, 2); l_str(l, ":"); l_dec(l, s % 60u, 2); }
/* core B's resync count for the page: read with interrupts off and only while the player says core B is up (the
   player task may restart core B, and its control block is in core B's power domain) */
static uint32_t cb_resyncs(void)
{
    uint32_t o = port_crit_enter();
    uint32_t v = player_st.coreb_ok ? rk_coreb_ctrl()->pcm_resyncs : 0u;
    port_crit_exit(o);
    return v;
}
static void music_line(void)
{
    struct line l;
    int t = -1, n = 0;
    uint32_t f = 0;
    n = player_count();
    l_init(&l);
    if (player_st.state < 0) l_str(&l, "MUSIC: PLAYER FAILED (LOG)");
    else if (player_head(&t, &f) && t >= 0 && trk_at(t)->rate) {
        l_str(&l, player_st.paused ? "PAUSED " : "PLAYING "); l_dec(&l, (uint32_t)t + 1u, 1); l_str(&l, "/");
        l_dec(&l, (uint32_t)n, 1); l_str(&l, " "); l_mmss(&l, f / trk_at(t)->rate); l_str(&l, " "); l_up(&l, trk_at(t)->name, 24);
    } else l_str(&l, n ? "MUSIC: STARTING" : "MUSIC: NO FILES IN /MUSIC");
    row(&l, player_st.paused ? YELLOW : GREEN, BLACK);
    l_init(&l); l_str(&l, "-"); l_dec(&l, (uint32_t)player_st.vol_db, 1); l_str(&l, " DB  UNDERRUNS ");
    l_dec(&l, player_st.underruns, 1); l_str(&l, "+"); l_dec(&l, player_st.i2s_underruns, 1); l_str(&l, " B ");
    l_dec(&l, cb_resyncs(), 1); l_str(&l, " GAPS "); l_dec(&l, player_st.gaps, 1);
    if (player_st.gaps) {                    /* (the longest late poll / the slowest card read, stream or files) */
        l_str(&l, " ("); l_dec(&l, player_st.gap_us_max / 1000u, 1); l_str(&l, "/");
        l_dec(&l, (player_st.read_us_max > player_st.fs_read_us_max ? player_st.read_us_max : player_st.fs_read_us_max) / 1000u, 1);
        l_str(&l, "MS)");
    }
    row(&l, player_st.underruns || player_st.i2s_underruns ? RED : GREY, BLACK);
}

/* ---- the shell ------------------------------------------------------------------------------------- */
static int card_up(void)
{
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { log_msg("NO MICROSD CARD"); return -1; }
    int e = sd_identify(&card, MSHC_SDMMC);
    if (!e && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0)
            sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    if (e) { log_msg("SD IDENTIFY FAILED"); return -1; }
    static struct part_sd0 m;
    if (sd_read(&card, 0, 1, sect) || !part_map_sd0(&m, (const uint8_t *)sect, card.sectors)) {
        log_msg("SD: NO VOLUME");
        return -1;
    }
    if (blk_srv_start(&blk, s_blk, 256, 12, card_read, &card) || fs_mount_shared(&vol, &card_share, dev_read, 0, m.start, m.sectors)) {
        log_msg("SD: NO VOLUME");
        return -1;
    }
    pcfg.vol[0] = &vol;
    /* reboot to music: after an abnormal end (a corruption reboot, the watchdog, a fault) resume where it was */
    if (prev_code && persist->r_magic == RESUME_MAGIC && persist->r_check == resume_check(persist->r_hash, persist->r_frame)) {
        pcfg.resume_hash = persist->r_hash;
        pcfg.resume_frame = persist->r_frame;
    }
    k_task_create(&t_player, &player_def);      /* music from boot (services/player) */
    return 0;
}

static void shell_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);
    rk_vop_init();
    panel_init();
    if (sys_hz > 100000000u)
        rk_vop_timing(1, 1, 1);                 /* 200 MHz: 1/1/1 drew right in M4D (4.65 ms a frame; design_review C1) */
    else
        rk_vop_timing(1, 1, 1);                 /* 48 MHz: 1/1/1 drew right in M4 */
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    mshc_use_dma((int)SD_DMA_CH);
    mshc_sleep_while_waiting(1);               /* design_review S2: sleep, do not spin, during DMA reads */
    phase(0x10);
    if (card_up() == 0) {
        scan();
        struct line l; l_init(&l); l_str(&l, "CARD OK, "); l_str(&l, folder); l_str(&l, ": ");
        l_dec(&l, (uint32_t)napps, 1); l_str(&l, " APPS"); log_line(&l);
    }
    phase(0x11);
    draw();
    uint32_t last = 0, chord_t0 = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT | BIT_APP_END, (app_running ? 20u : 250u) * MS, &got);
        k_wd_checkin();
        uint32_t t = (uint32_t)(k_now() / MS);
        if (got & BIT_APP_END) {
            app_ended();
            chord_ms = 0;
            draw();
            last = t;
        }
        struct input_event e;
        /* after a boot, keys count only once every key has been seen up: a key still held from before a reboot
           (the one that started what crashed it) must not start anything again */
        static int keys_clear;
        if (!keys_clear) {
            /* the events queued so far may come from a key held through the reboot: dropped, also once all keys
               are up (that moment ends the drop) */
            if (input_key_down() == KEY_NONE && !input_power_down())
                keys_clear = 1;
            while (input_get(&e)) { }
        }
        while (input_get(&e)) {
            if (app_running) {
                /* system keys stay here: Power, and every key while Power is held (the chord) */
                uint8_t k = app_key(e.key);
                if (k && !input_power_down()) {
                    aq_put(k, app_type(e.type), e.t_ms);
                    k_signal(&t_app, APP_EV_INPUT);
                }
                continue;
            }
            if (e.type != INPUT_PRESS && e.type != INPUT_REPEAT) continue;
            if (e.key == KEY_SELECT) page = (page + 1) % 2;
            if (e.key == KEY_UP && napps) sel = (sel + napps - 1) % napps;
            if (e.key == KEY_DOWN && napps) sel = (sel + 1) % napps;
            if (e.key == KEY_A && e.type == INPUT_PRESS && napps && start_app(sel) == 0)
                continue;
            if (e.type == INPUT_PRESS && e.key == KEY_START) player_cmd(PLAYER_PAUSE, 0);
            if (e.type == INPUT_PRESS && e.key == KEY_RIGHT) player_cmd(PLAYER_NEXT, 0);
            if (e.type == INPUT_PRESS && e.key == KEY_LEFT) player_cmd(PLAYER_PREV, 0);
            draw();
            last = t;
        }
        static uint32_t last_resume;
        if (t - last_resume >= 500u) { save_resume(); last_resume = t; }
        int32_t wheel = input_wheel_take();     /* the volume wheel stays with the system */
        if (wheel) player_cmd(PLAYER_VOLUME, (int)wheel);
        if (app_running) {
            /* the kill chord: Power + B held 1 s (§ 5.5); Power is its own GPIO, B is on the ladder */
            if (input_power_down() && input_key_down() == KEY_B) {
                if (!chord_t0) chord_t0 = t ? t : 1u;
                chord_ms = t - chord_t0 + 1u;
                if (chord_ms >= 1000u) {
                    int r = k_task_kill(&t_app);
                    struct line l; l_init(&l); l_str(&l, "KILL CHORD HELD "); l_dec(&l, chord_ms, 1);
                    l_str(&l, " MS: "); l_str(&l, r == K_OK ? "STOPPED" : "REFUSED"); log_line(&l);
                    chord_t0 = 0;
                }
            } else {
                chord_t0 = 0;
                chord_ms = 0;
            }
            hang_ms = aq_age((uint32_t)(port_now() / MS));
            draw_status(0);
        } else if (t - last >= 1000u) {
            draw();
            last = t;
        }
    }
}

/* ---- start ------------------------------------------------------------------------------------------ */
static uint32_t s_beat[256] __attribute__((aligned(8)));
static uint32_t s_gfx[384] __attribute__((aligned(8)));
static uint32_t s_inp[256] __attribute__((aligned(8)));
static uint32_t s_shell[1024] __attribute__((aligned(8)));
static const struct k_task_def beat_def = { "beat", beat_entry, 0, s_beat, 256, 20 };
static const struct k_task_def gfx_def = { "gfx", gfx_entry, 0, s_gfx, 384, 14 };
static const struct k_task_def inp_def = { "inp", inp_entry, 0, s_inp, 256, 13 };
static const struct k_task_def shell_def = { "shell", shell_entry, 0, s_shell, 1024, 10 };
static struct k_task t_probe;
static uint32_t s_probe[256] __attribute__((aligned(8)));
static const struct k_task_def probe_def = { "probe", probe_entry, 0, s_probe, 256, 13 };

void rk_irq8_handler(void)
{
    record(0x10);                               /* watchdog pre-warning: the next timeout resets */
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
    /* card detect (GPIO0_11) as a GPIO input */
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x03C0u, 0u);
    /* wheel A, PLAYON, wheel B: GPIO, pulls off (stock) */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        prev_what = persist->what;
        prev_where = persist->where;
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;
    persist->what = persist->where = 0;

    rk_kport_time_init();
    /* 200 MHz system clock, so core B can run at 100 MHz (as M8b); on a failed lock the system stays on the crystal */
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);
    sys_hz = rk_clk_sys_hz();
    port_user_init();
    k_init();
    k_ep_init(&ep_gfx);
    k_ep_init(&ep_inp);
    k_ep_init(&ep_probe);
    k_task_create(&t_probe, &probe_def);
    /* never written after boot: the code and read-only data (embedded modules included) and the boot vector table */
    (void)kg_add(__text_start, (uint32_t)(__text_end - __text_start));
    (void)kg_add(rk_boot_vectors, (16u + 41u) * 4u);
    (void)kg_start(6, 20);
    k_task_create(&t_beat, &beat_def);
    k_task_create(&t_gfx, &gfx_def);
    k_task_create(&t_inp, &inp_def);
    k_task_create(&t_shell, &shell_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(sys_hz, 24, &tm, &t_shell, BIT_INPUT);
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

/* a fault that is not a user task's own (fault_user_hook said no): record and reset */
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
