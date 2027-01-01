/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T33: files written on the microSD card while music plays from the same card. The player service (services/player) plays
 * the folder MUNIXT33; a second task writes a file of 8 MiB there over and over, as a copy from a computer would, reads it
 * back and compares. Before each piece it asks services/storage/pace.c whether the music has enough sound in hand.
 * Nothing is written unless the card's top folder holds a folder MUNIXT33, made on a computer.
 *
 * Keys: A copying on / off, B asking on / off (off: what happens without), Up a card that pauses: every 50th write takes
 * 26, 95 or 250 ms longer. Down a second writer beside the copy, with a file of its own; then two writes in a row pause.
 * Function pieces of 8 or 32 KiB.
 * Right / Left track, Play pause, wheel volume.
 * Watch: SOUND GAPS must stay 0 while asking is on.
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
#include "munix/port.h"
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
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"
#include "munix/player.h"
#include "munix/blk.h"
#include "munix/fsw.h"
#include "munix/fswcheck.h"
#include "munix/pace.h"

#if !MSHC_WRITES
#error "T33 needs the mshc option writes"
#endif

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
#define SD_DMA_CH 1u
static int clk_rc = 99;
static uint32_t sys_hz = 48000000u;

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x54333331u                /* "T331" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_T33_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

_Static_assert(CFG_BUF_T33_PCM_RING_BASE == COREB_PCM_RING && CFG_BUF_T33_IN_RING_BASE == COREB_IN_RING &&
               CFG_BUF_T33_CODE_A_BASE == COREB_CODE_SLOT(0) && CFG_BUF_T33_DATA_A_BASE == COREB_DATA_SLOT(0),
               "buffers match the core-B memory map");

/* ---- colours, lines, log ---------------------------------------------------------- */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_up(struct line *l, const char *s, int max)
{
    for (int i = 0; s[i] && i < max && l->n < LINE_CH; i++) {
        char c = s[i];
        l->s[l->n++] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    l->s[l->n] = 0;
}
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_mmss(struct line *l, uint32_t s) { l_dec(l, s / 60u, 2); l_str(l, ":"); l_dec(l, s % 60u, 2); }

#define LOG_N 20u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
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

/* ---- the card, the player ------------------------------------------------------------------------- */
#define STAGE_SECT 64u
static uint8_t *const stage = (uint8_t *)CFG_BUF_T33_SECTORS_BASE;
_Static_assert(CFG_BUF_T33_SECTORS_SIZE >= STAGE_SECT * 512u, "sector buffer");
static struct sd_card card;
static struct k_task t_main, t_player, t_ui, t_copy, t_second;
#define CB (rk_coreb_ctrl())

/* What the page shows of core B's control block. The block is in core B's power domain, and the player task may
   restart core B (power it off) at any time: so it is copied in one go, with interrupts off (no task switch, so no
   restart in between), and only while the player says core B is up (as M12a does). */
struct cb_snap {
    int ok;
    uint32_t pcm_wr, in_rd, dec_us_sum, dec_us_max, in_waits, pcm_resyncs;
};
static void cb_snap(struct cb_snap *c)
{
    uint32_t o = port_crit_enter();
    *c = (struct cb_snap){ 0 };
    c->ok = player_st.coreb_ok;
    if (c->ok) {
        const volatile struct coreb_ctrl *b = CB;
        c->pcm_wr = b->pcm_wr; c->in_rd = b->in_rd; c->dec_us_sum = b->dec_us_sum; c->dec_us_max = b->dec_us_max;
        c->in_waits = b->in_waits; c->pcm_resyncs = b->pcm_resyncs;
    }
    port_crit_exit(o);
}

/* ---- the card's handler: one task owns it, everybody asks that task --------------------------------- */
static struct blk_srv blk;
static struct part_sd0 pmap;
static struct fs_vol vol;                        /* the player's and the copy's */
static const unsigned slow_ms[] = { 0, 26, 95, 250 };
static volatile int second;                      /* the second writer is on */
static volatile unsigned slow;                   /* 0: the card as it is; else every 50th write takes slow_ms longer */
static int guard(void *ctx, uint32_t lba, uint32_t n)
{
    const struct part_sd0 *m = (const struct part_sd0 *)ctx;
    return m->valid && n && lba > m->start && lba - m->start < m->sectors && n <= m->sectors - (lba - m->start);
}
/* in the server's task */
static struct blk_watch watch;
static uint32_t now_us(void) { return (uint32_t)(port_now() / K_TICKS_PER_US); }
static volatile uint32_t after_write;            /* the slowest read that came right after a write, us */
static int wrote;
static int io_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    k_time_t from = k_now();
    uint32_t t0 = now_us();
    int e = sd_read((struct sd_card *)ctx, lba, n, buf);
    uint32_t us = now_us() - t0;
    if (!e) blk_took(&watch, 0, from);
    if (wrote && !e && us > after_write) after_write = us;
    wrote = 0;
    return e;
}
static int io_write(void *ctx, uint32_t lba, uint32_t n, const void *buf)
{
    static unsigned nr;
    k_time_t from = k_now();
    int e = sd_write((struct sd_card *)ctx, lba, n, buf);
    wrote = 1;
    if (slow && nr++ % 50u >= (second ? 48u : 49u)) k_sleep(slow_ms[slow] * MS);      /* nobody can use the card meanwhile */
    if (!e) blk_took(&watch, 1, from);
    return e;
}
/* in everybody else's */
static int card_read(uint32_t lba, uint32_t n, void *dst) { return blk_read(&blk, lba, n, dst); }
static int vol_rd(void *ctx, uint32_t lba, uint32_t n, void *dst) { (void)ctx; return blk_read(&blk, lba, n, dst); }
static int vol_step(void *b, int (*step)(void *), void *arg) { return blk_run((struct blk_srv *)b, step, arg); }
static const struct fs_share share = { vol_step, &blk, io_read, &card };
static void plog(const char *s) { log_msg(s); }

/* ---- the copy ------------------------------------------------------------------------------------------ */
#define COPY "COPY.BIN"
#define COPY_SECT 16384u                         /* 8 MiB */
#define PIECE 64u                                /* sectors at most; at first 16, as a computer's data comes over USB */
_Static_assert(MSHC_WRITE_MAX >= PIECE, "a piece in one write");
static volatile uint32_t piece_sect = 16;
#define buf ((uint32_t *)CFG_BUF_T33_PIECE_BASE)
_Static_assert(CFG_BUF_T33_PIECE_SIZE >= PIECE * 512u, "a piece");
static struct fsw w;
static struct fsw_file cf;
static struct fs_entry home;
static volatile int copying, asking = 1, copy_rc = 99;
static volatile uint32_t copied, wrong, laps, nevers, copy_ms;
static volatile uint32_t hand_low = PACE_FREE;   /* the least sound in hand after a write, us */
static void hand(void *ctx, struct pace_hand *h) { (void)ctx; player_hand(0, h); }
static struct pace pace = { .hand = hand };
static int busy(unsigned v) { (void)v; return pace_busy(&pace, now_ms()); }
static void nap(uint32_t ms) { k_sleep(ms * MS); }
static int copy_off(void) { return !copying; }
static const struct pace_time ptm = { now_ms, nap, copy_off };
static uint32_t pattern(uint32_t word, uint32_t lap) { return word * 2654435761u ^ lap; }
/* n sectors, written or read; 0 = ok */
static int piece(uint32_t s, uint32_t n, int write)
{
    const unsigned what = write ? PACE_WRITE : PACE_READ;
    static uint32_t last;
    uint32_t now = now_ms();
    if (now - last < 1500u) copy_ms += now - last;      /* (longer: it was off) */
    last = now;
    while (asking) {
        int r = pace_wait(&pace, &cf, what, 1000, &ptm);
        if (r == PACE_GO) break;
        if (!copying) return -1;
        if (r == PACE_NEVER) { nevers++; nap(200); }
    }
    int e = write ? fsw_over(&w, &cf, s, n, buf) : blk_read(&blk, cf.lba + s, n, buf);
    pace_done(&pace, &cf);
    struct pace_hand h;
    player_hand(0, &h);
    if (h.us < hand_low && h.full_us != PACE_FREE) hand_low = h.us;
    return e;
}
static int lap(uint32_t nr)
{
    for (int write = 1; write >= 0; write--)
        for (uint32_t s = 0, n; s < COPY_SECT; s += n) {
            n = piece_sect;
            if (n > COPY_SECT - s) n = COPY_SECT - s;
            if (!copying) return 99;
            if (write) for (uint32_t i = 0; i < n * 128u; i++) buf[i] = pattern(s * 128u + i, nr);
            int e = piece(s, n, write);
            if (!copying) return 99;
            if (e) return e;
            if (write) copied += n / 2u;
            else for (uint32_t i = 0; i < n * 128u; i++) if (buf[i] != pattern(s * 128u + i, nr)) { wrong++; i |= 127u; }
        }
    laps++;
    return 0;
}
/* the second writer: single sectors all over a file of its own, as an index is written */
#define SECOND "SECOND.BIN"
static struct fsw_file sf;
static volatile uint32_t second_n;
static int second_off(void) { return !second; }
static const struct pace_time stm = { now_ms, nap, second_off };
static void second_entry(void *arg)
{
    (void)arg;
    static uint32_t sect[128] __attribute__((aligned(8)));
    for (uint32_t n = 0;; n++) {
        while (!second) k_sleep(50u * MS);
        if (asking && pace_wait(&pace, &sf, PACE_WRITE, 1000, &stm) != PACE_GO) { nap(20); continue; }
        if (blk_write(&blk, sf.lba + n * 61u % sf.sectors, 1, sect)) copy_rc = -1;
        pace_done(&pace, &sf);
        second_n++;
    }
}
static int copy_open(void)
{
    static struct fs_dir d;
    static struct fs_entry e;
    static struct fsw_check chk;
    int r = fs_opendir(&vol, &d, 0);
    while (!r && (r = fs_readdir(&d, &e)) > 0) {
        r = 0;
        if ((e.attr & FS_ATTR_DIR) && !__builtin_memcmp(e.name, "MUNIXT33", 9)) { home = e; break; }
    }
    if (r < 0) return r;
    if (!home.cluster) return FSW_ENOENT;
    r = fsw_open(&w, &vol, io_write, buf, PIECE);
    if (r == FSW_EDIRTY) {
        r = fsw_check_start(&chk, &w, &vol, buf, PIECE);
        while (!r && (r = fsw_check_step(&chk, 4)) > 0) r = 0;
    }
    if (r) return r;
    mshc_set_write_guard(MSHC_SDMMC, guard, &pmap);
    r = fsw_find(&w, &home, COPY, &cf);
    if (r == FSW_ENOENT) r = fsw_create_steps(&w, &home, COPY, COPY_SECT, &cf);
    if (r) return r;
    if (cf.sectors != COPY_SECT) return FSW_EEXIST;
    r = fsw_find(&w, &home, SECOND, &sf);
    if (r == FSW_ENOENT) r = fsw_create_steps(&w, &home, SECOND, COPY_SECT, &sf);
    return !r && sf.sectors != COPY_SECT ? FSW_EEXIST : r;
}
static void copy_entry(void *arg)                /* before the player starts: a card to be looked at first takes long */
{
    (void)arg;
    for (uint32_t nr = 1;; nr++) {
        while (!copying) k_sleep(50u * MS);
        int e = lap(nr);
        if (e != 99) copy_rc = e;
        if (e && e != 99) copying = 0;
    }
}

extern const uint8_t rk_mod_wav_start[], rk_mod_wav_end[], rk_mod_flac_start[], rk_mod_flac_end[],
    rk_mod_mp3_start[], rk_mod_mp3_end[];
static const struct player_mod mods[3] = {
    { rk_mod_wav_start, rk_mod_wav_end, 0 }, { rk_mod_flac_start, rk_mod_flac_end, 0 }, { rk_mod_mp3_start, rk_mod_mp3_end, 0 },
};
static struct player_cfg pcfg = {
    .read = card_read, .stage = 0, .stage_sect = STAGE_SECT, .folder = "MUNIXT33", .mods = mods, .nmods = 3,
    .coreb_hz = 100000000u, .vol_level = 41, .log = plog, .phase = phase, .busy = busy,
};
static uint32_t s_player[1536] __attribute__((aligned(8)));
static const struct k_task_def player_def = { "player", player_task, &pcfg, s_player, 1536, 12 };

static void main_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_dmac1_init();
    mshc_use_dma((int)SD_DMA_CH);
    mshc_sleep_while_waiting(1);               /* design_review S2: sleep, do not spin, during DMA reads */
    phase(0x08);
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { log_msg("NO MICROSD CARD"); for (;;) k_sleep(1000u * MS); }
    int sd_err = sd_identify(&card, MSHC_SDMMC);
    if (!sd_err && card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0)
            sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    if (sd_err) { log_msg("SD IDENTIFY FAILED"); for (;;) k_sleep(1000u * MS); }
    static uint32_t s0[128];
    if (sd_read(&card, 0, 1, s0) || !part_map_sd0(&pmap, (const uint8_t *)s0, card.sectors)) {
        log_msg("SD: NO VOLUME");
        for (;;) k_sleep(1000u * MS);
    }
    static uint32_t s_blk[256] __attribute__((aligned(8))), s_copy[512] __attribute__((aligned(8)));
    if (blk_srv_start(&blk, s_blk, 256, 12, io_read, &card) || fs_mount_shared(&vol, &share, vol_rd, 0, pmap.start, pmap.sectors)) {
        log_msg("SD: NO FILE SYSTEM");
        for (;;) k_sleep(1000u * MS);
    }
    blk_watch(&watch, pace_saw, &pace);
    pace.write_us = card.sectors > 0x4000000u ? PACE_WRITE_XC_US : 0u;        /* over 32 GB: SDXC */
    copy_rc = copy_open();
    if (!copy_rc) {
        copy_rc = 99;
        static const struct k_task_def copy_def = { "copy", copy_entry, 0, s_copy, 512, 5 };
        k_task_create(&t_copy, &copy_def);
        blk_srv_writer(&blk, io_write);
        static uint32_t s_second[256] __attribute__((aligned(8)));
        static const struct k_task_def second_def = { "second", second_entry, 0, s_second, 256, 4 };
        k_task_create(&t_second, &second_def);
    }
    pcfg.vol[0] = &vol;
    pcfg.stage = stage;
    k_task_create(&t_player, &player_def);      /* the engine (services/player) */
    for (;;) k_sleep(1000u * MS);
}

/* ---- drawing ---------------------------------------------------------------------------------- */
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
static void row(struct line *l, uint16_t fg)
{
    int x = inset(row_y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH) l->s[max] = 0;
    con_text(x, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
}
static void row_s(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg); }

/* the stack headroom of every task (k_stack_unused): bytes never touched so far, for design review D2 */
static void stack_rows(void)
{
    struct line l;
    l_init(&l); l_str(&l, "STACK FREE:");
    for (unsigned i = 0; i < K_MAX_TASKS; i++) {
        const struct k_task *t = k_task_at(i);
        if (!t) continue;
        if (l.n + 1 + (int)K_NAME_LEN + 1 + 5 > LINE_CH) { row(&l, GREY); l_init(&l); l_str(&l, "  "); }
        l_str(&l, " ");
        for (unsigned k = 0; k < K_NAME_LEN && t->name[k]; k++) {
            char c = t->name[k];
            char s[2] = { c >= 'a' && c <= 'z' ? (char)(c - 32) : c, 0 };
            l_str(&l, s);
        }
        l_str(&l, " "); l_dec(&l, k_stack_unused(t), 1);
    }
    row(&l, GREY);
}

static void draw_page_rows(void)
{
    struct line l;
    const struct player_stats *P = &player_st;
    row_y = 4;
    l_init(&l); l_str(&l, "T33 MUSIC AND WRITING ON ONE CARD"); row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, P->coreb_ok ? " CORE B OK" : " CORE B DOWN");
    row(&l, P->coreb_ok ? GREEN : RED);
    int t = -1; uint32_t f = 0;
    int n = player_count(), ok = player_head(&t, &f) && t >= 0;
    l_init(&l);
    if (ok) { l_dec(&l, (uint32_t)t + 1u, 1); l_str(&l, "/"); l_dec(&l, (uint32_t)n, 1); l_str(&l, " "); l_up(&l, trk_at(t)->name, 40); }
    else l_str(&l, n ? "-" : "NO FILES IN MUNIXT33");
    row(&l, CYAN);
    l_init(&l);
    if (ok && trk_at(t)->rate) {
        l_str(&l, P->paused ? "PAUSED " : "PLAYING "); l_dec(&l, trk_at(t)->rate, 1); l_str(&l, " HZ "); l_dec(&l, trk_at(t)->bits, 1);
        l_str(&l, " BIT "); l_mmss(&l, f / trk_at(t)->rate);
    } else l_str(&l, P->paused ? "PAUSED" : "STOPPED");
    row(&l, WHITE);
    struct cb_snap c;
    cb_snap(&c);
    l_init(&l); l_str(&l, "SOUND GAPS "); l_dec(&l, P->underruns, 1); l_str(&l, " B "); l_dec(&l, c.pcm_resyncs, 1);
    l_str(&l, " STOPS "); l_dec(&l, P->ring_stops, 1); row(&l, P->underruns || c.pcm_resyncs || P->ring_stops ? RED : GREEN);
    struct pace_hand h;
    player_hand(0, &h);
    l_init(&l); l_str(&l, "IN HAND ");
    if (h.us == PACE_FREE) l_str(&l, "- (NOT PLAYING)");
    else {
        l_dec(&l, h.us / 1000u, 1); l_str(&l, " OF ");
        if (h.full_us == PACE_FREE) l_str(&l, "?"); else l_dec(&l, h.full_us / 1000u, 1);
        l_str(&l, " MS");
    }
    if (hand_low != PACE_FREE) { l_str(&l, "  LEAST "); l_dec(&l, hand_low / 1000u, 1); }
    row(&l, WHITE);
    row_s("", WHITE);
    l_init(&l); l_str(&l, "A COPY "); l_str(&l, copying ? "ON" : "OFF"); l_str(&l, "   B ASKING "); l_str(&l, asking ? "ON" : "OFF");
    l_str(&l, "   FUNCTION "); l_dec(&l, piece_sect / 2u, 1); l_str(&l, " KB");
    row(&l, copying ? GREEN : YELLOW);
    l_init(&l); l_str(&l, "UP CARD PAUSES ");
    if (slow) { l_dec(&l, slow_ms[slow], 1); l_str(&l, " MS, EVERY 50TH WRITE"); } else l_str(&l, "AS IT DOES ITSELF");
    row(&l, WHITE);
    l_init(&l); l_str(&l, "WRITTEN "); l_dec(&l, copied / 1024u, 1); l_str(&l, " MB  "); l_dec(&l, copy_ms ? copied * 10u / (copy_ms / 100u + 1u) : 0u, 1);
    l_str(&l, " KB/S WITH READING"); row(&l, WHITE);
    l_init(&l); l_str(&l, "PIECES "); l_dec(&l, pace.pieces, 1); l_str(&l, " WAITED "); l_dec(&l, pace.waits, 1);
    l_str(&l, " NEVER "); l_dec(&l, nevers, 1); row(&l, WHITE);
    l_init(&l); l_str(&l, "SLOWEST WRITE "); l_dec(&l, pace_slowest(&pace, PACE_WRITE) / 1000u, 1); l_str(&l, " READ ");
    l_dec(&l, pace_slowest(&pace, PACE_READ) / 1000u, 1); l_str(&l, " MS, AFTER A WRITE "); l_dec(&l, after_write / 1000u, 1); row(&l, WHITE);
    l_init(&l); l_str(&l, "DOWN SECOND WRITER "); l_str(&l, second ? "ON  " : "OFF  "); l_dec(&l, second_n, 1); l_str(&l, " SECTORS");
    row(&l, WHITE);
    l_init(&l); l_str(&l, "FILE READ BACK "); l_dec(&l, laps, 1); l_str(&l, " TIMES, WRONG "); l_dec(&l, wrong, 1);
    if (copy_rc && copy_rc != 99) { l_str(&l, " ERROR -"); l_dec(&l, (uint32_t)-copy_rc, 1); }
    row(&l, wrong || (copy_rc && copy_rc != 99) ? RED : laps ? GREEN : WHITE);
    stack_rows();
    l_init(&l); if (log_head) l_str(&l, logbuf[(log_head - 1u) % LOG_N]); row(&l, GREY);
}

/* design_review D5: rows overwrite themselves (padded to full width on black), so the screen is cleared only when
   the page changes; otherwise just the rows below the last one drawn are cleared. Clearing the whole panel before
   every redraw showed as a flicker on the device (M10a R1). */
static void draw_page(void)
{
    static int first = 1, last_end = PANEL_H;
    if (first) {
        panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
        first = 0;
        last_end = 0;
    }
    draw_page_rows();
    if (row_y < last_end)
        panel_fill(0, row_y, PANEL_W - 1, last_end - 1, BLACK);
    last_end = row_y < PANEL_H ? row_y : PANEL_H;
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    if (sys_hz > 100000000u)
        rk_vop_timing(1, 1, 1);                 /* 200 MHz: 1/1/1 drew right in M4D (4.65 ms a frame; design_review C1) */
    else
        rk_vop_timing(1, 1, 1);                 /* 48 MHz: 1/1/1 drew right in M4 */
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t last = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        int force = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_START) player_cmd(PLAYER_PAUSE, 0);
            if (e.key == KEY_RIGHT) player_cmd(PLAYER_NEXT, 0);
            if (e.key == KEY_LEFT) player_cmd(PLAYER_PREV, 0);
            if (e.key == KEY_UP) slow = (slow + 1u) % (sizeof slow_ms / sizeof *slow_ms);
            if (e.key == KEY_DOWN && !(copy_rc && copy_rc != 99)) second = !second;
            if (e.key == KEY_A && !(copy_rc && copy_rc != 99)) copying = !copying;
            if (e.key == KEY_B) asking = !asking;
            if (e.key == KEY_SELECT) piece_sect = piece_sect == 16u ? 64u : 16u;
        }
        int32_t wh = input_wheel_take();
        if (wh) player_cmd(PLAYER_VOLUME, (int)wh);
        uint32_t t = now_ms();
        if (force || t - last >= 500u) {
            draw_page();
            last = t;
        }
    }
}
/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_main[512] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 512, 11 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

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
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    /* 200 MHz system clock (the M4D / M4N setting: VCO 400 MHz, / 1 / 2, core / 1, APB / 8, SRAM response cycles
       on), so core B can run at PLL / 2 = 100 MHz, the fastest with single-cycle HIGHRAM (dualcore.md). Done before
       any task starts: nothing else uses a PLL-derived clock yet. On a failed lock the system stays on the crystal. */
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    clk_rc = rk_clk_set(&c200, 0);
    sys_hz = rk_clk_sys_hz();
    k_init();
    k_task_create(&t_main, &main_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(sys_hz, 24, &tm, &t_ui, BIT_INPUT);

    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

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
